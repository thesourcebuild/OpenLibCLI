/**
 * @file wifi_prov_mgr_cli.c
 * @brief `show wifi` for OpenLibCLI (see wifi_prov_mgr_cli.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include "wifi_prov_mgr_cli.h"

/* The manager `show wifi` reports on: one per firmware, set at registration. */
static wifi_prov_mgr_t *s_mgr = NULL;

/* What to check after a failure that needs the user, or NULL. A timeout gets one too: a
 * platform that can't classify failures (the UNO R4) reports them all as timeouts. */
static const char *cli_wifi_hint(wifi_prov_mgr_reason_t reason)
{
  const char *hint = NULL;

  switch (reason)
  {
  case WIFI_PROV_MGR_REASON_AUTH_FAILED:
    hint = "check the password (a weak signal can cause this too)";
    break;
  case WIFI_PROV_MGR_REASON_AP_NOT_FOUND:
    hint = "check that the access point is on and in range";
    break;
  case WIFI_PROV_MGR_REASON_CONNECT_FAILED:
    hint = "check the password and the access point";
    break;
  case WIFI_PROV_MGR_REASON_JOIN_TIMEOUT:
    hint = "check the password, the access point and the signal";
    break;
  default:
    /* Nothing the user can check. */
    break;
  }

  return hint;
}

static int8_t cmd_show_wifi(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[])
{
  wifi_prov_mgr_status_t st;
  wifi_prov_mgr_info_t info;
  const char *hint;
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
    wifi_prov_mgr_get_status(s_mgr, &st);
    wifi_prov_mgr_get_info(s_mgr, &info);

    cli_println(cli, "State       : %s for %lu s", wifi_prov_mgr_state_name(st.state),
                (unsigned long)(st.time_in_state_ms / 1000U));
    cli_println(cli, "SSID        : %s", (st.ssid != NULL) ? st.ssid : "");
    if (info.has_ip)
    {
      cli_println(cli, "IP          : %u.%u.%u.%u", (unsigned int)info.ip[0],
                  (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3]);
    }
    else
    {
      cli_println(cli, "IP          : none");
    }
    if (info.has_rssi)
    {
      cli_println(cli, "RSSI        : %d dBm", (int)info.rssi_dbm);
    }
    if (info.has_channel)
    {
      cli_println(cli, "Channel     : %u", (unsigned int)info.channel);
    }

    if (st.has_failure)
    {
      cli_println(cli, "Last failure: %s (code %ld), %lu s ago",
                  wifi_prov_mgr_reason_name(st.last_reason), (long)st.last_raw,
                  (unsigned long)(st.failure_age_ms / 1000U));
      hint = cli_wifi_hint(st.last_reason);
      if (hint != NULL)
      {
        cli_println(cli, "Hint        : %s", hint);
      }
    }
    else
    {
      cli_println(cli, "Last failure: none");
    }

    cli_println(cli, "Joins       : %lu attempts, %lu connected, %lu failures",
                (unsigned long)st.counters.join_attempts,
                (unsigned long)st.counters.join_successes, (unsigned long)st.counters.failures);
    cli_println(cli, "Disconnects : %lu", (unsigned long)st.counters.disconnects);
    cli_println(cli, "Restarts    : %lu radio restarts", (unsigned long)st.counters.radio_restarts);
    if (st.state == WIFI_PROV_MGR_STATE_BACKOFF)
    {
      cli_println(cli, "Next retry  : in %lu.%lu s", (unsigned long)(st.next_retry_ms / 1000U),
                  (unsigned long)((st.next_retry_ms % 1000U) / 100U));
    }
    rc = CLI_OK;
  }

  return rc;
}

cli_cmd_handle_t wifi_prov_mgr_cli_register(cli_struct_t *cli, cli_cmd_handle_t parent,
                                            wifi_prov_mgr_t *mgr)
{
  s_mgr = mgr;

  return cli_register_command(cli, parent, "wifi", cmd_show_wifi, CLI_PRIV_USER, CLI_MODE_ANY,
                              "WiFi state, connection and counters");
}
