#include <string.h>
#include <stdbool.h>
#include "lwip/tcp.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "cli_transport_telnet.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

#define CLI_TELNET_OK  (0)
#define CLI_TELNET_ERR (-1)

#define TELNET_IAC  255U
#define TELNET_DONT 254U
#define TELNET_DO   253U
#define TELNET_WONT 252U
#define TELNET_WILL 251U
#define TELNET_SB   250U
#define TELNET_EL   248U /* Erase Line */
#define TELNET_EC   247U /* Erase Character */
#define TELNET_AYT  246U /* Are You There */
#define TELNET_NOP  241U /* No Operation */
#define TELNET_SE   240U

#define TELNET_OPT_ECHO     1U
#define TELNET_OPT_SGA      3U
#define TELNET_OPT_NAWS     31U
#define TELNET_OPT_LINEMODE 34U

#define TELNET_PENDING_ECHO 0x01U /* our WILL ECHO is awaiting DO / DONT */
#define TELNET_PENDING_SGA  0x02U /* our WILL SGA is awaiting DO / DONT */
#define TELNET_PENDING_NAWS 0x04U /* our DO NAWS is awaiting WILL / WONT */

#define TELNET_STATE_NORMAL 0U
#define TELNET_STATE_IAC    1U
#define TELNET_STATE_VERB   2U
#define TELNET_STATE_SB     3U
#define TELNET_STATE_SB_IAC 4U

#ifndef CLI_TELNET_MAX_SB_LEN
/* Longest sub-negotiation payload accepted; a longer block (no IAC SE from a broken client)
 * is abandoned so it cannot swallow the input that follows. */
#define CLI_TELNET_MAX_SB_LEN 64U
#endif

#ifndef CLI_TELNET_SEND_TIMEOUT_MS
/* How long output may wait for a client that does not read it (send buffer full): the
 * session then ends instead of the device waiting forever. */
#define CLI_TELNET_SEND_TIMEOUT_MS 5000U
#endif

/* Dead-client detection (TCP keepalive): a client that sends nothing for
 * CLI_TELNET_KEEPALIVE_IDLE_MS is probed; when CLI_TELNET_KEEPALIVE_COUNT probes, sent
 * CLI_TELNET_KEEPALIVE_INTERVAL_MS apart, go unanswered (powered off, out of range, its
 * WiFi dropped), lwIP drops the connection and the session ends, so the server is free for
 * the next client. A connected client answers the probes whether or not anyone types. */
#ifndef CLI_TELNET_KEEPALIVE_IDLE_MS
#define CLI_TELNET_KEEPALIVE_IDLE_MS 60000U
#endif
#ifndef CLI_TELNET_KEEPALIVE_INTERVAL_MS
#define CLI_TELNET_KEEPALIVE_INTERVAL_MS 10000U
#endif
#ifndef CLI_TELNET_KEEPALIVE_COUNT
#define CLI_TELNET_KEEPALIVE_COUNT 3U
#endif

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

static const uint8_t s_telnet_negotiation[] = {
    TELNET_IAC, TELNET_WILL, TELNET_OPT_ECHO,
    TELNET_IAC, TELNET_WILL, TELNET_OPT_SGA,
    TELNET_IAC, TELNET_DONT, TELNET_OPT_LINEMODE,
    TELNET_IAC, TELNET_DO,   TELNET_OPT_NAWS,
};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static int telnet_send_all(cli_telnet_ctx_t *ctx, const uint8_t *buf, int len);
static err_t telnet_output(cli_telnet_ctx_t *ctx);
static bool telnet_option_update(cli_telnet_ctx_t *ctx, bool *enabled, uint8_t bit, bool enable);
static void telnet_respond(cli_telnet_ctx_t *ctx, uint8_t verb, uint8_t opt);
static bool telnet_process_byte(cli_telnet_ctx_t *ctx, uint8_t byte, uint8_t *out);
static bool telnet_command(cli_telnet_ctx_t *ctx, uint8_t byte, uint8_t *out);
static void telnet_sb_byte(cli_telnet_ctx_t *ctx, uint8_t byte);
static void telnet_sb_end(cli_telnet_ctx_t *ctx);
static void telnet_width_deliver(cli_telnet_ctx_t *ctx);
static void telnet_ring_put(cli_telnet_ctx_t *ctx, const struct pbuf *p);
static u16_t telnet_ring_take(cli_telnet_ctx_t *ctx, uint8_t *dst, u16_t max);
static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx, const uint8_t *buf, cli_transport_buflen_t len);
static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx);

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb,
                         struct pbuf *p, err_t err);
static void tcp_err_cb(void *arg, err_t err);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_attach(cli_telnet_ctx_t *ctx, struct tcp_pcb *client_pcb)
{
  /* Runs in the tcp_accept callback (lwIP context, lock held). The callbacks are in place
   * before lwIP processes anything else for the connection: a reset or close right after
   * the connect is reported to this context instead of freeing a connection it still
   * refers to, and early input is queued instead of being dropped. */
  if (ctx && client_pcb) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->client_pcb = client_pcb;
    ctx->state = TELNET_STATE_NORMAL;

    tcp_arg(client_pcb, ctx);
    tcp_recv(client_pcb, tcp_recv_cb);
    tcp_err(client_pcb, tcp_err_cb);
    tcp_nagle_disable(client_pcb);

    ip_set_option(client_pcb, SOF_KEEPALIVE);
    client_pcb->keep_idle = CLI_TELNET_KEEPALIVE_IDLE_MS;
#if LWIP_TCP_KEEPALIVE
    client_pcb->keep_intvl = CLI_TELNET_KEEPALIVE_INTERVAL_MS;
    client_pcb->keep_cnt = CLI_TELNET_KEEPALIVE_COUNT;
#endif
  }
}

void cli_transport_telnet_init(cli_telnet_ctx_t *ctx, cli_transport_struct_t *transport)
{
  if (ctx && transport) {
    transport->available = cli_telnet_transport_available;
    transport->read = cli_telnet_transport_read;
    transport->write = cli_telnet_transport_write;
    transport->flush = cli_telnet_transport_flush;
    transport->ctx = ctx;
    transport->kind = CLI_TRANSPORT_TELNET;
  }
}

void cli_transport_telnet_close(cli_telnet_ctx_t *ctx)
{
  if (ctx) {
    cyw43_arch_lwip_begin();
    if (ctx->client_pcb != NULL) {
      struct tcp_pcb *pcb = ctx->client_pcb;
      /* Nothing may call back into this context once the connection is closed. */
      tcp_arg(pcb, NULL);
      tcp_recv(pcb, NULL);
      tcp_err(pcb, NULL);
      if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb); /* out of memory for the FIN: drop the connection instead */
      }
      ctx->client_pcb = NULL;
    }
    ctx->rx_ring_count = 0U;
    ctx->peer_closed = false;
    cyw43_arch_lwip_end();
  }
}

void cli_transport_telnet_negotiate(cli_telnet_ctx_t *ctx)
{
  int rc = CLI_TELNET_ERR;

  if (ctx) {
    rc = telnet_send_all(ctx, s_telnet_negotiation, (int)sizeof(s_telnet_negotiation));
    if (rc >= 0) {
      (void)telnet_output(ctx);
    }
  }

  if (rc >= 0) {
    ctx->negotiated = true;
    /* Options take effect only once the peer answers (RFC 1143); until then the requests
     * are pending. DONT LINEMODE asks for the default state and expects no answer. */
    ctx->pending = (uint8_t)(TELNET_PENDING_ECHO | TELNET_PENDING_SGA | TELNET_PENDING_NAWS);
  }
}

void cli_transport_telnet_set_session(cli_telnet_ctx_t *ctx, cli_struct_t *cli)
{
  if (ctx) {
    ctx->cli = cli;
    if (cli != NULL && ctx->window_width > 0U) {
      cli_set_terminal_width(cli, ctx->window_width);
    }
  }
}

void cli_transport_telnet_probe(cli_telnet_ctx_t *ctx)
{
  /* A client that still has the connection ignores NOP (RFC 854). One that has dropped it
   * (it reconnected after an outage) answers the segment with a reset: tcp_err_cb() then
   * clears the connection and the session ends on its next engine run. */
  static const uint8_t nop[2] = {TELNET_IAC, TELNET_NOP};

  if (ctx && telnet_send_all(ctx, nop, (int)sizeof(nop)) >= 0) {
    (void)telnet_output(ctx);
  }
}

bool cli_transport_telnet_client_connected(const cli_telnet_ctx_t *ctx)
{
  bool connected = false;

  if (ctx && ctx->client_pcb != NULL) {
    connected = true;
  }

  return connected;
}

int8_t cli_telnet_handler(cli_telnet_ctx_t *ctx)
{
  int8_t result = CLI_OK;
  u16_t raw_len = 0U;
  bool connected = false;
  bool closed = false;

  if (!ctx) {
    result = CLI_ERR;
  } else if (ctx->rx_pos < ctx->rx_len) {
    /* Decoded input is still waiting to be read. */
  } else {
    /* The receive callback runs in the background: the ring is shared under the lwIP lock.
     * Only the bytes taken reopen the receive window, so while the CLI is busy TCP holds
     * the rest back (the window closes) instead of anything being dropped. */
    cyw43_arch_lwip_begin();
    connected = (ctx->client_pcb != NULL);
    if (connected && ctx->rx_ring_count > 0U) {
      raw_len = telnet_ring_take(ctx, ctx->raw_buf, (u16_t)sizeof(ctx->raw_buf));
      tcp_recved(ctx->client_pcb, raw_len);
    }
    closed = ctx->peer_closed && ctx->rx_ring_count == 0U;
    cyw43_arch_lwip_end();

    if (!connected) {
      result = CLI_ERR; /* reset or failed (tcp_err_cb) */
    } else if (raw_len > 0U) {
      telnet_width_deliver(ctx); /* the input before it has all been handled */
      ctx->rx_len = 0;
      ctx->rx_pos = 0;
      /* rx_len counts the decoded bytes so far: a window size records where it falls. */
      for (u16_t i = 0U; i < raw_len; i++) {
        uint8_t out;
        /* One decoded byte at most per raw byte: rx_buf (as large as raw_buf) cannot fill.
         * Option replies are consumed here; everything else is the client's input. */
        if (telnet_process_byte(ctx, ctx->raw_buf[i], &out)) {
          ctx->rx_buf[ctx->rx_len++] = out;
        }
      }
    } else if (closed) {
      result = CLI_ERR; /* the client closed and everything it sent has been decoded */
    } else {
      /* Nothing received yet. */
    }
  }

  return result;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief Queue @p len bytes for sending, waiting while lwIP's send buffer is full.
 *
 * Takes the lwIP lock for each attempt and releases it while waiting: the acknowledgements
 * that free buffer space are processed in the background under that lock. A client that
 * reads nothing for @c CLI_TELNET_SEND_TIMEOUT_MS ends its session; a reset (tcp_err_cb)
 * ends the wait at once. Must not be called from an lwIP callback (it may sleep).
 *
 * @return @p len, or @c CLI_TELNET_ERR.
 */
static int telnet_send_all(cli_telnet_ctx_t *ctx, const uint8_t *buf, int len)
{
  int sent = 0;
  int result = len;
  absolute_time_t deadline = make_timeout_time_ms(CLI_TELNET_SEND_TIMEOUT_MS);

  while (sent < len && result >= 0) {
    err_t err = ERR_MEM;
    u16_t chunk = 0U;

    cyw43_arch_lwip_begin();
    if (ctx->client_pcb == NULL) {
      result = CLI_TELNET_ERR; /* reset or closed */
    } else {
      u16_t avail = tcp_sndbuf(ctx->client_pcb);
      chunk = (len - sent > (int)avail) ? avail : (u16_t)(len - sent);
      if (chunk > 0U) {
        err = tcp_write(ctx->client_pcb, buf + sent, chunk, TCP_WRITE_FLAG_COPY);
      }
      if (err != ERR_OK) {
        /* Buffer or segment queue full: push out what is queued so it can be acknowledged. */
        (void)tcp_output(ctx->client_pcb);
      }
    }
    cyw43_arch_lwip_end();

    if (result < 0) {
      /* Connection gone. */
    } else if (err == ERR_OK) {
      sent += chunk;
      deadline = make_timeout_time_ms(CLI_TELNET_SEND_TIMEOUT_MS); /* progress */
    } else if (err == ERR_MEM && !time_reached(deadline)) {
      sleep_ms(1); /* wait for the client to acknowledge (lock released) */
    } else {
      result = CLI_TELNET_ERR; /* the client stopped reading, or another error */
    }
  }

  return result;
}

/** @brief Hand queued output to lwIP for sending now. */
static err_t telnet_output(cli_telnet_ctx_t *ctx)
{
  err_t out_err = ERR_VAL;

  cyw43_arch_lwip_begin();
  if (ctx->client_pcb != NULL) {
    out_err = tcp_output(ctx->client_pcb);
  }
  cyw43_arch_lwip_end();

  return out_err;
}

/* Apply a peer's answer or request for one option we track (RFC 1143). Returns true when a
 * reply must be sent (a new request that changes the state); answers to our own pending
 * requests and redundant requests get none. */
static bool telnet_option_update(cli_telnet_ctx_t *ctx, bool *enabled, uint8_t bit, bool enable)
{
  bool reply = false;

  if ((ctx->pending & bit) != 0U) {
    /* Answer to our request: accept the peer's decision, never acknowledge it. */
    ctx->pending = (uint8_t)(ctx->pending & (uint8_t)~bit);
    *enabled = enable;
  } else if (*enabled != enable) {
    /* The peer asks for a change: agree, and confirm it. */
    *enabled = enable;
    reply = true;
  } else {
    /* Already in the requested state: no reply (prevents negotiation loops). */
  }

  return reply;
}

/* Answer an option negotiation request. ECHO and SGA (performed here) and NAWS (performed by
 * the peer) are supported and tracked; every other option stays disabled: a request to
 * enable it is refused, a request to disable it needs no reply. */
static void telnet_respond(cli_telnet_ctx_t *ctx, uint8_t verb, uint8_t opt)
{
  uint8_t response[3];
  bool send_response = false;
  bool enable = (verb == TELNET_DO || verb == TELNET_WILL);

  response[0] = TELNET_IAC;

  switch (verb) {
  case TELNET_DO:
  case TELNET_DONT:
    /* Options this end would perform. */
    if (opt == TELNET_OPT_ECHO) {
      send_response = telnet_option_update(ctx, &ctx->local_echo, TELNET_PENDING_ECHO, enable);
    } else if (opt == TELNET_OPT_SGA) {
      send_response = telnet_option_update(ctx, &ctx->local_sga, TELNET_PENDING_SGA, enable);
    } else {
      send_response = enable; /* refuse DO; DONT for a disabled option needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_WILL : TELNET_WONT;
    break;

  case TELNET_WILL:
  case TELNET_WONT:
    /* Options the peer would perform. */
    if (opt == TELNET_OPT_NAWS) {
      send_response = telnet_option_update(ctx, &ctx->remote_naws, TELNET_PENDING_NAWS, enable);
    } else {
      send_response = enable; /* refuse WILL (LINEMODE too); WONT needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_DO : TELNET_DONT;
    break;

  default:
    break;
  }

  if (send_response) {
    response[2] = opt;
    if (telnet_send_all(ctx, response, 3) >= 0) {
      (void)telnet_output(ctx);
    }
  }
}

static bool telnet_process_byte(cli_telnet_ctx_t *ctx, uint8_t byte, uint8_t *out)
{
  bool stored = false;

  switch (ctx->state) {
  case TELNET_STATE_NORMAL:
    if (byte == TELNET_IAC) {
      ctx->state = TELNET_STATE_IAC;
    } else if (byte != '\0') {
      *out = byte;
      stored = true;
    }
    break;

  case TELNET_STATE_IAC:
    stored = telnet_command(ctx, byte, out);
    break;

  case TELNET_STATE_VERB:
    telnet_respond(ctx, ctx->verb, byte);
    ctx->state = TELNET_STATE_NORMAL;
    break;

  case TELNET_STATE_SB:
    if (byte == TELNET_IAC) {
      ctx->state = TELNET_STATE_SB_IAC;
    } else {
      telnet_sb_byte(ctx, byte);
    }
    break;

  case TELNET_STATE_SB_IAC:
    if (byte == TELNET_SE) {
      telnet_sb_end(ctx);
      ctx->state = TELNET_STATE_NORMAL;
    } else if (byte == TELNET_IAC) {
      /* An escaped 0xFF is one payload byte: it counts towards the limit like any other. */
      ctx->state = TELNET_STATE_SB;
      telnet_sb_byte(ctx, 0xFFU);
    } else {
      /* IAC <command> inside SB: the block was never terminated. The command is handled as
       * after any IAC, which ends the block. */
      stored = telnet_command(ctx, byte, out);
    }
    break;

  default:
    ctx->state = TELNET_STATE_NORMAL;
    break;
  }

  return stored;
}

/* Act on the byte that follows an IAC: in the IAC state, and for an IAC <command> inside a
 * sub-negotiation that was never terminated with IAC SE. Returns true when a data byte was
 * stored in *out. */
static bool telnet_command(cli_telnet_ctx_t *ctx, uint8_t byte, uint8_t *out)
{
  bool stored = false;

  ctx->state = TELNET_STATE_NORMAL;
  if (byte == TELNET_IAC) {
    *out = 0xFF;
    stored = true;
  } else if (byte == TELNET_DO || byte == TELNET_DONT ||
             byte == TELNET_WILL || byte == TELNET_WONT) {
    ctx->verb = byte;
    ctx->state = TELNET_STATE_VERB;
  } else if (byte == TELNET_SB) {
    ctx->state = TELNET_STATE_SB;
    ctx->sb_len = 0;
  } else if (byte == TELNET_EC) {
    /* Editing commands become the line editor's keys (Backspace, Ctrl-U); "are you there"
     * is answered with a bell, which leaves the line being edited intact. Others (NOP, GA,
     * IP, AO, BRK, DM) mean nothing to a line editor. */
    *out = 0x08U;
    stored = true;
  } else if (byte == TELNET_EL) {
    *out = 0x15U;
    stored = true;
  } else if (byte == TELNET_AYT) {
    static const uint8_t bell = 0x07U;
    if (telnet_send_all(ctx, &bell, 1) >= 0) {
      (void)telnet_output(ctx);
    }
  } else {
    /* Ignored. */
  }

  return stored;
}

/* Take one payload byte of a sub-negotiation (after IAC SB); its start (option, NAWS window
 * size) is kept for telnet_sb_end(). A block longer than CLI_TELNET_MAX_SB_LEN (no IAC SE from
 * a broken client) is given up, so input is not swallowed forever: the remaining bytes are
 * treated as normal data. */
static void telnet_sb_byte(cli_telnet_ctx_t *ctx, uint8_t byte)
{
  if (ctx->sb_len < sizeof(ctx->sb_buf)) {
    ctx->sb_buf[ctx->sb_len] = byte;
  }
  ctx->sb_len++;
  if (ctx->sb_len > CLI_TELNET_MAX_SB_LEN) {
    ctx->state = TELNET_STATE_NORMAL;
  }
}

/* A complete sub-negotiation (IAC SE). NAWS (RFC 1073) reports the client's window: width and
 * height, 16 bits each, most significant byte first; a width of 0 means unknown. */
static void telnet_sb_end(cli_telnet_ctx_t *ctx)
{
  if (ctx->sb_len >= 5U && ctx->sb_buf[0] == TELNET_OPT_NAWS) {
    uint16_t width = (uint16_t)(((uint16_t)ctx->sb_buf[1] << 8) | ctx->sb_buf[2]);

    if (width > 0U) {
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
static void telnet_width_deliver(cli_telnet_ctx_t *ctx)
{
  if (ctx->window_width_due && ctx->rx_pos >= ctx->window_width_at) {
    ctx->window_width_due = false;
    if (ctx->cli != NULL) {
      cli_set_terminal_width(ctx->cli, ctx->window_width);
    }
  }
}

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb,
                         struct pbuf *p, err_t err)
{
  /* Runs in lwIP's context with its lock held. The data is copied into the ring and the
   * packet buffers are freed at once (the pool is shared with every received frame); the
   * window reopens once cli_telnet_handler() has taken the bytes. */
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)arg;
  err_t result = ERR_OK;

  (void)err;
  if (ctx == NULL) {
    /* Closed while data was in flight (callbacks are detached on close): discard it. */
    if (p != NULL) {
      tcp_recved(tpcb, p->tot_len);
      pbuf_free(p);
    }
  } else if (p == NULL) {
    /* The client closed its side: reported once the received input has been decoded; the
     * connection itself is closed by cli_transport_telnet_close(). */
    ctx->peer_closed = true;
  } else if (p->tot_len > (tcpwnd_size_t)(CLI_TELNET_RX_RING_SIZE - ctx->rx_ring_count)) {
    /* More than the window the ring was sized for (CLI_TELNET_RX_RING_SIZE set below
     * TCP_WND): refused, lwIP keeps the data and delivers it again later. */
    result = ERR_MEM;
  } else {
    telnet_ring_put(ctx, p);
    pbuf_free(p);
  }

  return result;
}

static void tcp_err_cb(void *arg, err_t err)
{
  /* The connection was reset or failed (also a client that stopped answering keepalive
   * probes) and lwIP has already freed it. */
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)arg;

  (void)err;
  if (ctx) {
    ctx->client_pcb = NULL;
    ctx->rx_ring_count = 0U;
  }
}

/** @brief Append all of @p p to the receive ring (the caller checked that it fits). */
static void telnet_ring_put(cli_telnet_ctx_t *ctx, const struct pbuf *p)
{
  tcpwnd_size_t tail = (tcpwnd_size_t)((ctx->rx_ring_head + ctx->rx_ring_count) %
                                       CLI_TELNET_RX_RING_SIZE);
  u16_t to_end = (u16_t)(CLI_TELNET_RX_RING_SIZE - tail);
  u16_t first = (p->tot_len < to_end) ? p->tot_len : to_end;

  (void)pbuf_copy_partial(p, &ctx->rx_ring[tail], first, 0U);
  if (first < p->tot_len) {
    /* The rest wraps around to the start of the ring. */
    (void)pbuf_copy_partial(p, ctx->rx_ring, (u16_t)(p->tot_len - first), first);
  }
  ctx->rx_ring_count = (tcpwnd_size_t)(ctx->rx_ring_count + p->tot_len);
}

/** @brief Move up to @p max of the oldest bytes of the receive ring to @p dst. */
static u16_t telnet_ring_take(cli_telnet_ctx_t *ctx, uint8_t *dst, u16_t max)
{
  u16_t taken = (ctx->rx_ring_count < max) ? (u16_t)ctx->rx_ring_count : max;

  for (u16_t i = 0U; i < taken; i++) {
    dst[i] = ctx->rx_ring[ctx->rx_ring_head];
    ctx->rx_ring_head = (tcpwnd_size_t)((ctx->rx_ring_head + 1U) % CLI_TELNET_RX_RING_SIZE);
  }
  ctx->rx_ring_count = (tcpwnd_size_t)(ctx->rx_ring_count - taken);

  return taken;
}

static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx)
{
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = 0;

  if (ctx) {
    telnet_width_deliver(ctx);
    if (ctx->rx_pos < ctx->rx_len) {
      result = 1;
    } else if (cli_telnet_handler(ctx) == CLI_OK) {
      telnet_width_deliver(ctx); /* one at the start of the new input */
      result = (ctx->rx_pos < ctx->rx_len) ? 1 : 0;
    } else {
      result = CLI_TELNET_ERR;
    }
  } else {
    result = CLI_TELNET_ERR;
  }

  return result;
}

static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx)
{
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (ctx) {
    if (ctx->rx_pos < ctx->rx_len) {
      result = (cli_transport_ret_t)ctx->rx_buf[ctx->rx_pos++];
      if (ctx->rx_pos >= ctx->rx_len) {
        ctx->rx_pos = 0;
        ctx->rx_len = 0;
        ctx->window_width_at = 0; /* the input before a waiting width has all been read */
      }
    }
  }

  return result;
}

static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx,
    const uint8_t *buf, cli_transport_buflen_t len)
{
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = (cli_transport_ret_t)len;
  cli_transport_buflen_t start = 0;

  if (!ctx) {
    result = CLI_TELNET_ERR;
  } else {
    /* telnet_send_all() takes the lwIP lock itself (and releases it while waiting). */
    for (cli_transport_buflen_t i = 0; i < len && result >= 0; i++) {
      if (buf[i] == 0xFF) {
        if (i > start) {
          cli_transport_buflen_t span = i - start;
          if (telnet_send_all(ctx, buf + start, (int)span) < 0) {
            result = CLI_TELNET_ERR;
          }
        }
        if (result >= 0) {
          static const uint8_t esc[2] = {0xFF, 0xFF};
          if (telnet_send_all(ctx, esc, 2) < 0) {
            result = CLI_TELNET_ERR;
          }
        }
        start = i + 1;
      }
    }
    if (result >= 0 && start < len) {
      cli_transport_buflen_t tail = len - start;
      if (telnet_send_all(ctx, buf + start, (int)tail) < 0) {
        result = CLI_TELNET_ERR;
      }
    }
  }

  return result;
}

static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx)
{
  cli_telnet_ctx_t *ctx = (cli_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (ctx && telnet_output(ctx) == ERR_OK) {
    result = CLI_OK;
  }

  return result;
}
