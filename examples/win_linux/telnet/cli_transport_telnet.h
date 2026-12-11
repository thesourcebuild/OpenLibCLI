/**
 * @file cli_transport_telnet.h
 * @brief Telnet transport for OpenLibCLI on POSIX sockets and Winsock.
 *
 * The socket side of a Telnet connection: listening, accepting (with the socket options),
 * waiting for input, closing, and the I/O the protocol module uses. The Telnet protocol
 * itself (option negotiation, IAC decoding, the window size) is @c cli/utils/cli_telnet,
 * shared with the other Telnet transports.
 *
 * After @c cli_transport_telnet_init(), the protocol is driven through the context's
 * @c telnet member: @c cli_telnet_negotiate() sends this end's option requests
 * (@c WILL ECHO, @c WILL SGA, @c DONT LINEMODE, @c DO NAWS) and @c cli_telnet_set_session()
 * passes the client's window width to the session.
 *
 * **Typical usage**
 * @code
 *   #define CLI_MAX_COMMANDS 64
 *
 *   int32_t conn = cli_transport_telnet_accept(listen_fd);
 *
 *   cli_transport_telnet_ctx_t ctx;
 *   cli_transport_struct_t     transport;
 *   cli_transport_telnet_init(&ctx, &transport, conn);
 *   (void)cli_telnet_negotiate(&ctx.telnet);
 *
 *   cli_struct_t       cli;
 *   cli_cmd_struct_t   cmd_pool[CLI_MAX_COMMANDS];
 *
 *   cli_init(&cli, "host", &transport, NULL, cmd_pool, CLI_MAX_COMMANDS);
 *   cli_telnet_set_session(&ctx.telnet, &cli);
 *   cli_add_builtin_cmds(&cli);
 *
 *   cli_start(&cli);
 *
 *   while (1) {
 *       if (cli_get_session_state(&cli) == CLI_SESSION_RUN) {
 *           (void)cli_transport_telnet_wait(&ctx, CLI_TRANSPORT_POLL_MS); // input, or a timer
 *       }
 *       if (cli_session_engine(&cli) != CLI_OK) break;
 *   }
 *
 *   cli_done(&cli);
 *   cli_transport_telnet_close(conn);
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
#include <utils/cli_telnet.h>

/** @defgroup CLI_Telnet Telnet Transport
 *  @brief Telnet sessions over POSIX sockets and Winsock.
 *  @{
 */

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

#ifndef CLI_TELNET_SEND_TIMEOUT_MS
/** @brief A send blocked for this long (client not reading) ends the session. */
#define CLI_TELNET_SEND_TIMEOUT_MS 5000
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

/** @brief Invalid socket / fd sentinel for Telnet helpers. */
#define CLI_TELNET_INVALID_SOCKET (-1)

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/**
 * @brief Context of one Telnet connection.
 *
 * Allocate one per accepted connection (stack or static); pass to
 * @c cli_transport_telnet_init(). @c telnet is the protocol state the @c cli_telnet_*
 * functions take; treat the rest as internal.
 */
typedef struct {
  int32_t fd;                 /**< Connected socket. */
  cli_telnet_struct_t telnet; /**< Protocol state (cli_telnet.h). */
} cli_transport_telnet_ctx_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Prepare @p ctx for the connection @p fd and fill the engine's transport vtable.
 *
 * @param[out] ctx        Caller-allocated context (must outlive the session).
 * @param[out] transport  Filled with the protocol module's @c available, @c read, @c write
 *                        and @c flush callbacks.
 * @param[in]  fd         Accepted socket (POSIX fd, or a Winsock @c SOCKET cast to
 *                        @c int32_t).
 */
void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport,
                               int32_t fd);

/**
 * @brief Create a listening TCP socket for Telnet sessions.
 *
 * @param[in] port  TCP port in host byte order.
 *
 * @return Listening fd (>=0) on success, @c CLI_TELNET_INVALID_SOCKET on error.
 */
int32_t cli_transport_telnet_listen(uint16_t port);

/**
 * @brief Accept one client from a Telnet listening socket.
 *
 * Configures @c TCP_NODELAY, @c SO_SNDTIMEO (@c CLI_TELNET_SEND_TIMEOUT_MS) and TCP
 * keepalive on the accepted socket; on macOS also @c SO_NOSIGPIPE.
 *
 * @param[in] listen_fd  Fd returned by @c cli_transport_telnet_listen().
 *
 * @return Connected client fd (>=0) on success, @c CLI_TELNET_INVALID_SOCKET on error.
 */
int32_t cli_transport_telnet_accept(int32_t listen_fd);

/**
 * @brief Wait until the client sends something, or @p timeout_ms elapses.
 *
 * Call it from the session loop before each @c cli_session_engine() call while the
 * session runs: the transport's reads do not wait, so each engine call returns promptly,
 * also while the client keeps typing (timers, the idle timeout and lockouts are checked
 * once per call). Returns at once while decoded input or a window size is still waiting
 * (@c cli_telnet_pending()).
 *
 * @param[in] ctx         Telnet context (set by @c cli_transport_telnet_init()).
 * @param[in] timeout_ms  Longest wait, e.g. @c CLI_TRANSPORT_POLL_MS.
 *
 * @return 1 when input is waiting, 0 on timeout, -1 on a socket error (the next engine call
 *         reports it).
 */
int32_t cli_transport_telnet_wait(cli_transport_telnet_ctx_t *ctx, uint32_t timeout_ms);

/**
 * @brief Close a Telnet socket.
 *
 * Safe to call with an invalid fd.
 *
 * @param[in] fd  Socket fd to close.
 */
void cli_transport_telnet_close(int32_t fd);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* OPENLIBCLI_TELNET_H */

/*################################### END OF FILE ######################################*/
