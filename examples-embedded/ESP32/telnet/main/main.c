#include "soc/soc_caps.h"

#if !SOC_WIFI_SUPPORTED
#error "The Telnet demo needs a target with WiFi (e.g. ESP32, ESP32-S2/S3, ESP32-C3/C6): this target has none."
#endif

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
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
#include "wifi_conn_mgr.h"
#include "wifi_conn_mgr_esp_idf.h"
#include "cli_demo_setup.h"

#define CLI_TELNET_PORT 2323

/* The WiFi manager's task. Its stack holds the event callback's printf(); the callback logs
 * the stack's lowest free amount on the first connection and after each radio restart. */
#ifndef CLI_WIFI_TASK_STACK_BYTES
#define CLI_WIFI_TASK_STACK_BYTES 4096
#endif
#ifndef CLI_WIFI_TASK_PRIORITY
#define CLI_WIFI_TASK_PRIORITY 5
#endif

/* The WiFi connection, owned by the manager: joins, backoff, recovery and radio restarts. */
static wifi_conn_mgr_t s_wifi;

static void telnet_serve(void);
static void refuse_waiting_client(int listen_fd);

/* The manager's radio-restart count. */
static uint32_t wifi_radio_restarts(void)
{
  wifi_conn_mgr_status_t status;

  wifi_conn_mgr_get_status(&s_wifi, &status);

  return status.counters.radio_restarts;
}

/* The manager's events: the log line, and the address once connected. Runs in the manager's
 * task (inside wifi_conn_mgr_poll()): printf() only, never the CLI session, which belongs to
 * app_main's task. The task's stack high-water mark is printed after the two deepest paths
 * (a connect, a radio restart), to size CLI_WIFI_TASK_STACK_BYTES. */
static void wifi_event(void *user, const wifi_conn_mgr_event_t *event)
{
  wifi_conn_mgr_info_t info;

  (void)user;
  printf("WIFI %s", wifi_conn_mgr_event_name(event->id));
  if (event->reason != WIFI_CONN_MGR_REASON_NONE)
  {
    printf(" reason=%s", wifi_conn_mgr_reason_name(event->reason));
  }
  if (event->id == WIFI_CONN_MGR_EVENT_FAILED)
  {
    printf(" code=%ld retry_ms=%lu", (long)event->raw, (unsigned long)event->retry_ms);
  }
  printf("\r\n");

  switch (event->id)
  {
  case WIFI_CONN_MGR_EVENT_CONNECTED:
    wifi_conn_mgr_get_info(&s_wifi, &info);
    printf("\r\n\r\nTelnet server listening on %u.%u.%u.%u:%d\r\n\r\n", (unsigned int)info.ip[0],
           (unsigned int)info.ip[1], (unsigned int)info.ip[2], (unsigned int)info.ip[3],
           CLI_TELNET_PORT);
    printf("WiFi task stack: %u bytes never used\r\n",
           (unsigned int)uxTaskGetStackHighWaterMark(NULL));
    break;
  case WIFI_CONN_MGR_EVENT_RADIO_RESTARTED:
    printf("WiFi task stack: %u bytes never used\r\n",
           (unsigned int)uxTaskGetStackHighWaterMark(NULL));
    break;
  default:
    /* Logged only. */
    break;
  }
}

/* The manager's own task: sleep the time wifi_conn_mgr_poll() asks for, at least one tick
 * (pdMS_TO_TICKS() of a few ms can be 0, which would spin). */
static void wifi_task(void *arg)
{
  TickType_t ticks;

  (void)arg;
  for (;;)
  {
    ticks = pdMS_TO_TICKS(wifi_conn_mgr_poll(&s_wifi));
    vTaskDelay((ticks == 0U) ? 1U : ticks);
  }
}

void app_main(void)
{
  wifi_conn_mgr_port_t port;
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
  (void)wifi_conn_mgr_esp_idf_create_sta_netif();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  /* Right after esp_wifi_init(): the WiFi configuration (the mode included) stays in RAM.
   * It fails if the netif wasn't created. */
  if (!wifi_conn_mgr_esp_idf_port(&port))
  {
    printf("WiFi port init failed\r\n");
  }
  else if (!wifi_conn_mgr_init(&s_wifi, &port, NULL, CLI_WIFI_SSID, CLI_WIFI_PASSWORD))
  {
    printf("wifi_conn_mgr_init failed\r\n");
  }
  else
  {
    wifi_conn_mgr_set_event_cb(&s_wifi, wifi_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    /* The boot bring-up; after repeated failures the manager restarts the radio itself. */
    ESP_ERROR_CHECK(esp_wifi_start());
    printf("Connecting to %s ...\r\n", CLI_WIFI_SSID);
    wifi_conn_mgr_start(&s_wifi);
    wifi_running = (xTaskCreate(wifi_task, "wifi_conn_mgr", CLI_WIFI_TASK_STACK_BYTES, NULL,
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

/* The Telnet server, in app_main's task. The socket is bound to any address, so it is
 * opened at once and keeps working across reconnections (also with a new address). */
static void telnet_serve(void)
{
  struct sockaddr_in addr = {
      .sin_family = AF_INET,
      .sin_port = htons(CLI_TELNET_PORT),
      .sin_addr.s_addr = htonl(INADDR_ANY),
  };
  uint32_t session_restarts;
  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  bool listening = (listen_fd >= 0);

  if (listening)
  {
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    listening = (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                 listen(listen_fd, 1) == 0);
    if (!listening)
    {
      close(listen_fd);
    }
  }
  if (!listening)
  {
    printf("Telnet server could not listen on port %d\r\n", CLI_TELNET_PORT);
  }

  /* One client at a time; when its session ends (disconnect) the next client is accepted. */
  while (listening)
  {
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);

    if (client_fd < 0)
    {
      vTaskDelay(pdMS_TO_TICKS(100)); /* back off: persistent errors would spin */
    }
    else
    {
      cli_demo_setup(client_fd, &s_wifi);
      session_restarts = wifi_radio_restarts();
      while (cli_demo_is_running() != 0U)
      {
        cli_demo_poll();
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
          refuse_waiting_client(listen_fd);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
      }
    }
  }
}

/* A client that connects while a session runs is closed at once: it would otherwise wait,
 * connected but unanswered, in the listen backlog until the session ends. */
static void refuse_waiting_client(int listen_fd)
{
  fd_set readable;
  struct timeval no_wait = {0};

  FD_ZERO(&readable);
  FD_SET(listen_fd, &readable);
  if (select(listen_fd + 1, &readable, NULL, NULL, &no_wait) > 0)
  {
    int extra_fd = accept(listen_fd, NULL, NULL);
    if (extra_fd >= 0)
    {
      close(extra_fd);
      printf("Rejected second Telnet client.\r\n");
    }
  }
}
