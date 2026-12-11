/**
 * @file cli_transport_telnet.c
 * @brief ESP-IDF (lwIP sockets) Telnet transport adapter implementation for OpenLibCLI.
 *
 * The client socket's I/O: its options, a non-blocking receive and a bounded send. The
 * Telnet protocol (negotiation, decoding the input, escaping the output, the window size)
 * is the shared module utils/cli_telnet, which this file gives that I/O.
 *
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <string.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <errno.h>
#include "cli_transport_telnet.h"

#ifndef CLI_TELNET_SEND_TIMEOUT_MS
/* How long a send may wait for a client that does not read its output: the session then
 * ends instead of the CLI task blocking forever. */
#define CLI_TELNET_SEND_TIMEOUT_MS 5000
#endif

/* Dead-client detection (TCP keepalive): a client that sends nothing for
 * CLI_TELNET_KEEPALIVE_IDLE_S is probed; when CLI_TELNET_KEEPALIVE_COUNT probes, sent
 * CLI_TELNET_KEEPALIVE_INTERVAL_S apart, go unanswered (powered off, out of range, its
 * WiFi dropped), the connection is dropped and the session ends, so the server is free for
 * the next client. A connected client answers the probes whether or not anyone types. */
#ifndef CLI_TELNET_KEEPALIVE_IDLE_S
#define CLI_TELNET_KEEPALIVE_IDLE_S 60
#endif
#ifndef CLI_TELNET_KEEPALIVE_INTERVAL_S
#define CLI_TELNET_KEEPALIVE_INTERVAL_S 10
#endif
#ifndef CLI_TELNET_KEEPALIVE_COUNT
#define CLI_TELNET_KEEPALIVE_COUNT 3
#endif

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

static void telnet_socket_setup(int fd);
static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max);
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx,
                               cli_transport_struct_t *transport,
                               int client_fd)
{
  if (ctx && transport)
  {
    cli_telnet_io_t io;

    ctx->client_fd = client_fd;
    if (client_fd >= 0)
    {
      telnet_socket_setup(client_fd);
    }

    io.ctx = ctx;
    io.recv = telnet_recv;
    io.send = telnet_send;
    io.flush = NULL; /* TCP_NODELAY: each send goes out at once */
    cli_telnet_init(&ctx->telnet, transport, &io);
  }
}

bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx)
{
  bool connected = false;

  if (ctx && ctx->client_fd >= 0)
  {
    connected = true;
  }

  return connected;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/
/**
 * @brief Set the options of a client socket: no Nagle delay, a bounded send wait and
 *        dead-client detection.
 * @param[in] fd Client socket.
 */
static void telnet_socket_setup(int fd)
{
  int on = 1;
  int keep_idle = CLI_TELNET_KEEPALIVE_IDLE_S;
  int keep_interval = CLI_TELNET_KEEPALIVE_INTERVAL_S;
  int keep_count = CLI_TELNET_KEEPALIVE_COUNT;
  struct timeval send_timeout;

  /* Disable Nagle's algorithm to reduce lag for interactive CLI */
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
  /* send() blocks while the client's receive window is full: bound that wait, so a
   * client that stops reading ends its session instead of stalling the device. */
  send_timeout.tv_sec = CLI_TELNET_SEND_TIMEOUT_MS / 1000;
  send_timeout.tv_usec = (CLI_TELNET_SEND_TIMEOUT_MS % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
  /* A client that vanished without closing (no FIN / RST) is detected by keepalive
   * probes; recv() then fails and the session ends. */
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &keep_idle, sizeof(keep_idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &keep_interval, sizeof(keep_interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &keep_count, sizeof(keep_count));
}

/**
 * @brief Take what the client has sent so far, without waiting (the module's @c recv).
 * @param[in]  raw_ctx Transport context.
 * @param[out] buf     Receives the raw bytes.
 * @param[in]  max     Room in @p buf.
 * @return Bytes received, 0 when none have arrived, or @c CLI_TELNET_ERR when the
 *         connection is gone (closed by the client, reset, or a socket error).
 */
static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max)
{
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (ctx->client_fd >= 0)
  {
    ssize_t n;

    do
    {
      n = recv(ctx->client_fd, buf, (size_t)max, MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);

    if (n > 0)
    {
      result = (cli_transport_ret_t)n;
    }
    else if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN))
    {
      /* Nothing yet. A connection the peer reset no longer has a peer. */
      struct sockaddr_in peer;
      socklen_t peerlen = sizeof(peer);

      result = (getpeername(ctx->client_fd, (struct sockaddr *)&peer, &peerlen) < 0)
                   ? CLI_TELNET_ERR
                   : 0;
    }
    else
    {
      /* 0: the client closed the connection; otherwise a socket error. */
    }
  }

  return result;
}

/**
 * @brief Send all bytes to the client (the module's @c send).
 * @param[in] raw_ctx Transport context.
 * @param[in] buf     Bytes to send.
 * @param[in] len     Number of bytes.
 * @return @p len, or @c CLI_TELNET_ERR when the connection is gone or the client did not
 *         take its output within @c CLI_TELNET_SEND_TIMEOUT_MS.
 */
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len)
{
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;
  size_t sent = 0;
  bool failed = (ctx->client_fd < 0);

  while (!failed && sent < (size_t)len)
  {
    ssize_t n = send(ctx->client_fd, buf + sent, (size_t)len - sent, 0);

    if (n > 0)
    {
      sent += (size_t)n;
    }
    else if (n < 0 && errno == EINTR)
    {
      /* Interrupted before anything was sent: again. */
    }
    else
    {
      failed = true;
    }
  }

  if (!failed)
  {
    result = (cli_transport_ret_t)len;
  }

  return result;
}

/*################################### END OF FILE ######################################*/
