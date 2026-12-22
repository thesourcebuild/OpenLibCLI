#include "soc/soc_caps.h"

#if !SOC_WIFI_SUPPORTED
#error "The Telnet demo needs a target with WiFi (e.g. ESP32, ESP32-S2/S3, ESP32-C3/C6): this target has none."
#endif

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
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
#include "owlink_esp_idf.h"
#include "otelnet_socket.h"
#include "cli_demo_setup.h"

#define CLI_TELNET_PORT 2323

/* How long one accept waits for a client before the server loop waits again. */
#define CLI_TELNET_ACCEPT_WAIT_MS 1000U

/* The WiFi manager's task. Its stack holds the event callback's printf(); the callback logs
 * the stack's lowest free amount on the first connection and after each radio restart. */
#ifndef CLI_WIFI_TASK_STACK_BYTES
#define CLI_WIFI_TASK_STACK_BYTES 4096
#endif
#ifndef CLI_WIFI_TASK_PRIORITY
#define CLI_WIFI_TASK_PRIORITY 5
#endif

/* Set to 1 to time the session loop and owlink_poll(): a pass of CLI_LOOP_TRACE_SLOW_US or
 * more (its 10 ms wait included), or a poll that long, prints its parts at once, and every
 * CLI_LOOP_TRACE_PERIOD_MS the slowest time of each part is printed. */
#ifndef CLI_LOOP_TRACE
#define CLI_LOOP_TRACE 0
#endif
#ifndef CLI_LOOP_TRACE_SLOW_US
#define CLI_LOOP_TRACE_SLOW_US 20000U
#endif
#ifndef CLI_LOOP_TRACE_PERIOD_MS
#define CLI_LOOP_TRACE_PERIOD_MS 5000U
#endif

#if CLI_LOOP_TRACE
#include "esp_timer.h"
#endif

/* The WiFi connection, owned by the manager: joins, backoff, recovery and radio restarts. */
static owlink_t s_wifi;

#if CLI_LOOP_TRACE
/* Microseconds, the slowest this period: owlink_poll() (the manager's task; under the lock,
 * as both tasks use it), and the session loop's pass, cli_demo_poll(), checks and wait. */
static portMUX_TYPE s_trace_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_trace_wifi_max = 0U;
static uint32_t s_trace_max[4];
static uint32_t s_trace_passes = 0U;
static uint32_t s_trace_period_ms = 0U;
#endif

static void telnet_serve(void);
static void refuse_waiting_clients(otelnet_socket_conn_t *listener);

#if CLI_LOOP_TRACE
/* Microseconds since boot (wraps after about 71 minutes: compare differences). */
static uint32_t trace_us(void)
{
  return (uint32_t)esp_timer_get_time();
}

/* The manager's task: one owlink_poll(), in microseconds. */
static void trace_wifi_poll(uint32_t us)
{
  taskENTER_CRITICAL(&s_trace_lock);
  if (us > s_trace_wifi_max)
  {
    s_trace_wifi_max = us;
  }
  taskEXIT_CRITICAL(&s_trace_lock);
  if (us >= CLI_LOOP_TRACE_SLOW_US)
  {
    printf("TRACE slow owlink_poll %lu us\r\n", (unsigned long)us);
  }
}

/* app_main's task: the period's slowest times, once the period has passed. */
static void trace_report(void)
{
  uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
  uint32_t wifi_max;

  if ((uint32_t)(now_ms - s_trace_period_ms) >= CLI_LOOP_TRACE_PERIOD_MS)
  {
    taskENTER_CRITICAL(&s_trace_lock);
    wifi_max = s_trace_wifi_max;
    s_trace_wifi_max = 0U;
    taskEXIT_CRITICAL(&s_trace_lock);
    printf("TRACE %lu passes, slowest us: owlink_poll %lu, pass %lu, cli_demo_poll %lu, "
           "checks %lu, wait %lu\r\n",
           (unsigned long)s_trace_passes, (unsigned long)wifi_max,
           (unsigned long)s_trace_max[0], (unsigned long)s_trace_max[1],
           (unsigned long)s_trace_max[2], (unsigned long)s_trace_max[3]);
    (void)memset(s_trace_max, 0, sizeof(s_trace_max));
    s_trace_passes = 0U;
    s_trace_period_ms = now_ms;
  }
}

/* app_main's task: one session-loop pass's parts, in microseconds. */
static void trace_pass(uint32_t session_us, uint32_t checks_us, uint32_t wait_us)
{
  const uint32_t part[4] = {session_us + checks_us + wait_us, session_us, checks_us, wait_us};
  uint32_t i;

  if (part[0] >= CLI_LOOP_TRACE_SLOW_US)
  {
    printf("TRACE slow pass %lu us: cli_demo_poll %lu, checks %lu, wait %lu\r\n",
           (unsigned long)part[0], (unsigned long)part[1], (unsigned long)part[2],
           (unsigned long)part[3]);
  }
  for (i = 0U; i < 4U; i++)
  {
    if (part[i] > s_trace_max[i])
    {
      s_trace_max[i] = part[i];
    }
  }
  s_trace_passes++;
  trace_report();
}
#endif

/* The manager's radio-restart count. */
static uint32_t wifi_radio_restarts(void)
{
  owlink_status_t status;

  (void)owlink_get_status(&s_wifi, &status); /* zeroed on a failure */

  return status.counters.radio_restarts;
}

/* The manager's events: the log line, and the address once connected. Runs in the manager's
 * task (inside owlink_poll()): printf() only, never the CLI session, which belongs to
 * app_main's task. The task's stack high-water mark is printed after the two deepest paths
 * (a connect, a radio restart), to size CLI_WIFI_TASK_STACK_BYTES. */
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
  printf("\r\n");

  switch (event->id)
  {
  case OWLINK_EVENT_CONNECTED:
    (void)owlink_get_info(&s_wifi, &info);
    printf("\r\n\r\nTelnet server listening on %u.%u.%u.%u:%d\r\n\r\n", (unsigned int)info.ip[0],
           (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3],
           CLI_TELNET_PORT);
    printf("WiFi task stack: %u bytes never used\r\n",
           (unsigned int)uxTaskGetStackHighWaterMark(NULL));
    break;
  case OWLINK_EVENT_RADIO_RESTARTED:
    printf("WiFi task stack: %u bytes never used\r\n",
           (unsigned int)uxTaskGetStackHighWaterMark(NULL));
    break;
  default:
    /* Logged only. */
    break;
  }
}

/* The manager's own task: sleep the time owlink_poll() asks for, at least one tick
 * (pdMS_TO_TICKS() of a few ms can be 0, which would spin). */
static void wifi_task(void *arg)
{
  TickType_t ticks;

  (void)arg;
  for (;;)
  {
#if CLI_LOOP_TRACE
    uint32_t start = trace_us();
#endif
    ticks = pdMS_TO_TICKS(owlink_poll(&s_wifi));
#if CLI_LOOP_TRACE
    trace_wifi_poll(trace_us() - start);
#endif
    vTaskDelay((ticks == 0U) ? 1U : ticks);
  }
}

void app_main(void)
{
  owlink_port_t port;
  owlink_result_t result;
  bool wifi_running = false;

  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  /* The station netif, created by the port after its own event handler: the port then sees
   * a disconnect before the netif clears the address. */
  (void)owlink_esp_idf_create_sta_netif();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  /* Right after esp_wifi_init(): the WiFi configuration (the mode included) stays in RAM.
   * OWLINK_ERR_NOT_INIT if the netif wasn't created. */
  result = owlink_esp_idf_port(&port);
  if (result != OWLINK_OK)
  {
    printf("WiFi port init failed: %s\r\n", owlink_result_name(result));
  }
  else
  {
    result = owlink_init(&s_wifi, &port, NULL, CLI_WIFI_SSID, CLI_WIFI_PASSWORD);
    if (result != OWLINK_OK)
    {
      printf("owlink_init failed: %s\r\n", owlink_result_name(result));
    }
  }
  if (result == OWLINK_OK)
  {
    (void)owlink_set_event_cb(&s_wifi, wifi_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    ESP_ERROR_CHECK(esp_wifi_start());
    printf("Connecting to %s ...\r\n", CLI_WIFI_SSID);
    (void)owlink_start(&s_wifi);
    wifi_running = (xTaskCreate(wifi_task, "owlink", CLI_WIFI_TASK_STACK_BYTES, NULL,
                                CLI_WIFI_TASK_PRIORITY, NULL) == pdPASS);
    if (!wifi_running)
    {
      printf("WiFi task could not start\r\n");
    }
  }

  if (wifi_running)
  {
    telnet_serve();
  }
}

/* The Telnet server, in app_main's task, on OpenTelnet's socket port. The socket is bound to
 * any address, so it is opened at once and keeps working across reconnections (also with a
 * new address). */
static void telnet_serve(void)
{
  static otelnet_socket_conn_t listener;
  static otelnet_socket_conn_t conn; /* the session's connection: it outlives the session */
  uint32_t session_restarts;
  /* Backlog 1: a client that comes while a session runs is turned away (below). */
  bool listening = (otelnet_socket_listen(&listener, CLI_TELNET_PORT, 1) == OTELNET_OK);

  if (!listening)
  {
    printf("Telnet server could not listen on port %d\r\n", CLI_TELNET_PORT);
  }

  /* One client at a time; when its session ends (disconnect) the next client is accepted. A
   * failed accept has already backed off in the port (persistent errors would spin). */
  while (listening)
  {
    if (otelnet_socket_accept(&listener, CLI_TELNET_ACCEPT_WAIT_MS, &conn) == 1)
    {
      cli_demo_setup(&conn, &s_wifi);
      session_restarts = wifi_radio_restarts();
      while (cli_demo_is_running() != 0U)
      {
#if CLI_LOOP_TRACE
        uint32_t t0 = trace_us();
        uint32_t t1;
        uint32_t t2;
#endif
        cli_demo_poll();
#if CLI_LOOP_TRACE
        t1 = trace_us();
#endif
        if ((cli_demo_is_running() != 0U) && (wifi_radio_restarts() != session_restarts))
        {
          /* A radio restart since the session began: its connection is gone (a disconnect
           * clears the netif's address, which aborts the connections bound to it), so the
           * session ends as for a client that disconnects. Here, in the session's own task. */
          printf("WiFi radio restarted: ending the session\r\n");
          cli_demo_shutdown();
        }
        /* A session that has just ended frees the server: the waiting client is accepted next. */
        if (cli_demo_is_running() != 0U)
        {
          refuse_waiting_clients(&listener);
        }
#if CLI_LOOP_TRACE
        t2 = trace_us();
#endif
        vTaskDelay(pdMS_TO_TICKS(10));
#if CLI_LOOP_TRACE
        trace_pass(t1 - t0, t2 - t1, trace_us() - t2);
#endif
      }
    }
#if CLI_LOOP_TRACE
    trace_report(); /* also between sessions: an accept waits at most 1 s */
#endif
  }
}

/* A client that connects while a session runs is closed at once: it would otherwise wait,
 * connected but unanswered, in the listen backlog until the session ends. */
static void refuse_waiting_clients(otelnet_socket_conn_t *listener)
{
  int32_t refused = otelnet_socket_refuse_waiting(listener);

  for (int32_t i = 0; i < refused; i++)
  {
    printf("Rejected second Telnet client.\r\n");
  }
}
