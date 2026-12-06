#ifndef OPENLIBCLI_PICO_CLI_TRANSPORT_TELNET_H
#define OPENLIBCLI_PICO_CLI_TRANSPORT_TELNET_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include "cli.h"
#include "lwip/tcp.h"

#ifndef CLI_TELNET_RX_RING_SIZE
/* Received bytes not yet taken by the CLI. The receive window is reopened only as the CLI
 * takes them (tcp_recved), so the client never has more than TCP_WND bytes outstanding:
 * a ring of that size always has room, and lwIP's packet buffers are freed on arrival. */
#define CLI_TELNET_RX_RING_SIZE TCP_WND
#endif

typedef struct {
  struct tcp_pcb *client_pcb;
  uint8_t state;
  uint8_t verb;
  uint16_t sb_len; /* bytes consumed in the current sub-negotiation */
  uint8_t sb_buf[5]; /* its start: option and the NAWS window size (width, height) */
  uint16_t window_width; /* client window width (NAWS), 0 until reported */
  bool window_width_due;    /* window_width still waits for the input sent before it */
  uint16_t window_width_at; /* how much of rx_buf that input is */
  cli_struct_t *cli;     /* session told about window size changes, or NULL */
  bool negotiated;       /* the initial option requests have been sent */
  bool local_echo;       /* the peer agreed that this end echoes */
  bool local_sga;        /* the peer agreed to suppress-go-ahead here */
  bool remote_naws;      /* the peer agreed to send its window size */
  uint8_t pending;       /* our option requests still awaiting an answer (RFC 1143) */
  uint8_t rx_buf[256];   /* decoded input for the CLI engine */
  uint16_t rx_len;
  uint16_t rx_pos;
  uint8_t raw_buf[256];  /* raw bytes taken from rx_ring for decoding */
  uint8_t rx_ring[CLI_TELNET_RX_RING_SIZE]; /* received bytes not yet decoded (lwIP lock) */
  tcpwnd_size_t rx_ring_head;               /* index of the oldest byte (lwIP lock) */
  tcpwnd_size_t rx_ring_count;              /* bytes in rx_ring (lwIP lock) */
  bool peer_closed;      /* the client closed its side (lwIP lock) */
} cli_telnet_ctx_t;

/* Take a new connection: call from the tcp_accept callback (lwIP context), so the
 * connection's callbacks are registered before lwIP can report anything for it. */
void cli_transport_telnet_attach(cli_telnet_ctx_t *ctx, struct tcp_pcb *client_pcb);

/* Fill the transport vtable for the connection attached to ctx (main loop). */
void cli_transport_telnet_init(cli_telnet_ctx_t *ctx, cli_transport_struct_t *transport);

void cli_transport_telnet_negotiate(cli_telnet_ctx_t *ctx);

/* Tell a CLI session the client's window width (NAWS), now and after each resize, for the
 * line editor (cli_set_terminal_width()). Call after cli_init(); NULL stops it. */
void cli_transport_telnet_set_session(cli_telnet_ctx_t *ctx, cli_struct_t *cli);

/* Close the client connection (if any) and free the input still queued. */
void cli_transport_telnet_close(cli_telnet_ctx_t *ctx);

/* Check that the client still has the connection: sends a telnet NOP, which a live client
 * ignores and a client that has dropped the connection answers with a reset (the session
 * then ends). Main loop only, between engine runs: it is output like any other. */
void cli_transport_telnet_probe(cli_telnet_ctx_t *ctx);

bool cli_transport_telnet_client_connected(const cli_telnet_ctx_t *ctx);

int8_t cli_telnet_handler(cli_telnet_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
