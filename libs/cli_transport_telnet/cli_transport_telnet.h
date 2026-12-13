/**
 * @file cli_transport_telnet.h
 * @brief OpenLibCLI's Telnet transport: an OpenTelnet server connection (libs/opentelnet) as
 *        the engine's @c cli_transport_struct_t.
 *
 * OpenTelnet does the protocol, and one of its ports (sockets, the Pico W, Arduino) moves the
 * bytes and gives the connection its @c otelnet_io_t. This adapter:
 *
 * - fills the engine's transport: @c available, @c read, @c write and @c flush, kind
 *   @c CLI_TRANSPORT_TELNET;
 * - sets OpenLibCLI's choices on OpenTelnet's server role: Are You There is answered with a
 *   bell, Erase Character and Erase Line become the line editor's Backspace (0x08) and
 *   Ctrl-U (0x15), and a subnegotiation that never ends is given up after
 *   @c CLI_TELNET_MAX_SB_LEN bytes;
 * - passes the client's window width (NAWS) to the session: once per read, after the input
 *   the client sent before it has been read, so a burst of resizes costs one redraw. A width
 *   of 0 (unknown) is not used, and one reported before the session exists is applied when
 *   it is set.
 *
 * The server offers WILL ECHO, WILL SGA and DO NAWS (@c otelnet_server_negotiate()), answers
 * DO TIMING-MARK and DO STATUS, and refuses every other option. AO, IP, BRK, EOF, SUSP and
 * ABORT have no effect: the engine writes its output at once and has no interrupt.
 *
 * **Typical use** (with OpenTelnet's socket port)
 * @code
 *   static cli_transport_telnet_t telnet;  // one per connection
 *   cli_transport_struct_t transport;
 *   otelnet_io_t io;
 *
 *   otelnet_socket_attach(&conn, &telnet.srv.t, &io);
 *   (void)cli_transport_telnet_init(&telnet, &transport, &io);
 *   (void)otelnet_server_negotiate(&telnet.srv);
 *   cli_init(&cli, "host", &transport, NULL, cmd_pool, CMD_POOL_SIZE);
 *   cli_transport_telnet_set_session(&telnet, &cli);
 *   cli_start(&cli);
 *   while (cli_session_engine(&cli) == CLI_OK) {
 *     (void)otelnet_socket_wait(&conn, CLI_TRANSPORT_POLL_MS); // at once while input waits
 *   }
 *   cli_done(&cli);
 *   otelnet_socket_close(&conn);
 * @endcode
 *
 * One @c cli_transport_telnet_t per connection, initialised for each new one; it holds the
 * connection's memory. Not thread-safe: one task runs a connection's session.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CLI_TRANSPORT_TELNET_H
#define CLI_TRANSPORT_TELNET_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdbool.h>
#include <stdint.h>

#include "cli.h"
#include "otelnet_server.h"

/** @defgroup CLI_Transport_Telnet Telnet Transport
 *  @brief An OpenTelnet server connection as the engine's transport.
 *  @{
 */

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

#ifndef CLI_TELNET_RX_SIZE
/** @brief Bytes taken from the connection per receive. */
#define CLI_TELNET_RX_SIZE 256U
#endif

#ifndef CLI_TELNET_MAX_SB_LEN
/** @brief Longest subnegotiation kept, option byte included; a longer one is dropped, and
 *         one that never ends is given up after this many bytes (at least 5: a NAWS block). */
#define CLI_TELNET_MAX_SB_LEN 64U
#endif

#if (CLI_TELNET_RX_SIZE < 1)
#error "CLI_TELNET_RX_SIZE must be at least 1"
#endif

#if (CLI_TELNET_MAX_SB_LEN < 5)
#error "CLI_TELNET_MAX_SB_LEN must be at least 5: a NAWS block has 5 bytes"
#endif

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/**
 * @brief One Telnet connection: OpenTelnet's server role, its memory and the width waiting
 *        for the session. OpenTelnet's functions take @c &srv (the role) or @c &srv.t (the
 *        connection); treat the other fields as internal.
 */
typedef struct {
  otelnet_server_t srv;                       /**< The connection (OpenTelnet). */
  uint8_t rx[CLI_TELNET_RX_SIZE];             /**< Its receive buffer. */
  uint8_t sb[CLI_TELNET_MAX_SB_LEN];          /**< Its subnegotiation buffer. */
  otelnet_slot_t slots[OTELNET_SERVER_SLOTS]; /**< Its option table: the server's options. */
  cli_struct_t *cli;                          /**< The session told the width, or NULL. */
  uint16_t width;                             /**< The client's last window width; 0: none. */
  bool width_due;                             /**< @c width not passed to the session yet. */
} cli_transport_telnet_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Start a Telnet connection and fill the engine's transport.
 *
 * Starts OpenTelnet's server role on @p io with OpenLibCLI's settings, and sets
 * @p transport's @c available, @c read, @c write and @c flush (kind
 * @c CLI_TRANSPORT_TELNET, @c ctx = @p telnet). Call for each new connection, then
 * @c otelnet_server_negotiate(&telnet->srv) to send the offer.
 *
 * @param[out] telnet     The connection; must outlive the session.
 * @param[out] transport  The engine's transport, for @c cli_init().
 * @param[in]  io         The connection's I/O, from an OpenTelnet port (copied).
 *
 * @return @c CLI_OK; @c CLI_ERR when an argument is NULL or @p io has no @c recv or
 *         @c send, and then nothing is set.
 */
int8_t cli_transport_telnet_init(cli_transport_telnet_t *telnet, cli_transport_struct_t *transport,
                                 const otelnet_io_t *io);

/**
 * @brief Tell a session the client's window width, now and whenever it changes.
 *
 * The client reports its window size (NAWS) when the connection starts and after each
 * resize; the session's line editor uses the width for lines longer than one row
 * (@c cli_set_terminal_width()). Call after @c cli_init(): a width already reported is
 * passed on at once.
 *
 * @param[in,out] telnet  The connection.
 * @param[in]     cli     The session on it, or NULL to stop.
 */
void cli_transport_telnet_set_session(cli_transport_telnet_t *telnet, cli_struct_t *cli);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CLI_TRANSPORT_TELNET_H */

/*################################### END OF FILE ######################################*/
