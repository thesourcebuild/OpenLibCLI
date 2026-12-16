/**
 * @file owlink_cli.c
 * @brief `show wifi` for OpenLibCLI (see owlink_cli.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include "owlink_cli.h"
#include "owlink_status.h"

/* The manager `show wifi` reports on: one per firmware, set at registration. */
static owlink_t *s_mgr = NULL;

/* One status line, printed on the session that runs the command. */
static void cli_wifi_line(void *ctx, const char *line)
{
  cli_println((cli_struct_t *)ctx, "%s", line);
}

static int8_t cmd_show_wifi(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[])
{
  int8_t rc = CLI_ERR;

  (void)cmd;
  (void)argc;
  (void)argv;

  if (s_mgr == NULL)
  {
    cli_error(cli, "No WiFi manager");
  }
  else
  {
    owlink_status_lines(s_mgr, cli_wifi_line, cli);
    rc = CLI_OK;
  }

  return rc;
}

cli_cmd_handle_t owlink_cli_register(cli_struct_t *cli, cli_cmd_handle_t parent,
                                            owlink_t *mgr)
{
  s_mgr = mgr;

  return cli_register_command(cli, parent, "wifi", cmd_show_wifi, CLI_PRIV_USER, CLI_MODE_ANY,
                              "WiFi state, connection and counters");
}
