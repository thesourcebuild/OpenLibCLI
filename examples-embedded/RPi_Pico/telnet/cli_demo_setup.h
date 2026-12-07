#ifndef OPENLIBCLI_PICO_CLI_DEMO_SETUP_H
#define OPENLIBCLI_PICO_CLI_DEMO_SETUP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include "lwip/tcp.h"
#include "wifi_conn_mgr.h"

/* Take a new connection: call from the tcp_accept callback (lwIP context). Returns false
 * while another client is being served (the caller then refuses the connection). */
bool cli_demo_accept(struct tcp_pcb *client_pcb);
/* A connection was accepted and its CLI session has not been started yet. */
bool cli_demo_client_waiting(void);
/* Start the CLI session for the accepted connection (main loop); `show wifi` reports on
 * @p wifi. */
void cli_demo_setup(wifi_conn_mgr_t *wifi);
/* Set the LED again to the state the `led` command left it in: it is on the WiFi chip,
 * which a radio restart powers off. */
void cli_demo_led_restore(void);
void cli_demo_poll(void);
void cli_demo_shutdown(void);
/* Check that the session's client still has the connection (main loop): one that has
 * dropped it answers with a reset, and the session ends on a following cli_demo_poll(). */
void cli_demo_probe(void);
uint8_t cli_demo_is_running(void);

#ifdef __cplusplus
}
#endif

#endif
