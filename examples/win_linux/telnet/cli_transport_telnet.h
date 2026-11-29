/**
 * @file cli_transport_telnet.h
 * @brief Telnet transport layer for OpenLibCLI.
 *
 * Handles RFC 854 IAC option negotiation and presents a clean byte stream to
 * the CLI engine. Works on both POSIX sockets and Winsock.
 *
 * The transport sends the following options to the client immediately after
 * connection (via @c cli_telnet_negotiate()):
 * - @c WILL ECHO      - server handles echo, not the client
 * - @c WILL SGA       - suppress go-ahead (full-duplex)
 * - @c DONT LINEMODE  - character-at-a-time mode
 * - @c DO   NAWS      - client reports window size (optional)
 *
 * **Typical usage**
 * @code
 *   #define CLI_MAX_COMMANDS 64
 *
 *   int32_t conn = cli_tcp_accept(listen_fd);
 *
 *   cli_telnet_ctx_struct_t  ctx;
 *   cli_transport_struct_t   transport;
 *   cli_telnet_init(&ctx, &transport, conn);
 *   cli_telnet_negotiate(&ctx);
 *
 *   cli_struct_t       cli;
 *   cli_cmd_struct_t   cmd_pool[CLI_MAX_COMMANDS];
 *
 *   cli_init(&cli, "host", &transport, NULL, cmd_pool, CLI_MAX_COMMANDS);
 *   cli_telnet_set_session(&ctx, &cli);
 *   cli_add_builtin_cmds(&cli);
 *
 *   cli_start(&cli);
 *
 *   while (1) {
 *       if (cli_get_session_state(&cli) == CLI_SESSION_RUN) {
 *           (void)cli_telnet_wait(&ctx, CLI_TRANSPORT_POLL_MS); // input, or a timer
 *       }
 *       if (cli_session_engine(&cli) != CLI_OK) break;
 *   }
 *
 *   cli_done(&cli);
 *   cli_tcp_close(conn);
 * @endcode
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OPENLIBCLI_TELNET_H
#define OPENLIBCLI_TELNET_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <cli.h>

/** @defgroup CLI_Telnet Telnet Transport
 *  @brief RFC 854 Telnet IAC negotiation and byte-stream transport.
 *  @{
 */

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief Operation succeeded. */
#define CLI_TELNET_OK (0)

/** @brief Operation failed or the peer disconnected. */
#define CLI_TELNET_ERR (-1)

#ifndef CLI_TELNET_SEND_TIMEOUT_MS
/** @brief A send blocked for this long (client not reading) ends the session. */
#define CLI_TELNET_SEND_TIMEOUT_MS 5000
#endif

#ifndef CLI_TELNET_MAX_SB_LEN
/** @brief Longest accepted sub-negotiation payload; longer (or unterminated) ones are dropped. */
#define CLI_TELNET_MAX_SB_LEN 64U
#endif

/* Dead-client detection (TCP keepalive): a client that sends nothing for
 * CLI_TELNET_KEEPALIVE_IDLE_MS is probed; when CLI_TELNET_KEEPALIVE_COUNT probes, sent
 * CLI_TELNET_KEEPALIVE_INTERVAL_MS apart, go unanswered (powered off, out of range, its
 * network gone), the connection is dropped and the session ends, so the server is free for
 * the next client. A connected client answers the probes whether or not anyone types. */
#ifndef CLI_TELNET_KEEPALIVE_IDLE_MS
/** @brief Silence before the first keepalive probe. */
#define CLI_TELNET_KEEPALIVE_IDLE_MS 60000U
#endif
#ifndef CLI_TELNET_KEEPALIVE_INTERVAL_MS
/** @brief Time between unanswered keepalive probes. */
#define CLI_TELNET_KEEPALIVE_INTERVAL_MS 10000U
#endif
#ifndef CLI_TELNET_KEEPALIVE_COUNT
/** @brief Unanswered probes before the connection is dropped (Windows before 10 version 1703
 *         always sends 10). */
#define CLI_TELNET_KEEPALIVE_COUNT 3U
#endif

/*=======================================================================================
 * Public Macros
 *=======================================================================================*/

/* No public function-like macros. */

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/**
 * @brief Context block for the Telnet transport.
 *
 * Allocate one per accepted connection (stack or static); pass to
 * @c cli_telnet_init(). Treat all fields as internal state.
 */
typedef struct {
  int32_t fd;            /**< Connected socket file descriptor. */
  uint8_t state;         /**< IAC parser state. */
  uint8_t verb;          /**< IAC verb byte being processed. */
  uint16_t sb_len;       /**< Bytes consumed in the current sub-negotiation. */
  uint8_t sb_buf[5];     /**< Start of the current sub-negotiation: option and the
                              window size of NAWS (width, height; 16 bits each). */
  uint16_t window_width; /**< Client window width (NAWS), 0 until reported. */
  bool window_width_due;    /**< @c window_width still waits for the input sent before it. */
  uint16_t window_width_at; /**< How much of @c rx_buf that input is. */
  cli_struct_t *cli;     /**< Session told about window size changes, or NULL. */
  bool negotiated;       /**< True once initial option negotiation has been sent. */
  bool local_echo;       /**< True once the peer agreed that this end echoes. */
  bool local_sga;        /**< True once the peer agreed to suppress-go-ahead here. */
  bool remote_naws;      /**< True once the peer agreed to send its window size. */
  uint8_t pending;       /**< Our option requests still awaiting an answer. */
  uint8_t rx_buf[256];   /**< Receive staging buffer. */
  uint16_t rx_len;       /**< Bytes currently stored in @c rx_buf. */
  uint16_t rx_pos;       /**< Read cursor within @c rx_buf. */
  uint8_t tx_buf[64];    /**< Reserved transmit staging buffer. */
  uint16_t tx_len;       /**< Reserved transmit staging length. */
} cli_telnet_ctx_struct_t;

/** @brief Invalid socket / fd sentinel for Telnet helpers. */
#define CLI_TELNET_INVALID_SOCKET (-1)

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/* No externally visible data variables. */

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Initialise a Telnet transport context and fill the vtable.
 *
 * Zeroes @p ctx, stores @p fd, and wires the @c available, @c read,
 * @c write, and @c flush callbacks into @p transport.
 *
 * @param[out] ctx        Caller-allocated context (must outlive the session).
 * @param[out] transport  Filled with @c available, @c read, @c write, and @c flush callbacks.
 * @param[in]  fd         Accepted socket fd (POSIX @c int32_t or Winsock
 *                        @c SOCKET cast to @c int32_t).
 */
void cli_telnet_init(cli_telnet_ctx_struct_t *ctx, cli_transport_struct_t *transport, int32_t fd);

/**
 * @brief Send the initial IAC option bundle to the connected client.
 *
 * Transmits @c WILL ECHO, @c WILL SGA, @c DONT LINEMODE, and @c DO NAWS in
 * one write. Call once immediately after @c cli_telnet_init().
 *
 * @param[in] ctx  Initialised Telnet context.
 */
void cli_telnet_negotiate(cli_telnet_ctx_struct_t *ctx);

/**
 * @brief Tell a CLI session the client's window width, now and whenever it changes.
 *
 * The client reports its window size (NAWS) when the connection starts and after each
 * resize; the session's line editor uses the width for lines longer than one row
 * (@c cli_set_terminal_width()). Call after @c cli_init(); a width already reported is
 * passed on at once.
 *
 * @param[in] ctx  Initialised Telnet context.
 * @param[in] cli  Session using this connection, or @c NULL to stop.
 */
void cli_telnet_set_session(cli_telnet_ctx_struct_t *ctx, cli_struct_t *cli);

/**
 * @brief Create a listening TCP socket for Telnet sessions.
 *
 * @param[in] port  TCP port in host byte order.
 *
 * @return Listening fd (>=0) on success, @c CLI_TELNET_INVALID_SOCKET on error.
 */
int32_t cli_telnet_listen(uint16_t port);

/**
 * @brief Accept one client from a Telnet listening socket.
 *
 * Configures @c TCP_NODELAY and @c SO_SNDTIMEO (@c CLI_TELNET_SEND_TIMEOUT_MS)
 * on the accepted client socket; on macOS also @c SO_NOSIGPIPE.
 *
 * @param[in] listen_fd  Fd returned by @c cli_telnet_listen().
 *
 * @return Connected client fd (>=0) on success, @c CLI_TELNET_INVALID_SOCKET on error.
 */
int32_t cli_telnet_accept(int32_t listen_fd);

/**
 * @brief Wait until the client sends something, or @p timeout_ms elapses.
 *
 * Call it from the session loop before each @c cli_session_engine() call while the
 * session runs: the transport's reads do not wait, so each engine call returns promptly,
 * also while the client keeps typing (timers, the idle timeout and lockouts are checked
 * once per call). Returns at once while decoded input or a window size is still waiting.
 *
 * @param[in] ctx         Telnet context (set by cli_telnet_init).
 * @param[in] timeout_ms  Longest wait, e.g. @c CLI_TRANSPORT_POLL_MS.
 *
 * @return 1 when input is waiting, 0 on timeout, -1 on a socket error (the next engine call
 *         reports it).
 */
int32_t cli_telnet_wait(cli_telnet_ctx_struct_t *ctx, uint32_t timeout_ms);

/**
 * @brief Read raw socket data and process IAC negotiation.
 *
 * Reads the bytes the client has sent so far, without waiting, runs the telnet IAC state
 * machine, and appends decoded user bytes to the internal rx buffer. The transport's
 * @c available callback calls this automatically; applications normally do
 * not need to call it directly.
 *
 * @param[in] ctx  Telnet context (set by cli_telnet_init).
 *
 * @return @c CLI_OK on success (or no data available),
 *         @c CLI_ERR on disconnect or fatal socket error.
 */
int8_t cli_telnet_handler(cli_telnet_ctx_struct_t *ctx);

/**
 * @brief Close a Telnet socket.
 *
 * Safe to call with an invalid fd.
 *
 * @param[in] fd  Socket fd to close.
 */
void cli_telnet_close(int32_t fd);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* OPENLIBCLI_TELNET_H */

/*################################### END OF FILE ######################################*/
