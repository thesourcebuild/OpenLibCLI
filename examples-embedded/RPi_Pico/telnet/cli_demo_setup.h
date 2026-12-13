#ifndef OPENLIBCLI_PICO_CLI_DEMO_SETUP_H
#define OPENLIBCLI_PICO_CLI_DEMO_SETUP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include "otelnet_pico_w.h"
#include "wifi_conn_mgr.h"

/* Start the CLI session on the connection a client has just taken (main loop): @p conn, the
 * server's, which the session closes when it ends; `show wifi` reports on @p wifi. */
void cli_demo_setup(otelnet_pico_conn_t *conn, wifi_conn_mgr_t *wifi);
/* Set the LED again to the state the `led` command left it in: it is on the WiFi chip,
 * which a radio restart powers off. */
void cli_demo_led_restore(void);
void cli_demo_poll(void);
void cli_demo_shutdown(void);
uint8_t cli_demo_is_running(void);

#ifdef __cplusplus
}
#endif

#endif
