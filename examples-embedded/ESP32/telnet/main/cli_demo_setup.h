#ifndef OPENLIBCLI_ESP32_CLI_DEMO_SETUP_H
#define OPENLIBCLI_ESP32_CLI_DEMO_SETUP_H

#include <stdint.h>
#include "otelnet_socket.h"
#include "wifi_conn_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the CLI session for the accepted connection @p conn (it must outlive the session,
 * which closes it); `show wifi` reports on @p wifi. */
void cli_demo_setup(otelnet_socket_conn_t *conn, wifi_conn_mgr_t *wifi);
void cli_demo_poll(void);
void cli_demo_shutdown(void);
uint8_t cli_demo_is_running(void);

#ifdef __cplusplus
}
#endif

#endif
