/**
 * @file wifi_conn_mgr_cli.h
 * @brief `show wifi` for OpenLibCLI: the status lines of the wifi_conn_mgr library
 *        (libs/wifi_conn_mgr, wifi_conn_mgr_status_lines()) as a command: the manager's
 *        state, the connection, the last failure with a hint, and the counters. The
 *        password is never printed.
 *
 * The handler reaches the manager through one static pointer set at registration: one
 * manager per firmware (a firmware has one Wi-Fi station). Command contexts aren't used
 * because the Arduino library's embedded configuration builds without them
 * (CLI_ENABLE_COMMAND_CONTEXT 0).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_CONN_MGR_CLI_H
#define WIFI_CONN_MGR_CLI_H

#include "cli.h"
#include "wifi_conn_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Add `wifi` under @p parent (the demo's `show`) for @p mgr. Returns the command's
 *  handle, or CLI_CMD_INVALID when it couldn't be added (a full command pool). */
cli_cmd_handle_t wifi_conn_mgr_cli_register(cli_struct_t *cli, cli_cmd_handle_t parent,
                                            wifi_conn_mgr_t *mgr);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_CONN_MGR_CLI_H */
