/**
 * @file cli_transport_telnet.cpp
 * @brief Arduino Telnet transport adapter implementation for open-libcli.
 *
 * The client's I/O: receiving what has arrived without waiting, and sending. The Telnet
 * protocol (negotiation, decoding the input, escaping the output, the window size) is the
 * shared module utils/cli_telnet, which this file gives that I/O.
 *
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO)

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <Arduino.h>
#include <string.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <lwip/sockets.h> /* recv(): end-of-stream check */
#endif

#include "cli_transport_telnet.hpp"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/* No private defines. */

/*=======================================================================================
 * Private Macros
 *=======================================================================================*/

/* No private function-like macros. */

/*=======================================================================================
 * Private Types
 *=======================================================================================*/

/* No private types. */

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/* No externally visible data variables. */

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/* No private variables. */

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max);
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf, cli_transport_buflen_t len);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport,
                               WiFiClient *client) {
  if (ctx && transport) {
    cli_telnet_io_t io;

    ctx->client = client;

#if !defined(ARDUINO_UNOWIFIR4)
    // Disable Nagle's algorithm to reduce lag for interactive CLI. WiFiS3 (UNO R4 WiFi)
    // has no setNoDelay(): its TCP runs on the board's ESP32-S3 module.
    if (client) {
      client->setNoDelay(true);
    }
#endif

    io.ctx = ctx;
    io.recv = telnet_recv;
    io.send = telnet_send;
    /* Nothing to flush: write() hands each byte to the TCP stack, which sends it at once
     * (Nagle is off where the core can turn it off). Client::flush() would only wait for
     * the client's ACK (up to 300 ms per prompt on Arduino-Pico); on ESP32 it does
     * nothing. */
    io.flush = NULL;
    cli_telnet_init(&ctx->telnet, transport, &io);
  }
}

bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx) {
  bool connected = false;

  if (ctx && ctx->client) {
    WiFiClient *client = ctx->client;

    connected = client->connected();
#if defined(ARDUINO_ARCH_ESP32)
    /* The ESP32 core's connected() keeps reporting a client that closed its side as
     * connected (recv() returning 0, the end of the stream, is not treated as a close).
     * Once everything it sent has been read, check for the end of the stream directly. */
    if (connected && client->available() == 0 && client->fd() >= 0) {
      uint8_t probe;
      if (recv(client->fd(), &probe, 1, MSG_PEEK | MSG_DONTWAIT) == 0) {
        connected = false;
      }
    }
#endif
  }

  return connected;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief Take what the client has sent so far, without waiting (the module's @c recv).
 * @param[in]  raw_ctx Transport context.
 * @param[out] buf     Receives the raw bytes.
 * @param[in]  max     Room in @p buf.
 * @return Bytes received, 0 when none have arrived, or @c CLI_TELNET_ERR when the client
 *         is gone (and everything it sent has been taken) or a read failed.
 */
static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max) {
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;
  cli_transport_buflen_t received = 0;
  bool failed = (ctx->client == NULL);

  while (!failed && received < max && ctx->client->available() > 0) {
    int raw = ctx->client->read();
    if (raw >= 0) {
      buf[received] = (uint8_t)raw;
      received++;
    } else {
      failed = true;
    }
  }

  if (!failed && (received > 0 || cli_transport_telnet_client_connected(ctx))) {
    result = (cli_transport_ret_t)received;
  }

  return result;
}

/**
 * @brief Send all bytes to the client (the module's @c send).
 * @param[in] raw_ctx Transport context.
 * @param[in] buf     Bytes to send.
 * @param[in] len     Number of bytes.
 * @return @p len, or @c CLI_TELNET_ERR on failure.
 */
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf, cli_transport_buflen_t len) {
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_buflen_t sent = 0;
  cli_transport_ret_t rc = (ctx->client != NULL) ? (cli_transport_ret_t)len : CLI_TELNET_ERR;

  while (sent < len && rc >= 0) {
    size_t written = ctx->client->write(buf + sent, (size_t)(len - sent));
    if (written == 0U) {
      rc = CLI_TELNET_ERR;
    } else {
      sent = (cli_transport_buflen_t)(sent + written);
    }
  }

  return rc;
}

#endif

/*################################### END OF FILE ######################################*/
