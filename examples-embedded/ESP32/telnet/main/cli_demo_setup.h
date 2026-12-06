#ifndef OPENLIBCLI_ESP32_CLI_DEMO_SETUP_H
#define OPENLIBCLI_ESP32_CLI_DEMO_SETUP_H

#include <stdint.h>
#include "wifi_prov_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the CLI session for the accepted connection; `show wifi` reports on @p wifi. */
void cli_demo_setup(int client_fd, wifi_prov_mgr_t *wifi);
void cli_demo_poll(void);
void cli_demo_shutdown(void);
uint8_t cli_demo_is_running(void);

#ifdef __cplusplus
}
#endif

#endif
