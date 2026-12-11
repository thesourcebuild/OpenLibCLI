/**
 * @file cli_transport_telnet.c
 * @brief Telnet transport for OpenLibCLI on POSIX sockets and Winsock.
 *
 * The socket side of a Telnet connection; the protocol is @c cli/utils/cli_telnet, which
 * calls this file's @c recv and @c send.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/
#include "cli_env_detect.h"
#include "cli_transport_telnet.h"

#include <stdio.h>
#include <string.h>

#if ENV_IS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#elif ENV_IS_UNIX_LIKE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

#if ENV_IS_WINDOWS
#define CLI_TELNET_INVALID_NATIVE_SOCKET INVALID_SOCKET
#else
#define CLI_TELNET_INVALID_NATIVE_SOCKET (-1)
#endif

/*=======================================================================================
 * Private Macros
 *=======================================================================================*/

#if ENV_IS_WINDOWS
/** @brief Close a TCP socket on Windows. */
#define CLI_TCP_CLOSE_SOCKET(socket_fd) closesocket(socket_fd)

/** @brief Socket receive wrapper. */
#define CLI_TELNET_SOCK_READ(sock, buf, len) recv((sock), (char *)(buf), (len), 0)

/** @brief Socket send wrapper. */
#define CLI_TELNET_SOCK_WRITE(sock, buf, len) send((sock), (const char *)(buf), (len), 0)

#elif ENV_IS_UNIX_LIKE
/** @brief Close a TCP socket on POSIX. */
#define CLI_TCP_CLOSE_SOCKET(socket_fd)      close(socket_fd)

/** @brief Socket receive wrapper. */
#define CLI_TELNET_SOCK_READ(sock, buf, len) read((sock), (buf), (len))

#ifdef MSG_NOSIGNAL
/** @brief Send flags: report EPIPE instead of raising SIGPIPE (Linux / BSD). */
#define CLI_TELNET_SEND_FLAGS MSG_NOSIGNAL
#else
/** @brief macOS has no MSG_NOSIGNAL; SO_NOSIGPIPE is set on the socket instead. */
#define CLI_TELNET_SEND_FLAGS 0
#endif

/** @brief Socket send wrapper. */
#define CLI_TELNET_SOCK_WRITE(sock, buf, len)                                                      \
  send((sock), (const char *)(buf), (len), CLI_TELNET_SEND_FLAGS)
#endif

/*=======================================================================================
 * Private Types
 *=======================================================================================*/

#if ENV_IS_WINDOWS
/** @brief Platform socket type on Windows. */
typedef SOCKET cli_sock_t;
#else
/** @brief Platform socket type on POSIX. */
typedef int32_t cli_sock_t;
#endif

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

#if ENV_IS_WINDOWS
static int32_t telnet_winsock_init(void);
#endif
static bool telnet_is_interrupted(void);
static int32_t telnet_wait_readable(cli_sock_t sock, uint32_t timeout_ms);
static void telnet_keepalive(cli_sock_t sock);

static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max);
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport,
                               int32_t fd) {
  cli_telnet_io_t io;

  if (ctx != NULL && transport != NULL) {
    ctx->fd = fd;
    io.ctx = ctx;
    io.recv = telnet_recv;
    io.send = telnet_send;
    io.flush = NULL; /* send() transmits (TCP_NODELAY) */
    cli_telnet_init(&ctx->telnet, transport, &io);
  }
}

int32_t cli_transport_telnet_listen(uint16_t port) {
  int32_t result = CLI_TELNET_INVALID_SOCKET;

#if ENV_IS_WINDOWS
  bool init_ok = (telnet_winsock_init() == CLI_TELNET_OK);
#else
  bool init_ok = true;
#endif

  if (init_ok) {
    cli_sock_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock != CLI_TELNET_INVALID_NATIVE_SOCKET) {

#if ENV_IS_WINDOWS
      {
        /* SO_REUSEADDR on Windows would let another process bind the same port. */
        BOOL yes = TRUE;
        (void)setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&yes, sizeof(yes));
      }
#else
      {
        int32_t yes = 1;
        (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
      }
#endif

      struct sockaddr_in addr;
      memset(&addr, 0, sizeof(addr));
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
      addr.sin_port = htons(port);

      if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sock, 4) != 0) {
        CLI_TCP_CLOSE_SOCKET(sock);
      } else {
        result = (int32_t)sock;
      }
    }
  }

  return result;
}

int32_t cli_transport_telnet_accept(int32_t listen_fd) {
  int32_t result = CLI_TELNET_INVALID_SOCKET;

  struct sockaddr_in peer;
#if ENV_IS_WINDOWS
  int32_t peer_len = (int32_t)sizeof(peer);
#else
  socklen_t peer_len = (socklen_t)sizeof(peer);
#endif

  cli_sock_t client = accept((cli_sock_t)listen_fd, (struct sockaddr *)&peer, &peer_len);
  if (client != CLI_TELNET_INVALID_NATIVE_SOCKET) {

    /* Reads wait in the session loop (cli_transport_telnet_wait()); the send timeout stops a
     * client that never reads its output from blocking the single-threaded server forever,
     * and keepalive frees it from a client that is gone. */
    telnet_keepalive(client);
#if ENV_IS_WINDOWS
    {
      BOOL nd = TRUE;
      DWORD snd_to = (DWORD)CLI_TELNET_SEND_TIMEOUT_MS;
      (void)setsockopt(client, IPPROTO_TCP, TCP_NODELAY, (const char *)&nd, sizeof(nd));
      (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char *)&snd_to, sizeof(snd_to));
    }
#else
    {
      int32_t nd = 1;
      struct timeval tv;
      tv.tv_sec = CLI_TELNET_SEND_TIMEOUT_MS / 1000;
      tv.tv_usec = (CLI_TELNET_SEND_TIMEOUT_MS % 1000) * 1000;
      (void)setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
      (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
      int32_t nosig = 1;
      (void)setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif
    }
#endif
    result = (int32_t)client;
  }

  return result;
}

void cli_transport_telnet_close(int32_t fd) {
  if (fd >= 0) {
    CLI_TCP_CLOSE_SOCKET((cli_sock_t)fd);
  }
}

int32_t cli_transport_telnet_wait(cli_transport_telnet_ctx_t *ctx, uint32_t timeout_ms) {
  int32_t result = 1; /* decoded input, or a window size, is still waiting */

  if (!cli_telnet_pending(&ctx->telnet)) {
    result = telnet_wait_readable((cli_sock_t)ctx->fd, timeout_ms);
  }

  return result;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* Socket Helpers -----------------------------------------------------------------------*/

#if ENV_IS_WINDOWS
/**
 * @brief Initialise Winsock for the Telnet transport.
 *
 * Ensures @c WSAStartup is called once per application lifecycle.
 *
 * @return @c CLI_TELNET_OK on success, @c CLI_TELNET_ERR on failure.
 */
static int32_t telnet_winsock_init(void) {
  static bool initialized = false;
  int32_t rc = CLI_TELNET_OK;

  if (!initialized) {
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
      rc = CLI_TELNET_ERR;
    } else {
      initialized = true;
    }
  }

  return rc;
}
#endif

/**
 * @brief Return whether the last socket call was interrupted by a signal.
 *
 * @return @c true when the call should simply be repeated.
 */
static bool telnet_is_interrupted(void) {
  bool interrupted;

#if ENV_IS_WINDOWS
  interrupted = (WSAGetLastError() == WSAEINTR);
#else
  interrupted = (errno == EINTR);
#endif

  return interrupted;
}

/**
 * @brief Wait until @p sock is readable or @p timeout_ms elapses.
 *
 * @param[in] sock        Connected socket.
 * @param[in] timeout_ms  Maximum wait in milliseconds.
 *
 * @return 1 if readable, 0 on timeout or signal interruption, -1 on error.
 */
static int32_t telnet_wait_readable(cli_sock_t sock, uint32_t timeout_ms) {
  int32_t ready;

#if ENV_IS_WINDOWS
  /* WinSock's fd_set is a list of handles (no FD_SETSIZE bitmap limit); nfds is ignored. */
  fd_set rfds;
  struct timeval tv;

  FD_ZERO(&rfds);
  FD_SET(sock, &rfds);
  tv.tv_sec = (long)(timeout_ms / 1000U);
  tv.tv_usec = (long)((timeout_ms % 1000U) * 1000U);
  ready = select(0, &rfds, NULL, NULL, &tv);
#else
  /* poll() works for any descriptor number; select() is undefined at fd >= FD_SETSIZE. */
  struct pollfd pfd;

  pfd.fd = sock;
  pfd.events = POLLIN;
  pfd.revents = 0;
  ready = poll(&pfd, 1, (int)timeout_ms);
  if (ready > 0 && (pfd.revents & POLLNVAL) != 0) {
    ready = -1;
    errno = EBADF;
  }
#endif
  if (ready < 0 && telnet_is_interrupted()) {
    ready = 0;
  }

  return (ready > 0) ? 1 : ((ready == 0) ? 0 : -1);
}

/**
 * @brief Turn on dead-client detection (TCP keepalive) for a connected socket.
 *
 * A client that is gone sends no FIN: without probes its connection, and with it this
 * single-client server, would stay taken (see @c CLI_TELNET_KEEPALIVE_IDLE_MS).
 *
 * @param[in] sock  Connected socket.
 */
static void telnet_keepalive(cli_sock_t sock) {
#if ENV_IS_WINDOWS
  struct tcp_keepalive keepalive;
  DWORD returned = 0U;

  /* Switches keepalive on with its idle time and interval, on every Windows version. */
  keepalive.onoff = 1U;
  keepalive.keepalivetime = CLI_TELNET_KEEPALIVE_IDLE_MS;
  keepalive.keepaliveinterval = CLI_TELNET_KEEPALIVE_INTERVAL_MS;
  (void)WSAIoctl(sock, SIO_KEEPALIVE_VALS, &keepalive, sizeof(keepalive), NULL, 0U, &returned,
                 NULL, NULL);
#ifdef TCP_KEEPCNT
  {
    DWORD count = CLI_TELNET_KEEPALIVE_COUNT;
    (void)setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, (const char *)&count, sizeof(count));
  }
#endif
#else
  int32_t on = 1;

  (void)setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
#if defined(TCP_KEEPIDLE) || defined(TCP_KEEPALIVE)
  {
    int32_t idle_s = (int32_t)(CLI_TELNET_KEEPALIVE_IDLE_MS / 1000U);
#if defined(TCP_KEEPIDLE)
    (void)setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &idle_s, sizeof(idle_s));
#else
    /* macOS: the idle time's name there. */
    (void)setsockopt(sock, IPPROTO_TCP, TCP_KEEPALIVE, &idle_s, sizeof(idle_s));
#endif
  }
#endif
#ifdef TCP_KEEPINTVL
  {
    int32_t interval_s = (int32_t)(CLI_TELNET_KEEPALIVE_INTERVAL_MS / 1000U);
    (void)setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &interval_s, sizeof(interval_s));
  }
#endif
#ifdef TCP_KEEPCNT
  {
    int32_t count = (int32_t)CLI_TELNET_KEEPALIVE_COUNT;
    (void)setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
  }
#endif
#endif
}

/* Protocol I/O (cli_telnet_io_t) -------------------------------------------------------*/

/**
 * @brief Take what the client has sent so far, without waiting (the session loop waits in
 *        @c cli_transport_telnet_wait()).
 *
 * @param[in]  raw_ctx  Telnet context.
 * @param[out] buf      Receives the bytes.
 * @param[in]  max      Room in @p buf.
 *
 * @return Bytes received (>0), 0 when none is waiting (or the read was interrupted by a
 *         signal), or @c CLI_TELNET_ERR when the client closed or the socket failed.
 */
static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max) {
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = 0;
  int32_t ready = telnet_wait_readable((cli_sock_t)ctx->fd, 0U);

  if (ready < 0) {
    result = CLI_TELNET_ERR;
  } else if (ready > 0) {
    cli_transport_ret_t received =
        (cli_transport_ret_t)CLI_TELNET_SOCK_READ((cli_sock_t)ctx->fd, buf, max);

    if (received < 0) {
      result = telnet_is_interrupted() ? 0 : CLI_TELNET_ERR;
    } else if (received == 0) {
      result = CLI_TELNET_ERR; /* the client closed the connection */
    } else {
      result = received;
    }
  } else {
    /* Nothing waiting. */
  }

  return result;
}

/**
 * @brief Transmit all bytes, blocking until done.
 *
 * Signal interruptions are retried; a send timeout (@c CLI_TELNET_SEND_TIMEOUT_MS) or a
 * closed peer is an error.
 *
 * @param[in] raw_ctx  Telnet context.
 * @param[in] buf      Data to transmit.
 * @param[in] len      Number of bytes.
 *
 * @return @p len on success, or @c CLI_TELNET_ERR.
 */
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len) {
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_buflen_t sent = 0;
  bool error = false;

  while (sent < len && !error) {
    int32_t rc = (int32_t)CLI_TELNET_SOCK_WRITE((cli_sock_t)ctx->fd, &buf[sent], len - sent);
    if (rc > 0) {
      sent += (cli_transport_buflen_t)rc;
    } else if (rc < 0 && telnet_is_interrupted()) {
      /* Interrupted by a signal before anything was sent: send again. */
    } else {
      error = true;
    }
  }

  return error ? (cli_transport_ret_t)CLI_TELNET_ERR : (cli_transport_ret_t)len;
}

/*################################### END OF FILE ######################################*/
