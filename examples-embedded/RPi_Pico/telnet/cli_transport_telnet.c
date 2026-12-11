#include <string.h>
#include <stdbool.h>
#include "lwip/tcp.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "cli_transport_telnet.h"

/* The connection's I/O for the shared Telnet protocol module (utils/cli_telnet): received
 * bytes are queued by lwIP's callback and taken by the module; output is queued with
 * tcp_write and pushed out with tcp_output. */

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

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
 * Private Function Prototypes
 *=======================================================================================*/

static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max);
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len);
static cli_transport_ret_t telnet_flush(void *raw_ctx);
static void telnet_ring_put(cli_transport_telnet_ctx_t *ctx, const struct pbuf *p);
static u16_t telnet_ring_take(cli_transport_telnet_ctx_t *ctx, uint8_t *dst, u16_t max);

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb,
                         struct pbuf *p, err_t err);
static void tcp_err_cb(void *arg, err_t err);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_transport_telnet_attach(cli_transport_telnet_ctx_t *ctx, struct tcp_pcb *client_pcb)
{
  /* Runs in the tcp_accept callback (lwIP context, lock held). The callbacks are in place
   * before lwIP processes anything else for the connection: a reset or close right after
   * the connect is reported to this context instead of freeing a connection it still
   * refers to, and early input is queued instead of being dropped. */
  if (ctx && client_pcb) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->client_pcb = client_pcb;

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

void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport)
{
  if (ctx && transport) {
    cli_telnet_io_t io;

    /* Only the protocol state is reset: input queued since the accept stays. */
    io.ctx = ctx;
    io.recv = telnet_recv;
    io.send = telnet_send;
    io.flush = telnet_flush;
    cli_telnet_init(&ctx->telnet, transport, &io);
  }
}

void cli_transport_telnet_close(cli_transport_telnet_ctx_t *ctx)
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

bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx)
{
  bool connected = false;

  if (ctx && ctx->client_pcb != NULL) {
    connected = true;
  }

  return connected;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief Take the received bytes queued so far (the module's @c recv).
 *
 * The receive callback runs in the background: the ring is shared under the lwIP lock.
 * Only the bytes taken reopen the receive window, so while the CLI is busy TCP holds the
 * rest back (the window closes) instead of anything being dropped.
 *
 * @return Bytes taken, 0 when none are queued, or @c CLI_TELNET_ERR when the connection
 *         was reset, or the client closed it and everything it sent has been taken.
 */
static cli_transport_ret_t telnet_recv(void *raw_ctx, uint8_t *buf, cli_transport_buflen_t max)
{
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_ret_t result = 0;

  cyw43_arch_lwip_begin();
  if (ctx->client_pcb == NULL) {
    result = CLI_TELNET_ERR; /* reset or failed (tcp_err_cb) */
  } else if (ctx->rx_ring_count > 0U) {
    /* The module asks for at most CLI_TELNET_RX_SIZE bytes, which cli_telnet.h keeps
     * within 16 bits. */
    u16_t taken = telnet_ring_take(ctx, buf, (u16_t)max);
    tcp_recved(ctx->client_pcb, taken);
    result = (cli_transport_ret_t)taken;
  } else if (ctx->peer_closed) {
    result = CLI_TELNET_ERR; /* the client closed and everything it sent has been taken */
  } else {
    /* Nothing received yet. */
  }
  cyw43_arch_lwip_end();

  return result;
}

/**
 * @brief Queue @p len bytes for sending, waiting while lwIP's send buffer is full (the
 *        module's @c send).
 *
 * Takes the lwIP lock for each attempt and releases it while waiting: the acknowledgements
 * that free buffer space are processed in the background under that lock. A client that
 * reads nothing for @c CLI_TELNET_SEND_TIMEOUT_MS ends its session; a reset (tcp_err_cb)
 * ends the wait at once. Must not be called from an lwIP callback (it may sleep).
 *
 * @return @p len, or @c CLI_TELNET_ERR.
 */
static cli_transport_ret_t telnet_send(void *raw_ctx, const uint8_t *buf,
                                       cli_transport_buflen_t len)
{
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  cli_transport_buflen_t sent = 0;
  cli_transport_ret_t result = (cli_transport_ret_t)len;
  absolute_time_t deadline = make_timeout_time_ms(CLI_TELNET_SEND_TIMEOUT_MS);

  while (sent < len && result >= 0) {
    err_t err = ERR_MEM;
    u16_t chunk = 0U;

    cyw43_arch_lwip_begin();
    if (ctx->client_pcb == NULL) {
      result = CLI_TELNET_ERR; /* reset or closed */
    } else {
      u16_t avail = tcp_sndbuf(ctx->client_pcb);
      cli_transport_buflen_t remaining = len - sent;
      chunk = (remaining > (cli_transport_buflen_t)avail) ? avail : (u16_t)remaining;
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

/** @brief Hand queued output to lwIP for sending now (the module's @c flush). */
static cli_transport_ret_t telnet_flush(void *raw_ctx)
{
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)raw_ctx;
  err_t out_err = ERR_VAL;

  cyw43_arch_lwip_begin();
  if (ctx->client_pcb != NULL) {
    out_err = tcp_output(ctx->client_pcb);
  }
  cyw43_arch_lwip_end();

  return (out_err == ERR_OK) ? CLI_TELNET_OK : CLI_TELNET_ERR;
}

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb,
                         struct pbuf *p, err_t err)
{
  /* Runs in lwIP's context with its lock held. The data is copied into the ring and the
   * packet buffers are freed at once (the pool is shared with every received frame); the
   * window reopens once telnet_recv() has taken the bytes. */
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)arg;
  err_t result = ERR_OK;

  (void)err;
  if (ctx == NULL) {
    /* Closed while data was in flight (callbacks are detached on close): discard it. */
    if (p != NULL) {
      tcp_recved(tpcb, p->tot_len);
      pbuf_free(p);
    }
  } else if (p == NULL) {
    /* The client closed its side: reported once the received input has been taken; the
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
  cli_transport_telnet_ctx_t *ctx = (cli_transport_telnet_ctx_t *)arg;

  (void)err;
  if (ctx) {
    ctx->client_pcb = NULL;
    ctx->rx_ring_count = 0U;
  }
}

/** @brief Append all of @p p to the receive ring (the caller checked that it fits). */
static void telnet_ring_put(cli_transport_telnet_ctx_t *ctx, const struct pbuf *p)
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
static u16_t telnet_ring_take(cli_transport_telnet_ctx_t *ctx, uint8_t *dst, u16_t max)
{
  u16_t taken = (ctx->rx_ring_count < max) ? (u16_t)ctx->rx_ring_count : max;

  for (u16_t i = 0U; i < taken; i++) {
    dst[i] = ctx->rx_ring[ctx->rx_ring_head];
    ctx->rx_ring_head = (tcpwnd_size_t)((ctx->rx_ring_head + 1U) % CLI_TELNET_RX_RING_SIZE);
  }
  ctx->rx_ring_count = (tcpwnd_size_t)(ctx->rx_ring_count - taken);

  return taken;
}
