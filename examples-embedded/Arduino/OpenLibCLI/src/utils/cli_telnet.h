/**
 * @file cli_telnet.h
 * @brief Telnet protocol for OpenLibCLI, without the I/O: one state machine for every Telnet
 *        transport (desktop sockets, ESP-IDF, lwIP raw, Arduino clients).
 *
 * The module decodes what the client sends and answers the protocol; a transport only moves
 * bytes. It fills the engine's @c cli_transport_struct_t, so the session reads decoded input
 * and writes output through it, and calls the transport's I/O callbacks
 * (@c cli_telnet_io_t) to receive raw bytes and to send.
 *
 * - **Negotiation** (RFC 854, RFC 1143): this end offers @c WILL ECHO, @c WILL SGA,
 *   @c DONT LINEMODE and @c DO NAWS (@c cli_telnet_negotiate()). It performs ECHO and SGA
 *   and lets the client report its window size (NAWS); every other option stays disabled.
 *   An answer to our own request is never acknowledged, and a request for the state an
 *   option already has gets no reply, so negotiation cannot loop.
 * - **Input**: @c IAC sequences are taken out of the stream, @c IAC @c IAC is a data 0xFF,
 *   NUL is dropped (RFC 854: no operation). Erase Character and Erase Line become the line
 *   editor's Backspace (0x08) and Ctrl-U (0x15); Are You There is answered with a bell. A
 *   sequence split across reads is decoded the same: the state is kept between them.
 * - **Window size** (NAWS, RFC 1073): passed to the session (@c cli_set_terminal_width())
 *   after the input the client sent before it has been read, so both arrive in order. A
 *   report counts only while the client has NAWS on (it answered @c DO NAWS with
 *   @c WILL NAWS).
 * - **Sub-negotiation**: a block longer than @c CLI_TELNET_MAX_SB_LEN (no @c IAC @c SE from
 *   a broken client) is given up, so it cannot swallow the input that follows.
 * - **Output**: a data 0xFF is sent as @c IAC @c IAC, and a CR that no LF follows in the same
 *   write as CR NUL (RFC 854); the engine writes each line end (CR LF) in one call.
 *
 * **Typical use**
 * @code
 *   static cli_telnet_struct_t telnet;
 *   cli_telnet_io_t io = {sock_ctx, my_recv, my_send, NULL};
 *
 *   cli_telnet_init(&telnet, &transport, &io);
 *   (void)cli_telnet_negotiate(&telnet);
 *   cli_init(&cli, "host", &transport, NULL, cmd_pool, CMD_POOL_SIZE);
 *   cli_telnet_set_session(&telnet, &cli);
 *   cli_start(&cli);
 *   while (cli_session_engine(&cli) == CLI_OK) {
 *     ... wait for input unless cli_telnet_pending(&telnet) ...
 *   }
 * @endcode
 *
 * One @c cli_telnet_struct_t per connection; the module keeps no state of its own. It is not
 * thread-safe: one task runs a connection's session and calls its functions.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CLI_TELNET_UTILS_H
#define CLI_TELNET_UTILS_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "cli.h"

/* Symbol export for shared-library builds (same rules as OPENLIBCLI_API in cli.h). */
#ifndef OPENLIBCLI_API
#if defined(_WIN32) || defined(__CYGWIN__)
#if defined(CLI_SHARED)
#if defined(BUILD_LIB_SHARED)
#define OPENLIBCLI_API __declspec(dllexport)
#else
#define OPENLIBCLI_API __declspec(dllimport)
#endif
#else
#define OPENLIBCLI_API
#endif
#elif defined(CLI_SHARED) && defined(__GNUC__)
#define OPENLIBCLI_API __attribute__((visibility("default")))
#else
#define OPENLIBCLI_API
#endif
#endif

/** @defgroup CLI_Telnet_Utils Telnet Protocol
 *  @brief RFC 854 Telnet protocol, shared by the Telnet transports.
 *  @{
 */

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief Operation succeeded. */
#define CLI_TELNET_OK (0)

/** @brief Operation failed, or the connection is gone. */
#define CLI_TELNET_ERR (-1)

#ifndef CLI_TELNET_RX_SIZE
/** @brief Bytes taken from the connection per read, decoded in place (1 to 65535). */
#define CLI_TELNET_RX_SIZE 256U
#endif

#ifndef CLI_TELNET_MAX_SB_LEN
/** @brief Longest accepted sub-negotiation payload; longer (or unterminated) ones are dropped
 *         (5 to 65534: a NAWS block has 5 bytes). */
#define CLI_TELNET_MAX_SB_LEN 64U
#endif

#if (CLI_TELNET_RX_SIZE < 1) || (CLI_TELNET_RX_SIZE > 65535)
#error "CLI_TELNET_RX_SIZE must be 1 to 65535: the buffer is indexed with 16 bits"
#endif

#if (CLI_TELNET_MAX_SB_LEN < 5) || (CLI_TELNET_MAX_SB_LEN > 65534)
#error "CLI_TELNET_MAX_SB_LEN must be 5 to 65534: a NAWS block has 5 bytes, the count is 16 bits"
#endif

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/**
 * @brief A transport's I/O, which the module calls; @c ctx is passed back to each.
 */
typedef struct {
  /** Opaque transport context (a socket, a connection record). */
  void *ctx;
  /** Take up to @p max received bytes without waiting: returns how many (>0), 0 when none
   *  is waiting now, or <0 when the connection is gone (closed, reset, failed). */
  cli_transport_ret_t (*recv)(void *ctx, uint8_t *buf, cli_transport_buflen_t max);
  /** Send all @p len bytes (waiting at most the transport's own send timeout): returns
   *  @p len, or <0 on failure. */
  cli_transport_ret_t (*send)(void *ctx, const uint8_t *buf, cli_transport_buflen_t len);
  /** Push out what @c send queued, for a transport that queues (lwIP raw); NULL when
   *  @c send already transmits. Returns 0, or <0 on failure. */
  cli_transport_ret_t (*flush)(void *ctx);
} cli_telnet_io_t;

/**
 * @brief The protocol state of one connection.
 *
 * Allocate one per connection (statically or in the transport's context) and pass it to
 * @c cli_telnet_init(). Treat all fields as internal.
 */
typedef struct {
  cli_telnet_io_t io;       /**< The transport's I/O. */
  uint8_t state;            /**< IAC parser state. */
  uint8_t verb;             /**< DO / DONT / WILL / WONT waiting for its option byte. */
  uint16_t sb_len;          /**< Bytes taken in the current sub-negotiation. */
  uint8_t sb_buf[5];        /**< Its start: option, and the NAWS width and height (16 bits
                                 each, most significant byte first). */
  uint16_t window_width;    /**< Client window width (NAWS), 0 until reported. */
  bool window_width_due;    /**< @c window_width still waits for the input sent before it. */
  uint16_t window_width_at; /**< How much of @c rx_buf that input is. */
  cli_struct_t *cli;        /**< Session told about window size changes, or NULL. */
  bool local_echo;          /**< The client agreed that this end echoes. */
  bool local_sga;           /**< The client agreed to suppress-go-ahead here. */
  bool remote_naws;         /**< The client agreed to report its window size. */
  uint8_t pending;          /**< Our option requests still awaiting an answer. */
  uint8_t rx_buf[CLI_TELNET_RX_SIZE]; /**< Received bytes, decoded in place. */
  uint16_t rx_len;          /**< Decoded bytes in @c rx_buf. */
  uint16_t rx_pos;          /**< Next decoded byte to read. */
} cli_telnet_struct_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Prepare @p t for a new connection and fill the engine's transport vtable.
 *
 * Clears @p t, keeps a copy of @p io, and sets @p transport's @c available, @c read,
 * @c write and @c flush to the module (kind @c CLI_TRANSPORT_TELNET, @c ctx = @p t). Nothing
 * happens when an argument is NULL or @p io has no @c recv or @c send.
 *
 * @param[out] t          Protocol state; must outlive the session.
 * @param[out] transport  The engine's transport, for @c cli_init().
 * @param[in]  io         The connection's I/O (copied).
 */
OPENLIBCLI_API void cli_telnet_init(cli_telnet_struct_t *t, cli_transport_struct_t *transport,
                                    const cli_telnet_io_t *io);

/**
 * @brief Send this end's opening option requests.
 *
 * @c WILL ECHO, @c WILL SGA, @c DONT LINEMODE and @c DO NAWS, in one send. Call once, right
 * after @c cli_telnet_init(). The requests count as waiting for an answer only once sent.
 *
 * @param[in,out] t  Protocol state.
 *
 * @return @c CLI_TELNET_OK, or @c CLI_TELNET_ERR when the send failed.
 */
OPENLIBCLI_API int8_t cli_telnet_negotiate(cli_telnet_struct_t *t);

/**
 * @brief Tell a CLI session the client's window width, now and whenever it changes.
 *
 * The client reports its window size (NAWS) when the connection starts and after each
 * resize; the session's line editor uses the width for lines longer than one row
 * (@c cli_set_terminal_width()). Call after @c cli_init(); a width already reported is passed
 * on at once.
 *
 * @param[in,out] t    Protocol state.
 * @param[in]     cli  Session using this connection, or NULL to stop.
 */
OPENLIBCLI_API void cli_telnet_set_session(cli_telnet_struct_t *t, cli_struct_t *cli);

/**
 * @brief Whether decoded input or a window size is still waiting.
 *
 * A session loop that waits for the connection to become readable skips the wait while
 * this is true: the waiting bytes were already received.
 *
 * @param[in] t  Protocol state.
 *
 * @return @c true when the next engine call has something to take without receiving.
 */
OPENLIBCLI_API bool cli_telnet_pending(const cli_telnet_struct_t *t);

/**
 * @brief Send a Telnet No Operation (@c IAC @c NOP).
 *
 * A client that still has the connection ignores it (RFC 854); one that has dropped the
 * connection answers the segment with a reset, which the transport then reports. Call
 * between engine runs: it is output like any other.
 *
 * @param[in] t  Protocol state.
 *
 * @return @c CLI_TELNET_OK, or @c CLI_TELNET_ERR when the send failed.
 */
OPENLIBCLI_API int8_t cli_telnet_probe(cli_telnet_struct_t *t);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CLI_TELNET_UTILS_H */

/*################################### END OF FILE ######################################*/
