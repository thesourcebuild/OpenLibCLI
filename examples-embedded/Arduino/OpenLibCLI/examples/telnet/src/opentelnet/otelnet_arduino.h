/**
 * @file otelnet_arduino.h
 * @brief OpenTelnet's Arduino port: a connection's I/O over a @c WiFiClient, a server that
 *        runs one session at a time, and connecting as a client. For the Arduino ESP32 core
 *        (3.0 or later), arduino-pico (Pico W / Pico 2 W) and the UNO R4 WiFi (WiFiS3).
 *
 * The port's source (otelnet_arduino.cpp) sits in the library's src/ folder, as the Arduino
 * library format needs; on any other board, or outside Arduino, it compiles to nothing.
 *
 * **Receiving** never waits: call @c otelnet_available() on each pass of @c loop(). A client
 * that closed is reported once everything it sent has been read.
 *
 * **Sending** waits for room, but gives up once the whole call has taken
 * @c OTELNET_ARDUINO_SEND_DEADLINE_MS, progress or not, so a client that stops reading ends its
 * session. On the ESP32 the port sends on the connection's socket without blocking; on the
 * Pico W it writes only what the stack has room for, and bounds the core's own wait by the
 * time left; the UNO R4's WiFi module applies its own timeout to each write, and the deadline
 * is checked between writes.
 *
 * **Connections** get no Nagle delay (except on the UNO R4, whose core can't turn it off) and
 * TCP keepalive where the core offers it (ESP32, Pico W), so a client that vanished is dropped.
 *
 * **One session at a time** (@c otelnet_arduino_server_t): polled while the network is up,
 * the server begins listening (again every @c OTELNET_ARDUINO_SERVER_RETRY_MS while it doesn't
 * take); a client that comes while the session's client is still connected is turned away,
 * and one that comes after it has gone takes the session over.
 * @code
 *   static WiFiServer s_wifi_server(2323);
 *   static otelnet_arduino_server_t s_server;
 *   static otelnet_arduino_conn_t s_conn;
 *
 *   void setup() {
 *     otelnet_arduino_init(&s_conn);
 *     otelnet_arduino_server_init(&s_server, &s_wifi_server);
 *   }
 *   void loop() {
 *     if (WiFi.status() == WL_CONNECTED &&
 *         otelnet_arduino_server_poll(&s_server, &s_conn) == OTELNET_ARDUINO_CONNECTED) {
 *       otelnet_arduino_attach(&s_conn, &s_srv.t, &io);
 *       (void)otelnet_server_init(&s_srv, &io, &s_mem);
 *       (void)otelnet_server_negotiate(&s_srv);
 *     }
 *     ... while the session runs: otelnet_available(&s_srv.t); when it returns OTELNET_ERR,
 *         otelnet_arduino_close(&s_conn) ...
 *   }
 * @endcode
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_ARDUINO_H
#define OTELNET_ARDUINO_H

#ifndef __cplusplus
#error "otelnet_arduino.h is for Arduino sketches (C++)"
#endif

#if !(defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
      defined(ARDUINO_UNOWIFIR4))
#error "OpenTelnet's Arduino port runs on an ESP32 (Arduino ESP32 core 3.0 or later), a Pico W / Pico 2 W (arduino-pico) or an UNO R4 WiFi."
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdbool.h>
#include <stdint.h>

#include <Arduino.h>
#if defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h>
#else
#include <WiFi.h>
#endif

#include "otelnet.h"

#if defined(ARDUINO_ARCH_ESP32) && (!defined(ESP_ARDUINO_VERSION_MAJOR) || (ESP_ARDUINO_VERSION_MAJOR < 3))
#error "OpenTelnet's Arduino port needs the Arduino ESP32 core 3.0 or later."
#endif

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

#ifndef OTELNET_ARDUINO_SEND_DEADLINE_MS
/** @brief The longest one send call may take, progress or not (a peer that stops reading). */
#define OTELNET_ARDUINO_SEND_DEADLINE_MS 5000UL
#endif

#ifndef OTELNET_ARDUINO_KEEPALIVE_IDLE_S
/** @brief TCP keepalive (ESP32, Pico W): silence before the first probe, in seconds. */
#define OTELNET_ARDUINO_KEEPALIVE_IDLE_S 60
#endif

#ifndef OTELNET_ARDUINO_KEEPALIVE_INTERVAL_S
/** @brief TCP keepalive: time between unanswered probes, in seconds. */
#define OTELNET_ARDUINO_KEEPALIVE_INTERVAL_S 10
#endif

#ifndef OTELNET_ARDUINO_KEEPALIVE_COUNT
/** @brief TCP keepalive: unanswered probes before the connection is dropped. */
#define OTELNET_ARDUINO_KEEPALIVE_COUNT 3
#endif

#ifndef OTELNET_ARDUINO_SERVER_RETRY_MS
/** @brief How long the server waits before it begins again when the last begin() didn't take
 *         (on the UNO R4, a WiFi module that didn't answer). */
#define OTELNET_ARDUINO_SERVER_RETRY_MS 5000UL
#endif

/** @defgroup OTelnet_Arduino_Poll What otelnet_arduino_server_poll() reports
 *  @{
 */
#define OTELNET_ARDUINO_NONE          0 /**< Nothing new. */
#define OTELNET_ARDUINO_LISTENING     1 /**< begin() took: the server listens. */
#define OTELNET_ARDUINO_NOT_LISTENING 2 /**< begin() didn't take: tried again later. */
#define OTELNET_ARDUINO_CONNECTED     3 /**< A client has the session: attach it, start it. */
#define OTELNET_ARDUINO_REFUSED       4 /**< A client came while the session's client is still
                                             connected: turned away. */
/** @} */

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief A connection. Fields are internal. */
struct otelnet_arduino_conn_t {
  WiFiClient client; /**< The client's connection. */
  otelnet_t *t;      /**< The connection on it (@c otelnet_arduino_attach()), or NULL. */
  bool open;         /**< Taken, or connected, and not yet closed. */
};

/** @brief A server that runs one session at a time. Fields are internal. */
struct otelnet_arduino_server_t {
  WiFiServer *server; /**< The application's WiFiServer (its port given at construction). */
  bool tried;         /**< begin() was called at least once. */
  uint32_t try_ms;    /**< millis() at the latest begin(). */
  const uint8_t *busy; /**< What a client turned away gets, or NULL. */
  size_t busy_len;     /**< Its length. */
};

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/** @brief Prepare an unused connection. */
void otelnet_arduino_init(otelnet_arduino_conn_t *conn);

/**
 * @brief Take a new client (from @c WiFiServer::accept()): no Nagle delay, keepalive. A
 *        multi-session server gives each new client a free connection this way.
 */
void otelnet_arduino_take(otelnet_arduino_conn_t *conn, WiFiClient &client);

/**
 * @brief Attach the connection @p t to @p conn: fill @p io for @c otelnet_init() (or a role's
 *        init), and keep @p t for the close. @p t need not be initialised yet.
 */
void otelnet_arduino_attach(otelnet_arduino_conn_t *conn, otelnet_t *t, otelnet_io_t *io);

/**
 * @brief Whether @p conn's client is still connected. On the ESP32 a client that closed its
 *        side counts as gone once everything it sent has been read.
 */
bool otelnet_arduino_connected(otelnet_arduino_conn_t *conn);

/**
 * @brief Connect to @p host (a name or an address) on @p port, waiting up to @p timeout_ms
 *        (the UNO R4's WiFi module applies its own timeout instead).
 * @return true when connected.
 */
bool otelnet_arduino_connect(otelnet_arduino_conn_t *conn, const char *host, uint16_t port,
                             uint32_t timeout_ms);

/**
 * @brief End the connection attached to @p conn (@c otelnet_end()) and close the client. Safe
 *        to call on an unused one.
 */
void otelnet_arduino_close(otelnet_arduino_conn_t *conn);

/** @brief Prepare the server around the application's @p server (not begun yet). */
void otelnet_arduino_server_init(otelnet_arduino_server_t *s, WiFiServer *server);

/**
 * @brief Set what a client the server turns away gets before its connection closes ("Busy:
 *        another client has the serial port\r\n"), sent as it is; NULL for nothing (the
 *        default, which @c otelnet_arduino_server_init() sets). Kept by pointer.
 */
void otelnet_arduino_server_set_busy(otelnet_arduino_server_t *s, const uint8_t *text,
                                     size_t len);

/**
 * @brief Run the server's rule (see the file's description); call it on every pass of
 *        @c loop() while the network is up. @p conn is the session's connection.
 * @return One of @c OTELNET_ARDUINO_NONE ... @c OTELNET_ARDUINO_REFUSED.
 */
int32_t otelnet_arduino_server_poll(otelnet_arduino_server_t *s, otelnet_arduino_conn_t *conn);

#endif /* OTELNET_ARDUINO_H */

/*################################### END OF FILE ######################################*/
