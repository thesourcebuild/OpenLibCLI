#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "pico/stdio_usb.h"
#include "otelnet_pico_w.h"
#include "cli_demo_setup.h"
/* Your network, in a file git ignores: copy wifi_credentials.example.h to wifi_credentials.h. */
#if defined(__has_include)
#if !__has_include("wifi_credentials.h")
#error "Copy wifi_credentials.example.h to wifi_credentials.h and set your network"
#endif
#endif
#include "wifi_credentials.h"
#if !defined(CLI_WIFI_SSID) || !defined(CLI_WIFI_PASSWORD)
#error "wifi_credentials.h must define CLI_WIFI_SSID and CLI_WIFI_PASSWORD, as wifi_credentials.example.h does"
#endif
#include "owlink.h"
#include "owlink_pico_w.h"

#define CLI_TELNET_PORT 2323

/* Pause before retrying when the telnet listen PCB could not be created. */
#ifndef CLI_SERVER_RETRY_DELAY_MS
#define CLI_SERVER_RETRY_DELAY_MS 1000U
#endif

/* One session at a time, OpenTelnet's Pico W server (libs/opentelnet): a client that connects
 * while a session runs waits up to OTELNET_PICO_TAKEOVER_MS (2 s) for the session. Meanwhile
 * the session's client is probed: one that has dropped the connection (typically the same
 * user reconnecting after an outage) answers with a reset, the session ends and the waiting
 * client takes over. A session whose client is still there keeps it. */

/* Received bytes not yet taken by the CLI. The receive window is reopened only as the CLI
 * takes them, so the client never has more than TCP_WND bytes outstanding: a ring of that
 * size always has room, and lwIP's packet buffers are freed on arrival. */
#ifndef CLI_TELNET_RX_RING_SIZE
#define CLI_TELNET_RX_RING_SIZE TCP_WND
#endif

/* At boot, wait this long for a USB serial monitor so the first prints are visible. */
#ifndef CLI_USB_WAIT_MS
#define CLI_USB_WAIT_MS 3000U
#endif

/* Set to 1 to log why WiFi join attempts fail: every WiFi event received while not joined,
 * as [ms] ASYNC(flags,EVENT,status,reason,itf), and once joined the access point's channel,
 * signal strength and security. Can also be set from CMake:
 *   target_compile_definitions(openlibcli_telnet PRIVATE CLI_WIFI_DIAG=1) */
#ifndef CLI_WIFI_DIAG
#define CLI_WIFI_DIAG 0
#endif

/* Set to 1 to time the main loop: a pass of CLI_LOOP_TRACE_SLOW_US or more prints its parts,
 * and every CLI_LOOP_TRACE_PERIOD_MS the slowest time of each part is printed. */
#ifndef CLI_LOOP_TRACE
#define CLI_LOOP_TRACE 0
#endif
#ifndef CLI_LOOP_TRACE_SLOW_US
#define CLI_LOOP_TRACE_SLOW_US 20000U
#endif
#ifndef CLI_LOOP_TRACE_PERIOD_MS
#define CLI_LOOP_TRACE_PERIOD_MS 5000U
#endif

/* Telnet server / CLI session states, advanced by cli_task() without ever blocking. */
typedef enum
{
  CLI_TASK_SERVER_START, /* start listening */
  CLI_TASK_SERVER_RETRY, /* listening could not start: wait, then try again */
  CLI_TASK_LISTENING,    /* waiting for a client (accepted in the background) */
  CLI_TASK_SESSION       /* CLI session running */
} cli_task_state_t;

/* The server, and the session's connection with its receive ring. */
static uint8_t s_ring[CLI_TELNET_RX_RING_SIZE];
static otelnet_pico_conn_t s_conn;
static otelnet_pico_server_t s_server;
static bool s_server_started = false;

/* The WiFi connection, owned by the manager: joins, backoff, recovery and radio restarts. */
static owlink_t s_wifi;

/* The manager's radio-restart count when the current session began: a restart since then
 * ends the session (cli_task()). */
static uint32_t s_session_restarts = 0U;

static cli_task_state_t s_cli_state = CLI_TASK_SERVER_START;
static uint32_t s_cli_state_ms = 0U; /* when the current state was entered */

#if CLI_WIFI_DIAG
static bool s_diag_scanning = false;
#endif

#if CLI_LOOP_TRACE
/* Microseconds: cli_demo_poll() in this pass, and the slowest of each part this period
 * (pass, owlink_poll, cli_task, cli_demo_poll, cyw43_arch_poll). */
static uint32_t s_trace_session_us = 0U;
static uint32_t s_trace_max[5];
static uint32_t s_trace_passes = 0U;
static uint32_t s_trace_period_ms = 0U;
#endif

/* Milliseconds since boot. Wraps after ~49 days: compare as (uint32_t)(now - previous). */
static inline uint32_t millis(void)
{
  return to_ms_since_boot(get_absolute_time());
}

#if CLI_LOOP_TRACE
/* One pass's parts, in microseconds: a slow pass is printed at once, the period's slowest at
 * its end. */
static void loop_trace(uint32_t wifi_us, uint32_t task_us, uint32_t arch_us)
{
  const uint32_t part[5] = {wifi_us + task_us + arch_us, wifi_us, task_us, s_trace_session_us,
                            arch_us};
  uint32_t i;

  if (part[0] >= CLI_LOOP_TRACE_SLOW_US)
  {
    printf("TRACE slow pass %lu us: owlink_poll %lu, cli_task %lu (cli_demo_poll %lu), "
           "cyw43_arch_poll %lu\n",
           (unsigned long)part[0], (unsigned long)part[1], (unsigned long)part[2],
           (unsigned long)part[3], (unsigned long)part[4]);
  }
  for (i = 0U; i < 5U; i++)
  {
    if (part[i] > s_trace_max[i])
    {
      s_trace_max[i] = part[i];
    }
  }
  s_trace_passes++;
  s_trace_session_us = 0U;
  if ((uint32_t)(millis() - s_trace_period_ms) >= CLI_LOOP_TRACE_PERIOD_MS)
  {
    printf("TRACE %lu passes, slowest us: pass %lu, owlink_poll %lu, cli_task %lu, "
           "cli_demo_poll %lu, cyw43_arch_poll %lu\n",
           (unsigned long)s_trace_passes, (unsigned long)s_trace_max[0],
           (unsigned long)s_trace_max[1], (unsigned long)s_trace_max[2],
           (unsigned long)s_trace_max[3], (unsigned long)s_trace_max[4]);
    (void)memset(s_trace_max, 0, sizeof(s_trace_max));
    s_trace_passes = 0U;
    s_trace_period_ms = millis();
  }
}
#endif

/*---------------------------------------------------------------------------------------
 * WiFi
 *-------------------------------------------------------------------------------------*/

#if CLI_WIFI_DIAG
/* Print the configured access point as the scan reports it.
 * sec bits: 4 = WPA2 (RSN), 2 = WPA, 1 = privacy. */
static int wifi_diag_scan_cb(void *env, const cyw43_ev_scan_result_t *result)
{
  (void)env;
  if (result != NULL && result->ssid_len == strlen(CLI_WIFI_SSID) &&
      memcmp(result->ssid, CLI_WIFI_SSID, result->ssid_len) == 0)
  {
    printf("DIAG AP %02x:%02x:%02x:%02x:%02x:%02x chan %u rssi %d sec 0x%x\n",
           result->bssid[0], result->bssid[1], result->bssid[2],
           result->bssid[3], result->bssid[4], result->bssid[5],
           result->channel, result->rssi, result->auth_mode);
  }
  return 0;
}

/* Start a scan once joined, so the scan cannot change how the join itself behaves. The scan
 * runs in the background; results arrive through wifi_diag_scan_cb(). */
static void wifi_diag_scan_start(void)
{
  cyw43_wifi_scan_options_t opts = {0};

  printf("DIAG scanning for %s ...\n", CLI_WIFI_SSID);
  s_diag_scanning = (cyw43_wifi_scan(&cyw43_state, &opts, NULL, wifi_diag_scan_cb) == 0);
  if (!s_diag_scanning)
  {
    printf("DIAG scan could not start\n");
  }
}

/* Report the end of the scan started by wifi_diag_scan_start(). */
static void wifi_diag_scan_poll(void)
{
  if (s_diag_scanning && !cyw43_wifi_scan_active(&cyw43_state))
  {
    s_diag_scanning = false;
    printf("DIAG scan done\n");
  }
}
#endif

/* The manager's radio-restart count. */
static uint32_t wifi_radio_restarts(void)
{
  owlink_status_t status;

  (void)owlink_get_status(&s_wifi, &status); /* zeroed on a failure */

  return status.counters.radio_restarts;
}

/* The manager's events: the log line, and what the demo does on them. Runs inside
 * owlink_poll(), in the superloop.
 *
 * Sessions across an interruption: the address is kept while the link is down, so a session
 * survives a short interruption (the chip's own rejoin is LINK_INTERRUPTED). If the address
 * changes, lwIP aborts the connections bound to the old one, and those sessions end. A
 * client that is unreachable is dropped through keepalive. */
static void wifi_event(void *user, const owlink_event_t *event)
{
  owlink_info_t info;

  (void)user;
  printf("WIFI %s", owlink_event_name(event->id));
  if (event->reason != OWLINK_REASON_NONE)
  {
    printf(" reason=%s", owlink_reason_name(event->reason));
  }
  if (event->id == OWLINK_EVENT_FAILED)
  {
    printf(" code=%ld retry_ms=%lu", (long)event->raw, (unsigned long)event->retry_ms);
  }
  printf("\n");

  switch (event->id)
  {
  case OWLINK_EVENT_CONNECTED:
    (void)owlink_get_info(&s_wifi, &info);
    printf("\nWiFi connected: %u.%u.%u.%u (telnet port %u)\n", (unsigned int)info.ip[0],
           (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3],
           CLI_TELNET_PORT);
    break;
  case OWLINK_EVENT_RADIO_RESTARTED:
    /* The LED is on the WiFi chip, which the restart powered off. */
    cli_demo_led_restore();
    break;
  default:
    /* Logged only. */
    break;
  }

#if CLI_WIFI_DIAG
  if (event->id == OWLINK_EVENT_CONNECTED)
  {
    cyw43_state.trace_flags &= ~CYW43_TRACE_ASYNC_EV;
    wifi_diag_scan_start();
  }
  else
  {
    cyw43_state.trace_flags |= CYW43_TRACE_ASYNC_EV; /* log every WiFi event until joined */
  }
#endif
}

/*---------------------------------------------------------------------------------------
 * Telnet server and CLI sessions
 *-------------------------------------------------------------------------------------*/

/* Start listening (OpenTelnet's Pico W server). The listener is bound to any address, so it
 * can start before WiFi is up and keeps working across a rejoin (also with a new IP). A
 * failed start leaves nothing behind, so it can simply be retried. */
static bool telnet_server_start(void)
{
  bool listening = (otelnet_pico_server_start(&s_server, CLI_TELNET_PORT, &s_conn) == OTELNET_OK);

  if (listening)
  {
    s_server_started = true;
    printf("Telnet server listening on port %u\n", CLI_TELNET_PORT);
  }

  return listening;
}

static void cli_set_state(cli_task_state_t state)
{
  s_cli_state = state;
  s_cli_state_ms = millis();
}

/* Run the telnet server and its CLI sessions, without blocking: one session at a time; when
 * it ends the next client is accepted. Runs on every pass of the main loop, for the lowest
 * keystroke latency. */
static void cli_task(void)
{
  switch (s_cli_state)
  {
  case CLI_TASK_SERVER_START:
    if (telnet_server_start())
    {
      cli_set_state(CLI_TASK_LISTENING);
    }
    else
    {
      printf("Telnet server start failed, retrying\n");
      cli_set_state(CLI_TASK_SERVER_RETRY);
    }
    break;

  case CLI_TASK_SERVER_RETRY:
    if ((uint32_t)(millis() - s_cli_state_ms) >= CLI_SERVER_RETRY_DELAY_MS)
    {
      cli_set_state(CLI_TASK_SERVER_START);
    }
    break;

  case CLI_TASK_LISTENING:
    if (otelnet_pico_server_poll(&s_server) == OTELNET_PICO_CONNECTED)
    {
      /* A client has the session (it came, or it waited for the one before): start it. */
      printf("Client connected\n");
      cli_demo_setup(&s_conn, &s_wifi);
      s_session_restarts = wifi_radio_restarts();
      cli_set_state(CLI_TASK_SESSION);
    }
    break;

  case CLI_TASK_SESSION:
#if CLI_LOOP_TRACE
    s_trace_session_us = time_us_32(); /* the start, then the duration */
#endif
    cli_demo_poll();
#if CLI_LOOP_TRACE
    s_trace_session_us = time_us_32() - s_trace_session_us;
#endif
    if ((cli_demo_is_running() != 0U) && (wifi_radio_restarts() != s_session_restarts))
    {
      /* A radio restart since the session began: its connection is gone (the restart
       * removes the netif), so the session ends as for a client that disconnects. */
      printf("WiFi radio restarted: ending the session\n");
      cli_demo_shutdown();
    }
    if (cli_demo_is_running() == 0U)
    {
      /* Closed by cli_demo_shutdown(), which also frees the session for the next client. */
      printf("Client disconnected\n");
      cli_set_state(CLI_TASK_LISTENING);
    }
    else if (otelnet_pico_server_poll(&s_server) == OTELNET_PICO_REFUSED)
    {
      /* A client came, and the session's client answered the probe: it keeps the session. */
      printf("Waiting client refused: the current session is still active\n");
    }
    else
    {
      /* Session running; a client that came meanwhile is handled by the server. */
    }
    break;

  default:
    /* Unreachable: resume from what actually exists, so the server is never started twice. */
    if (!s_server_started)
    {
      cli_set_state(CLI_TASK_SERVER_START);
    }
    else if (cli_demo_is_running() != 0U)
    {
      cli_set_state(CLI_TASK_SESSION);
    }
    else
    {
      cli_set_state(CLI_TASK_LISTENING);
    }
    break;
  }
}

int main(void)
{
  int result = -1; /* main() only returns when WiFi could not be initialised */
  uint32_t start;
  owlink_port_t port;
  owlink_result_t wifi_result;

  stdio_init_all();

  start = millis();
  while (!stdio_usb_connected() && (uint32_t)(millis() - start) < CLI_USB_WAIT_MS)
  {
    /* waiting for USB CDC enumeration */
  }

  if (cyw43_arch_init())
  {
    printf("cyw43_arch_init failed\n");
  }
  else
  {
    otelnet_pico_init(&s_conn, s_ring, sizeof(s_ring));
    wifi_result = owlink_pico_w_port(&port);
    if (wifi_result != OWLINK_OK)
    {
      printf("owlink_pico_w_port failed: %s\n", owlink_result_name(wifi_result));
    }
    else
    {
      wifi_result = owlink_init(&s_wifi, &port, NULL, CLI_WIFI_SSID, CLI_WIFI_PASSWORD);
      if (wifi_result != OWLINK_OK)
      {
        printf("owlink_init failed: %s\n", owlink_result_name(wifi_result));
      }
    }
    if (wifi_result == OWLINK_OK)
    {
      (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
      /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
      cyw43_arch_enable_sta_mode();
#if CLI_WIFI_DIAG
      cyw43_state.trace_flags |= CYW43_TRACE_ASYNC_EV; /* log every WiFi event until joined */
#endif
      printf("Connecting to %s ...\n", CLI_WIFI_SSID);
      (void)owlink_start(&s_wifi);

      /* Superloop: no task blocks or sleeps (owlink_poll() limits its own rate). */
      while (1)
      {
#if CLI_LOOP_TRACE
        uint32_t t0 = time_us_32();
        uint32_t t1;
        uint32_t t2;
#endif
        (void)owlink_poll(&s_wifi);
#if CLI_WIFI_DIAG
        wifi_diag_scan_poll();
#endif
#if CLI_LOOP_TRACE
        t1 = time_us_32();
#endif
        cli_task();
#if CLI_LOOP_TRACE
        t2 = time_us_32();
#endif
        cyw43_arch_poll(); /* no-op with threadsafe_background; required with the poll arch */
#if CLI_LOOP_TRACE
        loop_trace(t1 - t0, t2 - t1, time_us_32() - t2);
#endif
      }
    }
  }

  return result;
}
