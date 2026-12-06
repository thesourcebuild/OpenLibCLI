/**
 * @file cli_transport_telnet.c
 * @brief ESP-IDF (lwIP sockets) Telnet transport adapter implementation for OpenLibCLI.
 *
 * Implements Telnet IAC negotiation, option responses, protocol-byte
 * stripping on receive, and IAC escaping on transmit for a connected
 * client socket.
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

#define CLI_TELNET_OK (0)
#define CLI_TELNET_ERR (-1)

#define TELNET_IAC 255U
#define TELNET_DONT 254U
#define TELNET_DO 253U
#define TELNET_WONT 252U
#define TELNET_WILL 251U
#define TELNET_SB 250U
#define TELNET_EL 248U  /* Erase Line */
#define TELNET_EC 247U  /* Erase Character */
#define TELNET_AYT 246U /* Are You There */
#define TELNET_SE 240U

#define TELNET_OPT_ECHO 1U
#define TELNET_OPT_SGA 3U
#define TELNET_OPT_NAWS 31U
#define TELNET_OPT_LINEMODE 34U

#define TELNET_PENDING_ECHO 0x01U /* our WILL ECHO is awaiting DO / DONT */
#define TELNET_PENDING_SGA 0x02U  /* our WILL SGA is awaiting DO / DONT */
#define TELNET_PENDING_NAWS 0x04U /* our DO NAWS is awaiting WILL / WONT */

#define TELNET_STATE_NORMAL 0U
#define TELNET_STATE_IAC 1U
#define TELNET_STATE_VERB 2U
#define TELNET_STATE_SB 3U
#define TELNET_STATE_SB_IAC 4U

#ifndef CLI_TELNET_MAX_SB_LEN
/* Longest sub-negotiation payload accepted; a longer block (no IAC SE from a broken client)
 * is abandoned so it cannot swallow the input that follows. */
#define CLI_TELNET_MAX_SB_LEN 64U
#endif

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
/** @brief Initial IAC option bundle transmitted by @c cli_telnet_negotiate(). */
static const uint8_t s_telnet_negotiation[] = {
    TELNET_IAC,
    TELNET_WILL,
    TELNET_OPT_ECHO,
    TELNET_IAC,
    TELNET_WILL,
    TELNET_OPT_SGA,
    TELNET_IAC,
    TELNET_DONT,
    TELNET_OPT_LINEMODE,
    TELNET_IAC,
    TELNET_DO,
    TELNET_OPT_NAWS,
};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static int telnet_fd_from_ctx(cli_telnet_ctx_struct_t *ctx);
static bool cli_telnet_option_update(cli_telnet_ctx_struct_t *ctx, bool *enabled, uint8_t bit,
                                     bool enable);
static void cli_telnet_respond(cli_telnet_ctx_struct_t *ctx, uint8_t verb, uint8_t opt);
static bool cli_telnet_process_byte(cli_telnet_ctx_struct_t *ctx, uint8_t byte, uint8_t *out);
static bool cli_telnet_command(cli_telnet_ctx_struct_t *ctx, uint8_t byte, uint8_t *out);
static void cli_telnet_sb_byte(cli_telnet_ctx_struct_t *ctx, uint8_t byte);
static void cli_telnet_sb_end(cli_telnet_ctx_struct_t *ctx);
static void cli_telnet_width_deliver(cli_telnet_ctx_struct_t *ctx);
static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx, const uint8_t *buf, cli_transport_buflen_t len);
static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx);
static int cli_telnet_send_all(int fd, const uint8_t *buf, int len);
static void cli_telnet_socket_setup(int fd);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_init(cli_telnet_ctx_struct_t *ctx,
                               cli_transport_struct_t *transport,
                               int client_fd)
{
  if (ctx && transport)
  {
    memset(ctx, 0, sizeof(*ctx));
    ctx->client_fd = client_fd;
    ctx->state = TELNET_STATE_NORMAL;

    if (client_fd >= 0)
    {
      cli_telnet_socket_setup(client_fd);
    }

    transport->available = cli_telnet_transport_available;
    transport->read = cli_telnet_transport_read;
    transport->write = cli_telnet_transport_write;
    transport->flush = cli_telnet_transport_flush;
    transport->ctx = ctx;
    transport->kind = CLI_TRANSPORT_TELNET;
  }
}

void cli_transport_telnet_set_client(cli_telnet_ctx_struct_t *ctx, int client_fd)
{
  if (ctx)
  {
    ctx->client_fd = client_fd;
    ctx->state = TELNET_STATE_NORMAL;
    ctx->verb = 0;
    ctx->sb_len = 0;
    ctx->window_width = 0; /* the next client reports its own */
    ctx->window_width_due = false;
    ctx->window_width_at = 0;
    ctx->negotiated = false;
    ctx->local_echo = false;
    ctx->local_sga = false;
    ctx->remote_naws = false;
    ctx->pending = 0U;
    ctx->rx_len = 0;
    ctx->rx_pos = 0;

    if (client_fd >= 0)
    {
      cli_telnet_socket_setup(client_fd);
    }
  }
}

void cli_transport_telnet_negotiate(cli_telnet_ctx_struct_t *ctx)
{
  int fd = telnet_fd_from_ctx(ctx);
  int8_t rc = CLI_TELNET_ERR;

  if (fd >= 0)
  {
    rc = cli_telnet_send_all(fd, s_telnet_negotiation,
                             (int)sizeof(s_telnet_negotiation));
  }

  if (rc >= 0)
  {
    ctx->negotiated = true;
    /* Options take effect only once the peer answers (RFC 1143); until then the requests
     * are pending. DONT LINEMODE asks for the default state and expects no answer. */
    ctx->pending = (uint8_t)(TELNET_PENDING_ECHO | TELNET_PENDING_SGA | TELNET_PENDING_NAWS);
  }
}

void cli_transport_telnet_set_session(cli_telnet_ctx_struct_t *ctx, cli_struct_t *cli)
{
  if (ctx)
  {
    ctx->cli = cli;
    if (cli != NULL && ctx->window_width > 0U)
    {
      cli_set_terminal_width(cli, ctx->window_width);
    }
  }
}

bool cli_transport_telnet_client_connected(const cli_telnet_ctx_struct_t *ctx)
{
  bool connected = false;

  if (ctx && ctx->client_fd >= 0)
  {
    connected = true;
  }

  return connected;
}

int8_t cli_telnet_handler(cli_telnet_ctx_struct_t *ctx)
{
  int fd = telnet_fd_from_ctx(ctx);
  int8_t result = CLI_OK;

  if (!ctx)
  {
    result = CLI_ERR;
  }
  else if (ctx->rx_pos < ctx->rx_len)
  {
    result = CLI_OK;
  }
  else if (fd < 0)
  {
    result = CLI_ERR;
  }
  else
  {
    int n;

    cli_telnet_width_deliver(ctx); /* the input before it has all been handled */
    n = recv(fd, ctx->rx_buf, (int)sizeof(ctx->rx_buf), MSG_DONTWAIT);
    if (n > 0)
    {
      /* Decoded in place: rx_len counts the decoded bytes so far (a window size records
       * where it falls among them). */
      ctx->rx_len = 0;
      ctx->rx_pos = 0;
      for (int i = 0; i < n && ctx->rx_len < sizeof(ctx->rx_buf); i++)
      {
        uint8_t out;
        if (cli_telnet_process_byte(ctx, ctx->rx_buf[i], &out))
        {
          ctx->rx_buf[ctx->rx_len++] = out;
        }
      }
      if (ctx->rx_pos < ctx->rx_len)
      {
        result = CLI_OK;
      }
    }
    else if (n == 0)
    {
      result = CLI_ERR;
    }
    else
    {
      result = (errno == EWOULDBLOCK || errno == EAGAIN) ? CLI_OK : CLI_ERR;
    }

    if (result == CLI_OK && ctx->rx_pos >= ctx->rx_len)
    {
      struct sockaddr_in peer;
      socklen_t peerlen = sizeof(peer);
      if (getpeername(fd, (struct sockaddr *)&peer, &peerlen) < 0)
      {
        result = CLI_ERR;
      }
    }
  }

  return result;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/
/**
 * @brief Set the options of a client socket: no Nagle delay, a bounded send wait and
 *        dead-client detection.
 * @param[in] fd Client socket.
 */
static void cli_telnet_socket_setup(int fd)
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
 * @brief Helper to cast the opaque handle back to an Arduino Client.
 * @param[in] ctx Telnet context.
 * @return Pointer to the Client object, or @c NULL if invalid.
 */
static int telnet_fd_from_ctx(cli_telnet_ctx_struct_t *ctx)
{
  int fd = -1;
  if (ctx && ctx->client_fd >= 0)
  {
    fd = ctx->client_fd;
  }
  return fd;
}

/**
 * @brief Block-transmit bytes over the network client.
 * @param[in] client Arduino network client.
 * @param[in] buf    Data buffer to transmit.
 * @param[in] len    Number of bytes to transmit.
 * @return Total bytes sent, or @c CLI_TELNET_ERR on failure.
 */
static int cli_telnet_send_all(int fd, const uint8_t *buf, int len)
{
  cli_transport_buflen_t sent = 0;
  cli_transport_ret_t result = len;

  while (sent < len && result >= 0)
  {
    int n = send(fd, buf + sent, (size_t)(len - sent), 0);
    if (n <= 0)
    {
      result = CLI_TELNET_ERR;
    }
    else
    {
      sent += n;
    }
  }

  if (result >= 0)
  {
    result = sent;
  }

  return result;
}

/**
 * @brief Apply a peer's answer or request for one option we track (RFC 1143).
 *
 * @param[in,out] ctx      Telnet context (pending request bits).
 * @param[in,out] enabled  The option's current state.
 * @param[in]     bit      The option's @c TELNET_PENDING_* bit.
 * @param[in]     enable   @c true for DO / WILL, @c false for DONT / WONT.
 *
 * @return @c true when a reply must be sent (a new request that changes the state);
 *         answers to our own pending requests and redundant requests get none.
 */
static bool cli_telnet_option_update(cli_telnet_ctx_struct_t *ctx, bool *enabled, uint8_t bit,
                                     bool enable)
{
  bool reply = false;

  if ((ctx->pending & bit) != 0U)
  {
    /* Answer to our request: accept the peer's decision, never acknowledge it. */
    ctx->pending = (uint8_t)(ctx->pending & (uint8_t)~bit);
    *enabled = enable;
  }
  else if (*enabled != enable)
  {
    /* The peer asks for a change: agree, and confirm it. */
    *enabled = enable;
    reply = true;
  }
  else
  {
    /* Already in the requested state: no reply (prevents negotiation loops). */
  }

  return reply;
}

/**
 * @brief Respond to an incoming IAC option negotiation request.
 *
 * ECHO and SGA (performed here) and NAWS (performed by the peer) are supported and tracked;
 * every other option stays disabled: a request to enable it is refused, a request to disable
 * it needs no reply.
 *
 * @param[in] ctx   Telnet context carrying the socket fd.
 * @param[in] verb  Telnet verb byte.
 * @param[in] opt   Telnet option byte.
 */
static void cli_telnet_respond(cli_telnet_ctx_struct_t *ctx, uint8_t verb, uint8_t opt)
{
  int fd = telnet_fd_from_ctx(ctx);
  uint8_t response[3];
  bool send_response = false;
  bool enable = (verb == TELNET_DO || verb == TELNET_WILL);

  response[0] = TELNET_IAC;

  switch (verb)
  {
  case TELNET_DO:
  case TELNET_DONT:
    /* Options this end would perform. */
    if (opt == TELNET_OPT_ECHO)
    {
      send_response = cli_telnet_option_update(ctx, &ctx->local_echo, TELNET_PENDING_ECHO, enable);
    }
    else if (opt == TELNET_OPT_SGA)
    {
      send_response = cli_telnet_option_update(ctx, &ctx->local_sga, TELNET_PENDING_SGA, enable);
    }
    else
    {
      send_response = enable; /* refuse DO; DONT for a disabled option needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_WILL : TELNET_WONT;
    break;

  case TELNET_WILL:
  case TELNET_WONT:
    /* Options the peer would perform. */
    if (opt == TELNET_OPT_NAWS)
    {
      send_response = cli_telnet_option_update(ctx, &ctx->remote_naws, TELNET_PENDING_NAWS, enable);
    }
    else
    {
      send_response = enable; /* refuse WILL (LINEMODE too); WONT needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_DO : TELNET_DONT;
    break;

  default:
    break;
  }

  if (send_response && fd >= 0)
  {
    response[2] = opt;
    (void)cli_telnet_send_all(fd, response, 3);
  }
}

/**
 * @brief Process one byte through the IAC state machine.
 *
 * Feeds a single raw byte into the telnet state machine, which either
 * stores decoded user data into the rx buffer or triggers IAC negotiation
 * responses via @c cli_telnet_respond().
 *
 * @param[in,out] ctx  Telnet context (state machine state + rx buffer).
 * @param[in]     byte The next byte from the raw socket read.
 */
static bool cli_telnet_process_byte(cli_telnet_ctx_struct_t *ctx, uint8_t byte, uint8_t *out)
{
  bool stored = false;

  switch (ctx->state)
  {
  case TELNET_STATE_NORMAL:
    if (byte == TELNET_IAC)
    {
      ctx->state = TELNET_STATE_IAC;
    }
    else if (byte != '\0')
    {
      *out = byte;
      stored = true;
    }
    break;

  case TELNET_STATE_IAC:
    stored = cli_telnet_command(ctx, byte, out);
    break;

  case TELNET_STATE_VERB:
    cli_telnet_respond(ctx, ctx->verb, byte);
    ctx->state = TELNET_STATE_NORMAL;
    break;

  case TELNET_STATE_SB:
    if (byte == TELNET_IAC)
    {
      ctx->state = TELNET_STATE_SB_IAC;
    }
    else
    {
      cli_telnet_sb_byte(ctx, byte);
    }
    break;

  case TELNET_STATE_SB_IAC:
    if (byte == TELNET_SE)
    {
      cli_telnet_sb_end(ctx);
      ctx->state = TELNET_STATE_NORMAL;
    }
    else if (byte == TELNET_IAC)
    {
      /* An escaped 0xFF is one payload byte: it counts towards the limit like any other. */
      ctx->state = TELNET_STATE_SB;
      cli_telnet_sb_byte(ctx, 0xFFU);
    }
    else
    {
      /* IAC <command> inside SB: the block was never terminated. The command is handled as
       * after any IAC, which ends the block. */
      stored = cli_telnet_command(ctx, byte, out);
    }
    break;

  default:
    ctx->state = TELNET_STATE_NORMAL;
    break;
  }

  return stored;
}

/**
 * @brief Act on the byte that follows an @c IAC.
 *
 * Used in the @c IAC state, and for an @c IAC followed by a command inside a sub-negotiation
 * that was never terminated with @c IAC @c SE.
 *
 * @param[in,out] ctx   Telnet context.
 * @param[in]     byte  The byte after @c IAC.
 * @param[out]    out   Receives the data byte, when there is one.
 *
 * @return @c true when a data byte was stored in @p out.
 */
static bool cli_telnet_command(cli_telnet_ctx_struct_t *ctx, uint8_t byte, uint8_t *out)
{
  bool stored = false;

  ctx->state = TELNET_STATE_NORMAL;
  if (byte == TELNET_IAC)
  {
    *out = 0xFF;
    stored = true;
  }
  else if (byte == TELNET_DO || byte == TELNET_DONT || byte == TELNET_WILL ||
           byte == TELNET_WONT)
  {
    ctx->verb = byte;
    ctx->state = TELNET_STATE_VERB;
  }
  else if (byte == TELNET_SB)
  {
    ctx->state = TELNET_STATE_SB;
    ctx->sb_len = 0;
  }
  else if (byte == TELNET_EC)
  {
    /* Editing commands become the line editor's keys (Backspace, Ctrl-U); "are you there"
     * is answered with a bell, which leaves the line being edited intact. Others (NOP, GA,
     * IP, AO, BRK, DM) mean nothing to a line editor. */
    *out = 0x08U;
    stored = true;
  }
  else if (byte == TELNET_EL)
  {
    *out = 0x15U;
    stored = true;
  }
  else if (byte == TELNET_AYT)
  {
    static const uint8_t bell = 0x07U;
    int fd = telnet_fd_from_ctx(ctx);
    if (fd >= 0)
    {
      (void)cli_telnet_send_all(fd, &bell, 1);
    }
  }
  else
  {
    /* Ignored. */
  }

  return stored;
}

/* Take one payload byte of a sub-negotiation (after IAC SB); its start (option, NAWS window
 * size) is kept for cli_telnet_sb_end(). A block longer than CLI_TELNET_MAX_SB_LEN (no IAC SE
 * from a broken client) is given up, so input is not swallowed forever: the remaining bytes
 * are treated as normal data. */
static void cli_telnet_sb_byte(cli_telnet_ctx_struct_t *ctx, uint8_t byte)
{
  if (ctx->sb_len < sizeof(ctx->sb_buf))
  {
    ctx->sb_buf[ctx->sb_len] = byte;
  }
  ctx->sb_len++;
  if (ctx->sb_len > CLI_TELNET_MAX_SB_LEN)
  {
    ctx->state = TELNET_STATE_NORMAL;
  }
}

/* A complete sub-negotiation (IAC SE). NAWS (RFC 1073) reports the client's window: width and
 * height, 16 bits each, most significant byte first; a width of 0 means unknown. */
static void cli_telnet_sb_end(cli_telnet_ctx_struct_t *ctx)
{
  if (ctx->sb_len >= 5U && ctx->sb_buf[0] == TELNET_OPT_NAWS)
  {
    uint16_t width = (uint16_t)(((uint16_t)ctx->sb_buf[1] << 8) | ctx->sb_buf[2]);

    if (width > 0U)
    {
      /* Passed on once the input received before it has been read (a width reply, say),
       * so the session sees both in the order the client sent them. */
      ctx->window_width = width;
      ctx->window_width_due = true;
      ctx->window_width_at = ctx->rx_len;
    }
  }
}

/* Pass a reported window width on to the session once the input received before it has
 * been read: from available(), so the last byte read has also been handled. */
static void cli_telnet_width_deliver(cli_telnet_ctx_struct_t *ctx)
{
  if (ctx->window_width_due && ctx->rx_pos >= ctx->window_width_at)
  {
    ctx->window_width_due = false;
    if (ctx->cli != NULL)
    {
      cli_set_terminal_width(ctx->cli, ctx->window_width);
    }
  }
}

/* Transport Callbacks ------------------------------------------------------------------*/

/**
 * @brief Check whether at least one decoded Telnet payload byte is ready.
 *
 * Returns 1 immediately when the internal rx buffer still has unconsumed
 * bytes.  When the buffer is empty, calls @c cli_telnet_handler() to pump
 * raw socket data through the IAC state machine.  If the handler refills the
 * buffer, returns 1; if the handler reports a disconnect or fatal socket
 * error, returns @c CLI_TELNET_ERR.
 *
 * This is the Stream-style readiness check the engine calls it first
 * before every @c cli_telnet_transport_read() to decide whether to loop.
 *
 * @param[in] raw_ctx  Telnet context pointer.
 *
 * @return 1 when at least one decoded byte is available,
 *         0 when no data is ready (nonâ€‘blocking),
 *         @c CLI_TELNET_ERR on disconnect or fatal error.
 */
static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx)
{
  cli_telnet_ctx_struct_t *ctx = (cli_telnet_ctx_struct_t *)raw_ctx;
  cli_transport_ret_t result = 0;

  if (ctx)
  {
    cli_telnet_width_deliver(ctx);
    if (ctx->rx_pos < ctx->rx_len)
    {
      result = 1;
    }
    else if (cli_telnet_handler(ctx) == CLI_OK)
    {
      cli_telnet_width_deliver(ctx); /* one at the start of the new input */
      result = (ctx->rx_pos < ctx->rx_len) ? 1 : 0;
    }
    else
    {
      result = CLI_TELNET_ERR;
    }
  }
  else
  {
    result = CLI_TELNET_ERR;
  }

  return result;
}

/**
 * @brief Read one decoded Telnet payload byte.
 *
 * Must only be called when @c cli_telnet_transport_available() has returned a
 * positive value.  Consumes one byte from the internal rx buffer and advances
 * the read cursor.  When the last byte is consumed the buffer is reset
 * (rx_pos = rx_len = 0) so the next @c available() call will refill it.
 *
 * @param[in] raw_ctx  Telnet context pointer.
 *
 * @return The next decoded user byte (0..255), or @c CLI_TELNET_ERR if the
 *         buffer is unexpectedly empty.
 */
static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx)
{
  cli_telnet_ctx_struct_t *ctx = (cli_telnet_ctx_struct_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (ctx)
  {
    if (ctx->rx_pos < ctx->rx_len)
    {
      result = (cli_transport_ret_t)ctx->rx_buf[ctx->rx_pos++];
      if (ctx->rx_pos >= ctx->rx_len)
      {
        ctx->rx_pos = 0;
        ctx->rx_len = 0;
        ctx->window_width_at = 0; /* the input before a waiting width has all been read */
      }
    }
  }

  return result;
}

/**
 * @brief Send bytes over Telnet, escaping literal @c 0xFF values.
 *
 * @param[in] raw_ctx  Telnet context pointer.
 * @param[in] buf      User payload to transmit.
 * @param[in] len      Number of bytes to transmit.
 *
 * @return Logical payload bytes sent, or @c -1 on error.
 */
static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx,
                                                      const uint8_t *buf, cli_transport_buflen_t len)
{
  cli_telnet_ctx_struct_t *ctx = (cli_telnet_ctx_struct_t *)raw_ctx;
  int fd = telnet_fd_from_ctx(ctx);
  cli_transport_ret_t result = (cli_transport_ret_t)len;
  cli_transport_buflen_t start = 0;

  if (fd < 0)
  {
    result = CLI_TELNET_ERR;
  }
  else
  {
    for (cli_transport_buflen_t i = 0; i < len && result >= 0; i++)
    {
      if (buf[i] == 0xFF)
      {
        if (i > start)
        {
          cli_transport_buflen_t span = i - start;
          if (cli_telnet_send_all(fd, buf + start, (int)span) < 0)
          {
            result = CLI_TELNET_ERR;
          }
        }
        if (result >= 0)
        {
          static const uint8_t esc[2] = {0xFF, 0xFF};
          if (cli_telnet_send_all(fd, esc, 2) < 0)
          {
            result = CLI_TELNET_ERR;
          }
        }

        start = i + 1;
      }
    }
    if (result >= 0 && start < len)
    {
      cli_transport_buflen_t tail = len - start;
      if (cli_telnet_send_all(fd, buf + start, (int)tail) < 0)
      {
        result = CLI_TELNET_ERR;
      }
    }
  }

  return result;
}

/**
 * @brief Flush callback for Telnet transport.
 *
 * @param[in] raw_ctx  Unused.
 *
 * @return Always @c 0 because @c TCP_NODELAY already minimizes buffering.
 */
static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx)
{
  (void)raw_ctx;
  return CLI_OK;
}

/*################################### END OF FILE ######################################*/