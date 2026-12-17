/**
 * @file otelnet_arduino.cpp
 * @brief OpenTelnet's Arduino port (see otelnet_arduino.h). The whole file is inside the
 *        boards' guard, so any other build that takes all of src/ compiles it to nothing.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
    defined(ARDUINO_UNOWIFIR4)

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

/* First: the core's IPAddress.h declares INADDR_NONE, which lwIP's sockets.h defines as a
 * macro; the core's own order is Arduino.h, then lwIP. */
#include "otelnet_arduino.h"

#if defined(ARDUINO_ARCH_ESP32)
#include <errno.h>
#include <lwip/sockets.h> /* send() and select() on the connection's socket */
#endif

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void arduino_setup(WiFiClient &client);
static int32_t arduino_write_some(otelnet_arduino_conn_t *conn, const uint8_t *buf, size_t len,
                                  uint32_t left_ms);
static int32_t arduino_recv(void *ctx, uint8_t *buf, size_t max);
static int32_t arduino_send(void *ctx, const uint8_t *buf, size_t len);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void otelnet_arduino_init(otelnet_arduino_conn_t *conn) {
  if (conn != NULL) {
    conn->t = NULL;
    conn->open = false;
  }
}

void otelnet_arduino_take(otelnet_arduino_conn_t *conn, WiFiClient &client) {
  if (conn != NULL) {
    conn->client = client;
    conn->t = NULL;
    conn->open = true;
    arduino_setup(conn->client);
  }
}

void otelnet_arduino_attach(otelnet_arduino_conn_t *conn, otelnet_t *t, otelnet_io_t *io) {
  if (conn != NULL && io != NULL) {
    conn->t = t;
    io->ctx = conn;
    io->recv = arduino_recv;
    io->send = arduino_send;
    /* Nothing to flush: each write is handed to the TCP stack, which sends it at once. Don't
     * wire in Client::flush(): on arduino-pico it waits for the peer's acknowledgement (up to
     * 300 ms per call), and on the ESP32 core 2.x, and 3.0.5 to 3.3.8, it discards the input
     * not yet read. */
    io->flush = NULL;
  }
}

bool otelnet_arduino_connected(otelnet_arduino_conn_t *conn) {
  bool connected = false;

  if (conn != NULL && conn->open) {
    connected = (conn->client.connected() != 0);
#if defined(ARDUINO_ARCH_ESP32)
    /* The ESP32 core's connected() keeps reporting a client that closed its side as
     * connected (the end of the stream is not taken as a close). Once everything it sent has
     * been read, check for the end of the stream directly. */
    if (connected && conn->client.available() == 0 && conn->client.fd() >= 0) {
      uint8_t probe;

      if (recv(conn->client.fd(), &probe, 1, MSG_PEEK | MSG_DONTWAIT) == 0) {
        connected = false;
      }
    }
#endif
  }

  return connected;
}

bool otelnet_arduino_connect(otelnet_arduino_conn_t *conn, const char *host, uint16_t port,
                             uint32_t timeout_ms) {
  bool ok = false;

  if (conn != NULL && host != NULL && !conn->open) {
#if defined(ARDUINO_ARCH_ESP32)
    ok = (conn->client.connect(host, port, (int32_t)timeout_ms) == 1);
#elif defined(ARDUINO_ARCH_RP2040)
    /* The name lookup's and the connect's wait (the core takes less than 100 as seconds). */
    conn->client.setTimeout((timeout_ms < 100U) ? 100U : timeout_ms);
    ok = (conn->client.connect(host, port) == 1);
#else
    (void)timeout_ms; /* WiFiS3: the WiFi module's own timeout */
    ok = (conn->client.connect(host, port) == 1);
#endif
    if (ok) {
      conn->t = NULL;
      conn->open = true;
      arduino_setup(conn->client);
    }
  }

  return ok;
}

void otelnet_arduino_close(otelnet_arduino_conn_t *conn) {
  if (conn != NULL) {
    if (conn->t != NULL) {
      otelnet_end(conn->t);
      conn->t = NULL;
    }
    if (conn->open) {
      conn->client.stop();
      conn->open = false;
    }
  }
}

void otelnet_arduino_server_init(otelnet_arduino_server_t *s, WiFiServer *server) {
  if (s != NULL) {
    s->server = server;
    s->tried = false;
    s->try_ms = 0U;
    s->busy = NULL;
    s->busy_len = 0U;
  }
}

void otelnet_arduino_server_set_busy(otelnet_arduino_server_t *s, const uint8_t *text,
                                     size_t len) {
  if (s != NULL) {
    s->busy = text;
    s->busy_len = (text != NULL) ? len : 0U;
  }
}

int32_t otelnet_arduino_server_poll(otelnet_arduino_server_t *s, otelnet_arduino_conn_t *conn) {
  int32_t rc = OTELNET_ARDUINO_NONE;

  if (s != NULL && s->server != NULL && conn != NULL) {
    uint32_t now = (uint32_t)millis();

    if (!static_cast<bool>(*s->server)) {
      /* Bound to any address, so it keeps listening across reconnections. Each core's server
       * says whether begin() took; on the UNO R4 a module that doesn't answer leaves it
       * unopened (WiFiServer.cpp), so it is begun again after a while. */
      if (!s->tried || ((uint32_t)(now - s->try_ms) >= OTELNET_ARDUINO_SERVER_RETRY_MS)) {
        s->tried = true;
        s->try_ms = now;
        s->server->begin();
        rc = static_cast<bool>(*s->server) ? OTELNET_ARDUINO_LISTENING
                                           : OTELNET_ARDUINO_NOT_LISTENING;
      }
    } else {
      WiFiClient incoming = s->server->accept();

      if (incoming) {
        if (!otelnet_arduino_connected(conn)) {
          /* The session's client is gone (or there is none): the new client takes over, and
           * the old session ends. */
          otelnet_arduino_close(conn);
          otelnet_arduino_take(conn, incoming);
          rc = OTELNET_ARDUINO_CONNECTED;
        } else {
          if (s->busy != NULL && s->busy_len > 0U) {
            (void)incoming.write(s->busy, s->busy_len);
          }
          incoming.stop();
          rc = OTELNET_ARDUINO_REFUSED;
        }
      }
    }
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief Set up a new connection: no Nagle delay, and keepalive where the core offers it. */
static void arduino_setup(WiFiClient &client) {
#if defined(ARDUINO_ARCH_ESP32)
  int on = 1;
  int idle = OTELNET_ARDUINO_KEEPALIVE_IDLE_S;
  int interval = OTELNET_ARDUINO_KEEPALIVE_INTERVAL_S;
  int count = OTELNET_ARDUINO_KEEPALIVE_COUNT;

  (void)client.setNoDelay(true);
  (void)client.setSocketOption(SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  (void)client.setSocketOption(IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
  (void)client.setSocketOption(IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
  (void)client.setSocketOption(IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
#elif defined(ARDUINO_ARCH_RP2040)
  client.setNoDelay(true);
  client.keepAlive(OTELNET_ARDUINO_KEEPALIVE_IDLE_S, OTELNET_ARDUINO_KEEPALIVE_INTERVAL_S,
                   OTELNET_ARDUINO_KEEPALIVE_COUNT);
#else
  /* WiFiS3: TCP runs on the board's WiFi module; neither Nagle nor keepalive can be set. */
  (void)client;
#endif
}

/**
 * @brief Write what the connection takes now, waiting up to @p left_ms for room.
 * @return Bytes written (>0), 0 when there was no room yet, or -1 when the client is gone.
 */
static int32_t arduino_write_some(otelnet_arduino_conn_t *conn, const uint8_t *buf, size_t len,
                                  uint32_t left_ms) {
  int32_t rc = -1;
#if defined(ARDUINO_ARCH_ESP32)
  /* The core's write() retries for up to about 10 s; the socket itself never waits. */
  int fd = conn->client.fd();

  if (fd >= 0) {
    ssize_t n = send(fd, buf, len, MSG_DONTWAIT);

    if (n > 0) {
      rc = (int32_t)n;
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      fd_set writable;
      struct timeval tv;

      FD_ZERO(&writable);
      FD_SET(fd, &writable);
      tv.tv_sec = (time_t)(left_ms / 1000U);
      tv.tv_usec = (suseconds_t)((left_ms % 1000U) * 1000U);
      rc = (select(fd + 1, NULL, &writable, NULL, &tv) >= 0) ? 0 : -1;
    } else {
      /* The client is gone. */
    }
  }
#elif defined(ARDUINO_ARCH_RP2040)
  /* The core's write() restarts its timeout after any progress: write only what fits now.
   * It still waits, for up to the client's timeout, when lwIP refuses even that (out of
   * buffers, or too many segments queued): bound the wait by the time left (at least 100 ms,
   * as the core takes less as seconds). */
  int room = conn->client.availableForWrite();

  if (room > 0) {
    size_t n;

    conn->client.setTimeout((left_ms < 100U) ? 100U : left_ms);
    n = conn->client.write(buf, (len < (size_t)room) ? len : (size_t)room);
    rc = (n > 0U) ? (int32_t)n : ((conn->client.connected() != 0) ? 0 : -1);
  } else if (conn->client.connected() != 0) {
    yield(); /* no room yet: others may run (arduino-pico's FreeRTOS mode), nothing sleeps */
    rc = 0;
  } else {
    /* The client is gone. */
  }
#else
  /* WiFiS3: each write is a command to the WiFi module, which applies its own timeout. */
  size_t n = conn->client.write(buf, len);

  (void)left_ms;
  if (n > 0U) {
    rc = (int32_t)n;
  } else if (conn->client.connected() != 0) {
    yield(); /* the module took nothing: try again; nothing sleeps */
    rc = 0;
  } else {
    /* The client is gone. */
  }
#endif

  return rc;
}

/* Connection I/O (otelnet_io_t) ------------------------------------------------------*/

/**
 * @brief Take what the client has sent so far, without waiting.
 * @return Bytes received (>0), 0 when none is waiting, or @c OTELNET_ERR when the client is
 *         gone (and everything it sent has been taken) or a read failed.
 */
static int32_t arduino_recv(void *ctx, uint8_t *buf, size_t max) {
  otelnet_arduino_conn_t *conn = (otelnet_arduino_conn_t *)ctx;
  int32_t rc = OTELNET_ERR;

  if (conn->open) {
    int ready = conn->client.available();

    if (ready > 0) {
      size_t want = ((size_t)ready < max) ? (size_t)ready : max;
      int n = conn->client.read(buf, (want > 0x7FFFFFFFU) ? 0x7FFFFFFFU : want);

      rc = (n >= 0) ? (int32_t)n : OTELNET_ERR;
    } else if (otelnet_arduino_connected(conn)) {
      rc = 0; /* nothing yet */
    } else {
      /* The client closed, and everything it sent has been taken. */
    }
  }

  return rc;
}

/**
 * @brief Send all of @p buf, waiting for room, until @c OTELNET_ARDUINO_SEND_DEADLINE_MS has
 *        passed since the call began.
 * @return @p len, or @c OTELNET_ERR.
 */
static int32_t arduino_send(void *ctx, const uint8_t *buf, size_t len) {
  otelnet_arduino_conn_t *conn = (otelnet_arduino_conn_t *)ctx;
  uint32_t start = (uint32_t)millis();
  size_t sent = 0U;
  bool ok = conn->open && (len <= 0x7FFFFFFFU);

  while (ok && sent < len) {
    uint32_t elapsed = (uint32_t)millis() - start;

    if (elapsed >= OTELNET_ARDUINO_SEND_DEADLINE_MS) {
      ok = false; /* the client stopped reading */
    } else {
      int32_t n = arduino_write_some(conn, &buf[sent], len - sent,
                                     (uint32_t)(OTELNET_ARDUINO_SEND_DEADLINE_MS - elapsed));

      if (n > 0) {
        sent += (size_t)n;
      } else if (n < 0) {
        ok = false;
      } else {
        /* No room yet. */
      }
    }
  }

  return ok ? (int32_t)len : OTELNET_ERR;
}

#endif /* the boards */

/*################################### END OF FILE ######################################*/
