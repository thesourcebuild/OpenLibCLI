#ifndef OPENLIBCLI_ESP32_CLI_TRANSPORT_TELNET_H
#define OPENLIBCLI_ESP32_CLI_TRANSPORT_TELNET_H

/* The Telnet transport's socket I/O on ESP-IDF (lwIP sockets). The Telnet protocol itself is
 * the shared module utils/cli_telnet: negotiate and set the session with its functions, on
 * the context's `telnet`. */

#include <stdbool.h>
#include "cli.h"
#include "utils/cli_telnet.h"

#ifdef __cplusplus
extern "C"
{
#endif

  typedef struct
  {
    int client_fd;              /* the client's socket, or -1 */
    cli_telnet_struct_t telnet; /* the connection's Telnet protocol state */
  } cli_transport_telnet_ctx_t;

  /* Serve the client socket client_fd (its socket options are set here) as the engine's
   * transport. */
  void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx,
                                 cli_transport_struct_t *transport,
                                 int client_fd);

  bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
