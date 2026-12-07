/**
 * @file test_wifi_conn_mgr_cli.c
 * @brief Host test for `show wifi`: a wifi_conn_mgr manager on a fake port, connected, and
 *        the command typed into a real OpenLibCLI session over a loopback transport. Build:
 *        see ../README.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "cli.h"
#include "wifi_conn_mgr.h"
#include "wifi_conn_mgr_cli.h"

static int s_tests_run = 0;
static int s_tests_fail = 0;
static const char *s_cur_test = NULL;

#define ASSERT_TRUE(cond)                                                                  \
  do                                                                                       \
  {                                                                                        \
    if (!(cond))                                                                           \
    {                                                                                      \
      fprintf(stderr, "  FAIL [%s] line %d: %s\n", s_cur_test, (int)__LINE__, #cond);      \
      s_tests_fail++;                                                                      \
    }                                                                                      \
  } while (0)

#define RUN(test)                                                                          \
  do                                                                                       \
  {                                                                                        \
    int before = s_tests_fail;                                                             \
    s_cur_test = #test;                                                                    \
    s_tests_run++;                                                                         \
    test();                                                                                \
    printf("  %s: %s\n", (s_tests_fail == before) ? "PASS" : "FAIL", #test);               \
  } while (0)

/*=======================================================================================
 * Fake port: joins at once, the link up after a join, a fixed address
 *=======================================================================================*/

static uint32_t s_clock = 1000U;
static bool s_joined = false;
static wifi_conn_mgr_t s_mgr;

static bool fake_join(void *ctx, const char *ssid, const char *password)
{
  (void)ctx;
  (void)ssid;
  (void)password;
  s_joined = true;
  return true;
}

static void fake_leave(void *ctx)
{
  (void)ctx;
  s_joined = false;
}

static void fake_link_status(void *ctx, wifi_conn_mgr_link_status_t *out)
{
  (void)ctx;
  out->link = s_joined ? WIFI_CONN_MGR_LINK_UP : WIFI_CONN_MGR_LINK_DOWN;
  out->reason = WIFI_CONN_MGR_REASON_NONE;
  out->raw = 0;
}

static void fake_radio_restart(void *ctx)
{
  (void)ctx;
}

static uint32_t fake_now_ms(void *ctx)
{
  (void)ctx;
  return s_clock;
}

static uint32_t fake_rand32(void *ctx)
{
  (void)ctx;
  return 0x80000000U;
}

static void fake_info(void *ctx, wifi_conn_mgr_info_t *out)
{
  (void)ctx;
  memset(out, 0, sizeof(*out));
  out->has_ip = s_joined;
  out->ip[0] = 10U;
  out->ip[1] = 0U;
  out->ip[2] = 0U;
  out->ip[3] = 7U;
}

/* A started manager, polled until it has connected. */
static void connect_manager(void)
{
  wifi_conn_mgr_port_t port;
  int i;

  memset(&port, 0, sizeof(port));
  port.join = fake_join;
  port.leave = fake_leave;
  port.link_status = fake_link_status;
  port.radio_restart = fake_radio_restart;
  port.now_ms = fake_now_ms;
  port.rand32 = fake_rand32;
  port.info = fake_info;
  s_joined = false;
  ASSERT_TRUE(wifi_conn_mgr_init(&s_mgr, &port, NULL, "TestNet", "secret-pass"));
  wifi_conn_mgr_start(&s_mgr);
  for (i = 0; i < 10; i++)
  {
    s_clock += 100U;
    (void)wifi_conn_mgr_poll(&s_mgr);
  }
  ASSERT_TRUE(wifi_conn_mgr_is_connected(&s_mgr));
}

/*=======================================================================================
 * A CLI session over a loopback transport
 *=======================================================================================*/

#define CLI_POOL_SIZE 24

static cli_struct_t s_cli;
static cli_cmd_struct_t s_pool[CLI_POOL_SIZE];
static char s_in[256];
static size_t s_in_len;
static size_t s_in_pos;
static char s_out[4096];
static size_t s_out_len;

static cli_transport_ret_t t_available(void *ctx)
{
  (void)ctx;
  return (s_in_pos < s_in_len) ? 1 : 0;
}

static cli_transport_ret_t t_read(void *ctx)
{
  cli_transport_ret_t c = (cli_transport_ret_t)(unsigned char)s_in[s_in_pos];

  (void)ctx;
  s_in_pos++;
  return c;
}

static cli_transport_ret_t t_write(void *ctx, const uint8_t *buf, cli_transport_buflen_t len)
{
  (void)ctx;
  if ((s_out_len + (size_t)len) < sizeof(s_out))
  {
    memcpy(&s_out[s_out_len], buf, (size_t)len);
    s_out_len += (size_t)len;
    s_out[s_out_len] = '\0';
  }
  return (cli_transport_ret_t)len;
}

static uint32_t t_now_sec(void *ctx)
{
  (void)ctx;
  return s_clock / 1000U;
}

/* A session with `show` and, under it, `wifi` for @p mgr; then @p text typed into it. */
static void run_session(wifi_conn_mgr_t *mgr, const char *text)
{
  cli_transport_struct_t tp;
  cli_platform_struct_t pf;
  cli_cmd_handle_t show;
  size_t n = strlen(text);
  int i;

  memset(&tp, 0, sizeof(tp));
  memset(&pf, 0, sizeof(pf));
  tp.available = t_available;
  tp.read = t_read;
  tp.write = t_write;
  pf.now_sec = t_now_sec;
  s_in_len = 0U;
  s_in_pos = 0U;
  cli_init(&s_cli, "rtr", &tp, &pf, s_pool, CLI_POOL_SIZE);
  cli_add_builtin_cmds(&s_cli);
  show = cli_register_command(&s_cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER, CLI_MODE_ANY,
                              "Show info");
  ASSERT_TRUE(show >= 0);
  ASSERT_TRUE(wifi_conn_mgr_cli_register(&s_cli, show, mgr) >= 0);
  cli_set_idle_timeout(&s_cli, 0U);
  cli_start(&s_cli);
  for (i = 0; i < 8; i++)
  {
    (void)cli_session_engine(&s_cli);
  }
  s_out_len = 0U;
  s_out[0] = '\0';
  memcpy(s_in, text, n);
  s_in_len = n;
  for (i = 0; i < 16; i++)
  {
    (void)cli_session_engine(&s_cli);
  }
}

#define ASSERT_OUT(needle)     ASSERT_TRUE(strstr(s_out, (needle)) != NULL)
#define ASSERT_NOT_OUT(needle) ASSERT_TRUE(strstr(s_out, (needle)) == NULL)

/*=======================================================================================
 * Tests
 *=======================================================================================*/

/* `show wifi` prints the library's status lines, one per output line. */
static void test_show_wifi(void)
{
  connect_manager();
  run_session(&s_mgr, "show wifi\r");
  ASSERT_OUT("State       : CONNECTED for ");
  ASSERT_OUT("\r\nSSID        : TestNet\r\n");
  ASSERT_OUT("\r\nIP          : 10.0.0.7\r\n");
  ASSERT_OUT("\r\nLast failure: none\r\n");
  ASSERT_OUT("\r\nJoins       : 1 attempts, 1 connected, 0 failures\r\n");
  ASSERT_OUT("\r\nRestarts    : 0 radio restarts\r\n");
  ASSERT_NOT_OUT("secret-pass");
  ASSERT_NOT_OUT("No WiFi manager");
}

/* Registered without a manager: the command reports it. */
static void test_show_wifi_without_manager(void)
{
  run_session(NULL, "show wifi\r");
  ASSERT_OUT("No WiFi manager");
  ASSERT_NOT_OUT("State       :");
}

int main(void)
{
  printf("wifi_conn_mgr_cli host tests\n");
  RUN(test_show_wifi);
  RUN(test_show_wifi_without_manager);
  printf("%d tests, %d failures\n", s_tests_run, s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
