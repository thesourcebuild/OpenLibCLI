#ifndef OPENLIBCLI_PICO_CLI_TRANSPORT_TELNET_H
#define OPENLIBCLI_PICO_CLI_TRANSPORT_TELNET_H

/* The Telnet transport's connection I/O on the Pico W (lwIP raw API). The Telnet protocol
 * itself is the shared module utils/cli_telnet: negotiate, set the session and probe with
 * its functions, on the context's `telnet`. */

#include <stdbool.h>
#include <stdint.h>
#include "cli.h"
#include "utils/cli_telnet.h"
#include "lwip/tcp.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CLI_TELNET_RX_RING_SIZE
/* Received bytes not yet taken by the CLI. The receive window is reopened only as the CLI
 * takes them (tcp_recved), so the client never has more than TCP_WND bytes outstanding:
 * a ring of that size always has room, and lwIP's packet buffers are freed on arrival. */
#define CLI_TELNET_RX_RING_SIZE TCP_WND
#endif

typedef struct {
  struct tcp_pcb *client_pcb;               /* the client's connection, or NULL (lwIP lock) */
  cli_telnet_struct_t telnet;               /* the connection's Telnet protocol state */
  uint8_t rx_ring[CLI_TELNET_RX_RING_SIZE]; /* received bytes not yet decoded (lwIP lock) */
  tcpwnd_size_t rx_ring_head;               /* index of the oldest byte (lwIP lock) */
  tcpwnd_size_t rx_ring_count;              /* bytes in rx_ring (lwIP lock) */
  bool peer_closed;                         /* the client closed its side (lwIP lock) */
} cli_transport_telnet_ctx_t;

/* Take a new connection: call from the tcp_accept callback (lwIP context), so the
 * connection's callbacks are registered before lwIP can report anything for it. */
void cli_transport_telnet_attach(cli_transport_telnet_ctx_t *ctx, struct tcp_pcb *client_pcb);

/* Fill the transport vtable for the connection attached to ctx (main loop). */
void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport);

/* Close the client connection (if any) and free the input still queued. */
void cli_transport_telnet_close(cli_transport_telnet_ctx_t *ctx);

bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
