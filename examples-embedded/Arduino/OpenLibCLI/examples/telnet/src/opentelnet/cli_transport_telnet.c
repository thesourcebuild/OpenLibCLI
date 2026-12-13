/**
 * @file cli_transport_telnet.c
 * @brief OpenLibCLI's Telnet transport over OpenTelnet (see cli_transport_telnet.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

#include "cli_transport_telnet.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief Erase Character, as the line editor's key: Backspace. */
#define CLI_TELNET_EC_KEY 0x08U

/** @brief Erase Line, as the line editor's key: Ctrl-U. */
#define CLI_TELNET_EL_KEY 0x15U

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The answer to Are You There: a bell. */
static const uint8_t s_ayt_bell[] = {0x07U};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void cli_transport_telnet_on_event(otelnet_t *t, const otelnet_event_t *ev, void *ctx);
static cli_transport_ret_t cli_transport_telnet_available(void *ctx);
static cli_transport_ret_t cli_transport_telnet_read(void *ctx);
static cli_transport_ret_t cli_transport_telnet_write(void *ctx, const uint8_t *buf,
                                                      cli_transport_buflen_t len);
static cli_transport_ret_t cli_transport_telnet_flush(void *ctx);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t cli_transport_telnet_init(cli_transport_telnet_t *telnet, cli_transport_struct_t *transport,
                                 const otelnet_io_t *io) {
  int8_t rc = CLI_ERR;

  if (telnet != NULL && transport != NULL && io != NULL) {
    otelnet_mem_t mem;

    mem.rx = telnet->rx;
    mem.rx_size = sizeof(telnet->rx);
    mem.sb = telnet->sb;
    mem.sb_size = sizeof(telnet->sb);
    mem.slots = telnet->slots;
    mem.slot_count = OTELNET_SERVER_SLOTS;
    telnet->cli = NULL;
    telnet->width = 0U;
    telnet->width_due = false;
    if (otelnet_server_init(&telnet->srv, io, &mem) == OTELNET_OK) {
      otelnet_server_set_ayt_answer(&telnet->srv, s_ayt_bell, sizeof(s_ayt_bell));
      otelnet_server_map_ec_el(&telnet->srv, CLI_TELNET_EC_KEY, CLI_TELNET_EL_KEY);
      otelnet_set_sb_give_up(&telnet->srv.t, CLI_TELNET_MAX_SB_LEN);
      otelnet_set_handler(&telnet->srv.t, cli_transport_telnet_on_event, telnet);
      transport->kind = CLI_TRANSPORT_TELNET;
      transport->available = cli_transport_telnet_available;
      transport->read = cli_transport_telnet_read;
      transport->write = cli_transport_telnet_write;
      transport->flush = cli_transport_telnet_flush;
      transport->ctx = telnet;
      rc = CLI_OK;
    }
  }

  return rc;
}

void cli_transport_telnet_set_session(cli_transport_telnet_t *telnet, cli_struct_t *cli) {
  if (telnet != NULL) {
    telnet->cli = cli;
    if (cli != NULL && telnet->width > 0U) {
      telnet->width_due = false;
      cli_set_terminal_width(cli, telnet->width);
    }
  }
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief OpenTelnet's events: only the window width is used, kept for
 *        @c cli_transport_telnet_available() to pass on. Warnings, option changes and the
 *        commands this server has no function for are ignored.
 */
static void cli_transport_telnet_on_event(otelnet_t *t, const otelnet_event_t *ev, void *ctx) {
  cli_transport_telnet_t *telnet = (cli_transport_telnet_t *)ctx;

  (void)t;
  if (ev->type == OTELNET_EV_WINDOW && ev->window.width != 0U) {
    telnet->width = ev->window.width;
    telnet->width_due = true;
  }
}

/**
 * @brief Whether a decoded byte is ready; decodes what the client sent, raising its events.
 *        A width reported meanwhile goes to the session before the next byte is read.
 * @return 1, 0 (it does not wait), or <0 when the connection is gone.
 */
static cli_transport_ret_t cli_transport_telnet_available(void *ctx) {
  cli_transport_telnet_t *telnet = (cli_transport_telnet_t *)ctx;
  cli_transport_ret_t rc = (cli_transport_ret_t)otelnet_available(&telnet->srv.t);

  if (telnet->width_due) {
    telnet->width_due = false;
    if (telnet->cli != NULL) {
      cli_set_terminal_width(telnet->cli, telnet->width);
    }
  }

  return rc;
}

/** @brief The byte @c available() found (0..255), or <0 when none is ready. */
static cli_transport_ret_t cli_transport_telnet_read(void *ctx) {
  cli_transport_telnet_t *telnet = (cli_transport_telnet_t *)ctx;

  return (cli_transport_ret_t)otelnet_read(&telnet->srv.t);
}

/**
 * @brief The session's output: a data 0xFF goes out as IAC IAC, and a CR that no LF follows
 *        in the same write as CR NUL (RFC 854).
 * @return @p len, or <0 on failure.
 */
static cli_transport_ret_t cli_transport_telnet_write(void *ctx, const uint8_t *buf,
                                                      cli_transport_buflen_t len) {
  cli_transport_telnet_t *telnet = (cli_transport_telnet_t *)ctx;

  return (cli_transport_ret_t)otelnet_write(&telnet->srv.t, buf, (len > 0) ? (size_t)len : 0U);
}

/** @brief Push out the session's output (for a port that queues it). @return 0, or <0. */
static cli_transport_ret_t cli_transport_telnet_flush(void *ctx) {
  cli_transport_telnet_t *telnet = (cli_transport_telnet_t *)ctx;

  return (cli_transport_ret_t)otelnet_flush(&telnet->srv.t);
}

/*################################### END OF FILE ######################################*/
