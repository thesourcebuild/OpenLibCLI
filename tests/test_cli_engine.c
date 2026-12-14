/**
 * @file test_cli_engine.c
 * @brief Behavioural tests for the OpenLibCLI engine (cli/cli.c).
 *
 * Self-contained test harness — no external framework required.
 *
 * Each test drives a real session through a loopback transport: bytes are
 * queued as if typed by a user, @c cli_session_engine() is ticked, and the
 * bytes written back are inspected. A controllable clock replaces the host
 * time source so idle-timeout and lockout behaviour are deterministic.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

#include "cli.h"

/*=======================================================================================
 * Test Harness Macros
 *=======================================================================================*/

static int s_tests_run = 0;
static int s_tests_fail = 0;
static int s_asserts = 0;
static const char *s_cur_test = NULL;

#define TEST_START(name)                                                                           \
  do {                                                                                             \
    s_cur_test = name;                                                                             \
    s_tests_run++;                                                                                 \
  } while (0)
#define TEST_END()                                                                                 \
  do {                                                                                             \
    s_cur_test = NULL;                                                                             \
  } while (0)

#define ASSERT(cond)                                                                               \
  do {                                                                                             \
    s_asserts++;                                                                                   \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "  FAIL [%s] line %d: %s\n", s_cur_test ? s_cur_test : "?", (int)__LINE__,   \
              #cond);                                                                              \
      s_tests_fail++;                                                                              \
    }                                                                                              \
  } while (0)

#define ASSERT_TRUE(cond)  ASSERT(cond)
#define ASSERT_FALSE(cond) ASSERT(!(cond))

#define ASSERT_EQ(a, b)                                                                            \
  do {                                                                                             \
    s_asserts++;                                                                                   \
    if ((a) != (b)) {                                                                              \
      fprintf(stderr, "  FAIL [%s] line %d: expected %lld, got %lld\n",                            \
              s_cur_test ? s_cur_test : "?", (int)__LINE__, (long long)(b), (long long)(a));       \
      s_tests_fail++;                                                                              \
    }                                                                                              \
  } while (0)

#define ASSERT_STR_EQ(a, b)                                                                        \
  do {                                                                                             \
    s_asserts++;                                                                                   \
    if (strcmp((a), (b)) != 0) {                                                                   \
      fprintf(stderr, "  FAIL [%s] line %d: expected \"%s\", got \"%s\"\n",                        \
              s_cur_test ? s_cur_test : "?", (int)__LINE__, (b), (a));                             \
      s_tests_fail++;                                                                              \
    }                                                                                              \
  } while (0)

/** Assert that the captured terminal output contains / lacks @p needle. */
#define ASSERT_OUT(needle)     assert_out((needle), true, (int)__LINE__)
#define ASSERT_NOT_OUT(needle) assert_out((needle), false, (int)__LINE__)

/** Assert that a command list (help, ?) in the captured output shows / lacks command @p name. */
#define ASSERT_LISTED(name)     assert_listed((name), true, (int)__LINE__)
#define ASSERT_NOT_LISTED(name) assert_listed((name), false, (int)__LINE__)

#define RUN_SUITE(suite)                                                                           \
  do {                                                                                             \
    int before = s_tests_fail;                                                                     \
    suite();                                                                                       \
    int failed = s_tests_fail - before;                                                            \
    printf("  %s: %s\n", failed ? "FAIL" : "PASS", #suite);                                        \
  } while (0)

/*=======================================================================================
 * Loopback Transport and Clock
 *=======================================================================================*/

#define TEST_POOL_SIZE 48

/* Checks of optional features are compiled only when the feature is (CLI_ENABLE_*): the
 * suite runs in the default build and with any feature compiled out. */

static char s_in[8192];
static size_t s_in_len;
static size_t s_in_pos;
static char s_out[131072];
static size_t s_out_len;
static uint32_t s_now;

static cli_struct_t s_cli;
static cli_cmd_struct_t s_pool[TEST_POOL_SIZE];

static cli_transport_ret_t t_available(void *ctx) {
  (void)ctx;
  return (s_in_pos < s_in_len) ? 1 : 0;
}

static cli_transport_ret_t t_read(void *ctx) {
  (void)ctx;
  return (cli_transport_ret_t)(unsigned char)s_in[s_in_pos++];
}

static bool s_write_fails;
static cli_transport_buflen_t s_write_chunk; /* 0 = accept everything; else max per call */

static cli_transport_ret_t t_write(void *ctx, const uint8_t *buf, cli_transport_buflen_t len) {
  cli_transport_ret_t rc = -1; /* write failure requested by the test */

  (void)ctx;
  if (!s_write_fails) {
    if (s_write_chunk > 0 && len > s_write_chunk) {
      len = s_write_chunk; /* short write: the engine must send the rest itself */
    }
    if (s_out_len + (size_t)len < sizeof(s_out)) {
      memcpy(&s_out[s_out_len], buf, (size_t)len);
      s_out_len += (size_t)len;
      s_out[s_out_len] = '\0';
    }
    rc = (cli_transport_ret_t)len;
  }
  return rc;
}

static uint32_t t_now(void *ctx) {
  (void)ctx;
  return s_now;
}

static void out_clear(void) {
  s_out_len = 0;
  s_out[0] = '\0';
}

static int out_count(const char *needle) {
  int n = 0;
  for (const char *p = strstr(s_out, needle); p != NULL; p = strstr(p + 1, needle)) {
    n++;
  }
  return n;
}

/** Print the captured output for a failure report, control characters made visible. */
static void print_out(void) {
  fputs("    output was: \"", stderr);
  for (size_t i = 0; i < s_out_len; i++) {
    unsigned char c = (unsigned char)s_out[i];
    if (c == '\r') {
      fputs("\\r", stderr);
    } else if (c == '\n') {
      fputs("\\n", stderr);
    } else if (c < 0x20 || c == 0x7F) {
      fprintf(stderr, "<%02X>", c);
    } else {
      fputc(c, stderr);
    }
  }
  fputs("\"\n", stderr);
}

static void assert_out(const char *needle, bool want, int line) {
  bool has = (strstr(s_out, needle) != NULL);
  s_asserts++;
  if (has != want) {
    fprintf(stderr, "  FAIL [%s] line %d: output %s \"%s\"\n", s_cur_test, line,
            want ? "lacks" : "unexpectedly has", needle);
    print_out();
    s_tests_fail++;
  }
}

/**
 * Where a command list (help, ?) in the captured output shows command @p name: its line,
 * "  name" followed by the help text or, without help text (CLI_ENABLE_COMMAND_HELP 0, or
 * none registered), by the line end. NULL when it is not listed.
 */
static const char *listed_at(const char *name) {
  const char *found = NULL;
  size_t n = strlen(name);

  for (const char *p = strstr(s_out, "\n  "); p != NULL && found == NULL;
       p = strstr(&p[1], "\n  ")) {
    if (strncmp(&p[3], name, n) == 0 && (p[3 + n] == ' ' || p[3 + n] == '\r')) {
      found = &p[1];
    }
  }
  return found;
}

static void assert_listed(const char *name, bool want, int line) {
  bool listed = (listed_at(name) != NULL);
  s_asserts++;
  if (listed != want) {
    fprintf(stderr, "  FAIL [%s] line %d: \"%s\" %s\n", s_cur_test, line, name,
            want ? "not listed" : "unexpectedly listed");
    print_out();
    s_tests_fail++;
  }
}

/** Tick the engine until it has consumed all queued input (or stops). */
static int8_t run(void) {
  int8_t rc = CLI_OK;
  for (int i = 0; i < 16 && rc == CLI_OK; i++) {
    rc = cli_session_engine(&s_cli);
  }
  return rc;
}

/** Queue @p s as typed input and process it. */
static int8_t type(const char *s) {
  size_t n = strlen(s);
  memcpy(&s_in[s_in_len], s, n);
  s_in_len += n;
  return run();
}

/*=======================================================================================
 * Test Commands
 *=======================================================================================*/

static int s_cb_count;

static int8_t cmd_echo(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  cli_print(cli, "ARGS");
  for (cli_argc_t i = 1; i < argc; i++) {
    cli_print(cli, " [%s]", argv[i]);
  }
  cli_println(cli, "");
  return CLI_OK;
}

static int8_t cmd_ask(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_print(cli, "Are you sure? ");
  return CLI_OK;
}

static int8_t cmd_name(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  s_cb_count++;
  cli_println(cli, "RAN:%s", cmd);
  return CLI_OK;
}

static int8_t cmd_calc(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_set_mode(cli, CLI_MODE_USER_BASE);
}

static int8_t cmd_arith(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_set_mode(cli, (cli_mode_t)(CLI_MODE_USER_BASE + 1));
}

static int8_t cmd_nest(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  int8_t inner = cli_exec(cli, "echo inner");
  cli_println(cli, "OUTER:%s rc=%d", (argc > 1) ? argv[1] : "-", (int)inner);
  return CLI_OK;
}

static int8_t cmd_loop(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_exec(cli, "loop"); /* runs itself: must be stopped by the nesting limit */
}

static int8_t cmd_nestpipe(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_exec(cli, "echo x | include x");
}

static int8_t cmd_longline(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  /* 1500 characters without a newline, each cli_print() within the format buffer. */
  static const char x100[] =
      "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
      "xxxxxxxxxxxxxxxxxxxx";
  int piece = (CLI_MAX_OUTPUT_BUF - 1 < 100) ? CLI_MAX_OUTPUT_BUF - 1 : 100;
  for (int left = 1500; left > 0; left -= piece) {
    cli_print(cli, "%.*s", (left < piece) ? left : piece, x100);
  }
  cli_println(cli, "");
  return CLI_OK;
}

static int8_t cmd_wideline(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  /* One line longer than the line buffer (HEAD ... TAIL), then a short line. */
  cli_print(cli, "HEAD");
  for (int left = CLI_MAX_OUTPUT_BUF + 50; left > 0; left -= 10) {
    cli_print(cli, "%.*s", (left < 10) ? left : 10, "yyyyyyyyyy");
  }
  cli_println(cli, "TAIL");
  cli_println(cli, "short");
  return CLI_OK;
}

static int8_t cmd_warn(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_print(cli, "partial");
  (void)cli_error(cli, "bad thing");
  return CLI_OK;
}

static int8_t cmd_relogin(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                          const char *argv[]) {
  (void)cmd;
  (void)argc;
  cli_request_auth(cli); /* empties the line editor while this line is still executing */
  cli_println(cli, "ARG0:%s", argv[0]);
  return CLI_OK;
}

static cli_cmd_handle_t s_h_show;
static cli_cmd_handle_t s_h_calc;
static cli_cmd_handle_t s_h_secret;

static void register_test_commands(void) {
  cli_cmd_handle_t h;

  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "echo", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY,
                        "Echo arguments");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "ask", cmd_ask, CLI_PRIV_USER, CLI_MODE_ANY,
                        "Partial line output");
  s_h_show =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "Show");
  (void)cli_add_command(&s_cli, s_h_show, "version", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "Version");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "showall", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "Show everything");
  s_h_secret = cli_add_command(&s_cli, CLI_CMD_ROOT, "secret", cmd_name, CLI_PRIV_USER,
                               CLI_MODE_ANY, "Hidden");
  cli_hide_command(&s_cli, s_h_secret);

  s_h_calc = cli_add_command(&s_cli, CLI_CMD_ROOT, "calc", cmd_calc, CLI_PRIV_USER, CLI_MODE_EXEC,
                             "Calculator menu");
  h = cli_add_command(&s_cli, s_h_calc, "arith", cmd_arith, CLI_PRIV_USER, CLI_MODE_ANY,
                      "Arithmetic menu");
  (void)cli_add_command(&s_cli, h, "add", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "Add");

  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "alpha", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "A");
#if CLI_ENABLE_ALIASES
  (void)cli_cmd_add_alias(&s_cli, h, "zeta1");
#endif
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "alpine", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "B");
#if CLI_ENABLE_ALIASES
  (void)cli_cmd_add_alias(&s_cli, h, "zeta2");
#endif

  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "nest", cmd_nest, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "loop", cmd_loop, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "nestpipe", cmd_nestpipe, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "longline", cmd_longline, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "wideline", cmd_wideline, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "warn", cmd_warn, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "relogin", cmd_relogin, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
}

/** Create a fresh session with no commands (same pool every time). */
static void session_new_empty(void) {
  cli_transport_struct_t tp;
  cli_platform_struct_t pf;

  memset(&tp, 0, sizeof(tp));
  memset(&pf, 0, sizeof(pf));
  tp.available = t_available;
  tp.read = t_read;
  tp.write = t_write;
  pf.now_sec = t_now;

  s_in_len = 0;
  s_in_pos = 0;
  s_now = 1000U;
  s_cb_count = 0;
  s_write_fails = false;
  s_write_chunk = 0;
  out_clear();

  cli_init(&s_cli, "rtr", &tp, &pf, s_pool, TEST_POOL_SIZE);
  cli_set_idle_timeout(&s_cli, 0U);
}

/** Create a fresh session with the built-ins and the test commands, like the example servers. */
static void session_new(void) {
  session_new_empty();
  cli_add_builtin_cmds(&s_cli);
  register_test_commands();
}

static void session_start(void) {
  cli_start(&s_cli);
  (void)run();
  out_clear();
}

/*=======================================================================================
 * Command Dispatch
 *=======================================================================================*/

static void test_help_shows_text(void) {
  TEST_START("help_shows_text");
  session_new();
  session_start();

  type("help\r");
#if CLI_ENABLE_COMMAND_HELP
  ASSERT_OUT("  exit                Exit session");
  ASSERT_OUT("Show commands");
  ASSERT_NOT_OUT("secret"); /* hidden */
#else
  ASSERT_OUT("  exit\r\n");
  ASSERT_NOT_OUT("secret"); /* hidden */
#endif
  TEST_END();
}

static void test_subcommand_runs_once(void) {
  TEST_START("subcommand_runs_once");
  session_new();
  session_start();

  type("usage commands\r");
  ASSERT_OUT("Common usage:");
  ASSERT_NOT_OUT("Usage information.");

  out_clear();
  type("usage bogus\r");
  ASSERT_OUT("% Unknown command: bogus");
  ASSERT_NOT_OUT("Usage information.");
  ASSERT_EQ(cli_exec(&s_cli, "usage bogus"), CLI_ERR);
  TEST_END();
}

static void test_exact_match_ignores_case(void) {
  TEST_START("exact_match_ignores_case");
  session_new();
  session_start();

  /* "show" and "showall" share a prefix: an exact name must win in any case. */
  type("SHOW version\r");
  ASSERT_OUT("RAN:version");
  ASSERT_NOT_OUT("Ambiguous");
  TEST_END();
}

static void test_hidden_command_exact_only(void) {
  TEST_START("hidden_command_exact_only");
  session_new();
  session_start();

  type("secret\r");
  ASSERT_OUT("RAN:secret");
  out_clear();
  type("secr\r");
  ASSERT_OUT("% Unknown command: secr");
  TEST_END();
}

static void test_print_partial_line(void) {
  TEST_START("print_partial_line");
  session_new();
  session_start();

  type("ask\r");
  ASSERT_OUT("Are you sure? ");

#if CLI_ENABLE_PIPE_FILTER
  /* Also with a per-line consumer installed (line-buffered path). */
  out_clear();
  type("ask | include sure\r");
  ASSERT_OUT("Are you sure?");
#endif
  TEST_END();
}

/*=======================================================================================
 * Navigation
 *=======================================================================================*/

static void test_exit_unwinds_modes(void) {
  TEST_START("exit_unwinds_modes");
  session_new();
  session_start();

  type("enable\r");
  type("configure\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_CONFIG);
  out_clear();
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  ASSERT_OUT("rtr# ");
  out_clear();
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_OUT("rtr> ");
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}

static void test_end_and_disable(void) {
  TEST_START("end_and_disable");
  session_new();
  session_start();

  type("enable\r");
  type("configure\r");
  type("end\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);

  type("enable\r");
  type("configure\r");
  type("end\r");
  type("disable\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  TEST_END();
}

static void test_user_mode_submenus(void) {
  TEST_START("user_mode_submenus");
  session_new();
  session_start();

  type("calc\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE);
  ASSERT_OUT("calc> ");
  type("arith\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE + 1);
  out_clear();
  type("add\r");
  ASSERT_OUT("RAN:add");
  out_clear();
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE);
  ASSERT_OUT("calc> ");
  out_clear();
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_OUT("rtr> ");
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  TEST_END();
}

static int8_t cmd_grant_submenu(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
  return CLI_OK;
}

static int8_t cmd_grant_mode_submenu(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                     const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
  return cli_set_mode(cli, CLI_MODE_USER_BASE + 5);
}

static int8_t cmd_mode5(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_set_mode(cli, CLI_MODE_USER_BASE + 5);
}

/* Returns to the enclosing mode, raises the privilege there and opens its submenu. */
static int8_t cmd_up_grant(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  (void)cli_set_mode(cli, CLI_MODE_EXEC);
  cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
  return CLI_OK;
}

/* Returns to the enclosing mode, gives up the privilege there and opens a new mode. */
static int8_t cmd_reroute(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                          const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  (void)cli_set_mode(cli, CLI_MODE_EXEC);
  cli_set_privilege(cli, CLI_PRIV_USER);
  return cli_set_mode(cli, CLI_MODE_USER_BASE + 6);
}

static void test_submenu_privilege_after_return(void) {
  cli_cmd_handle_t h;

  TEST_START("submenu_privilege_after_return");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "m5", cmd_mode5, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "upgrant", cmd_up_grant, CLI_PRIV_USER,
                      CLI_MODE_USER_BASE + 5, "");
  (void)cli_add_command(&s_cli, h, "y", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "reroute", cmd_reroute, CLI_PRIV_USER,
                      CLI_MODE_USER_BASE + 5, "");
  (void)cli_add_command(&s_cli, h, "x", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  /* A grant made after returning to the enclosing mode ends with the submenu. */
  type("m5\r");
  type("upgrant\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);

  /* A privilege given up there does not come back when the submenu is left. */
  type("m5\r");
  cli_set_privilege(&s_cli, CLI_PRIV_PRIVILEGED);
  type("reroute\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE + 6);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  type("exit\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}

static cli_cmd_handle_t s_enclosing_menu;

static int8_t cmd_ok(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cli;
  (void)cmd;
  (void)argc;
  (void)argv;
  return CLI_OK;
}

/* Run from another command: removes the submenu the session is in. */
static int8_t cmd_remove_menu(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                              const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_remove_command(cli, s_enclosing_menu);
}

/* Submenu command: grants privilege for its submenu, then runs a helper command. */
static int8_t cmd_grant_then_exec(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                  const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
  return cli_exec(cli, "inner");
}

static void test_submenu_privilege_nested_removal(void) {
  cli_cmd_handle_t h;

  TEST_START("submenu_privilege_nested_removal");
  session_new();
  s_enclosing_menu = cli_add_command(&s_cli, CLI_CMD_ROOT, "sss", cmd_ok, CLI_PRIV_USER,
                                     CLI_MODE_EXEC, "");
  h = cli_add_command(&s_cli, s_enclosing_menu, "ttt", cmd_ok, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "leaf", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  /* Built-ins, so they run inside 'ttt'. */
  h = cli_add_command(&s_cli, CLI_CMD_BUILTIN, "outer", cmd_grant_then_exec, CLI_PRIV_USER,
                      CLI_MODE_EXEC, "");
  (void)cli_add_command(&s_cli, h, "o1", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "inner", cmd_remove_menu, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* The command run from 'outer' removes the submenus the session is in, while 'outer'
   * is still running: the privilege 'outer' granted still ends with its submenu. */
  type("sss\r");
  type("ttt\r");
  type("outer\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("exit\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}

static void test_submenu_privilege_ends_on_exit(void) {
  cli_cmd_handle_t h;

  TEST_START("submenu_privilege_ends_on_exit");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "lab", cmd_grant_submenu, CLI_PRIV_USER,
                      CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "probe", cmd_name, CLI_PRIV_PRIVILEGED, CLI_MODE_ANY, "");
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "rack", cmd_grant_mode_submenu, CLI_PRIV_USER,
                      CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "probe", cmd_name, CLI_PRIV_PRIVILEGED,
                        CLI_MODE_USER_BASE + 5, "");
  session_start();

  /* The privilege a submenu command grants lasts while the submenu is open. */
  type("lab\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("exit\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);

  /* Also when the command switches mode after raising the privilege. */
  type("rack\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE + 5);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);

  /* 'enable' is not a submenu: its privilege stays. */
  type("enable\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("lab\r");
  type("exit\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  TEST_END();
}

static void test_lowered_privilege_kept_on_exit(void) {
  TEST_START("lowered_privilege_kept_on_exit");
  session_new();
  session_start();
  ASSERT_EQ(type("enable\r"), CLI_OK);
  ASSERT_EQ(type("configure\r"), CLI_OK);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_CONFIG);

  /* The application takes the privilege away (from a timer, say): leaving the level it
   * was saved with does not give it back. */
  cli_set_privilege(&s_cli, CLI_PRIV_USER);
  ASSERT_EQ(type("exit\r"), CLI_OK);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  (void)type("configure\r");
  ASSERT_TRUE(cli_get_mode(&s_cli) != CLI_MODE_CONFIG);
  TEST_END();
}

static cli_cmd_handle_t s_detach_target;

/* Removes the submenu it is in (not recursively): it is left detached. */
static int8_t cmd_remove_own_menu(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                  const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_remove_command(cli, s_detach_target);
}

static void test_detached_command_not_entered(void) {
  cli_cmd_handle_t h;

  TEST_START("detached_command_not_entered");
  session_new();
  s_detach_target =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "grp", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  h = cli_add_command(&s_cli, s_detach_target, "outer", cmd_remove_own_menu, CLI_PRIV_USER,
                      CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "inner", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  /* 'outer' detaches itself by removing 'grp': its submenu is not entered, and the
   * subcommands below it stay out of reach. */
  type("grp outer\r");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  out_clear();
  type("inner\r");
  ASSERT_NOT_OUT("RAN:inner");
  TEST_END();
}

static void test_submenu_lists_reachable_commands(void) {
  cli_cmd_handle_t h;

  TEST_START("submenu_lists_reachable_commands");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "zz", cmd_ok, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "showx", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "clear", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
#if CLI_ENABLE_ALIASES
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, s_h_show, "display"), CLI_OK);
#endif
  session_start();
  type("zz\r");

  /* The top-level 'show' and its alias are not offered in a submenu. */
  out_clear();
  type("?");
  ASSERT_OUT("showx");
  ASSERT_NOT_OUT("display");
  ASSERT_NOT_LISTED("show");
#if CLI_SUBMENU_LISTS_BUILTINS && CLI_ENABLE_ALIASES
  ASSERT_LISTED("cls"); /* the built-in 'clear', by the alias zz doesn't take */
#endif
  type("\x15");
  out_clear();
  type("display\r");
  ASSERT_OUT("% Unknown command");

  /* zz's own 'clear' takes the keyword; 'cls' still clears the screen. */
  out_clear();
  type("usage commands\r");
  ASSERT_NOT_OUT("clear / cls");
#if CLI_ENABLE_ALIASES
  ASSERT_OUT("  cls               Clear screen");
#else
  ASSERT_NOT_OUT("Clear screen");
#endif
  TEST_END();
}

static void test_navigation_depth_limit(void) {
  TEST_START("navigation_depth_limit");
  session_new();

  for (int i = 0; i < CLI_MAX_CONTEXT_DEPTH; i++) {
    ASSERT_EQ(cli_set_mode(&s_cli, (cli_mode_t)(100 + i)), CLI_OK);
  }
  ASSERT_EQ(cli_set_mode(&s_cli, 999), CLI_ERR_NOMEM);
  ASSERT_EQ(cli_get_mode(&s_cli), 100 + CLI_MAX_CONTEXT_DEPTH - 1);
  /* Returning to an enclosing mode pops back to it. */
  ASSERT_EQ(cli_set_mode(&s_cli, 101), CLI_OK);
  ASSERT_EQ(s_cli.nav_depth, 2);
  TEST_END();
}

#if CLI_ENABLE_MODE_NAMES
static void test_mode_name_for_user_mode(void) {
  TEST_START("mode_name_for_user_mode");
  session_new();
  session_start();

  ASSERT_EQ(cli_set_mode_name(&s_cli, CLI_MODE_USER_BASE + 5, "lab"), CLI_OK);
  ASSERT_EQ(cli_set_mode(&s_cli, CLI_MODE_USER_BASE + 5), CLI_OK);
  type("\r");
  ASSERT_OUT("rtr(lab)> ");
  ASSERT_EQ(cli_set_mode_name(&s_cli, CLI_MODE_USER_BASE + 5, ""), CLI_OK);
  out_clear();
  type("\r");
  ASSERT_OUT("rtr> ");
  TEST_END();
}
#endif

static void test_ctrl_d_follows_quit_policy(void) {
  TEST_START("ctrl_d_follows_quit_policy");
  session_new();
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_IGNORE);
  session_start();

  ASSERT_EQ(type("\x04"), CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
  ASSERT_OUT("rtr> ");

  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(type("\x04"), CLI_ERR_QUIT);
  TEST_END();
}

/*=======================================================================================
 * Command Pool
 *=======================================================================================*/

static void test_negative_handles_rejected(void) {
  TEST_START("negative_handles_rejected");
  session_new();
  cli_poolsize_t count = s_cli.cmd_pool_count;

  ASSERT_EQ(cli_remove_command(&s_cli, CLI_CMD_ROOT), CLI_ERR);
  ASSERT_EQ(cli_remove_command_recursive(&s_cli, CLI_CMD_ROOT), CLI_ERR);
  ASSERT_EQ(cli_remove_command(&s_cli, -7), CLI_ERR);
  cli_hide_command(&s_cli, CLI_CMD_ROOT);
  cli_hide_command(&s_cli, TEST_POOL_SIZE + 3);
#if CLI_ENABLE_ALIASES
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, CLI_CMD_ROOT, "x"), CLI_ERR);
  ASSERT_EQ(cli_add_command_duplicate(&s_cli, CLI_CMD_ROOT, "x"), CLI_CMD_INVALID);
#endif
  ASSERT_EQ(s_cli.cmd_pool_count, count);
  TEST_END();
}

static void test_add_command_validation(void) {
  TEST_START("add_command_validation");
  session_new();
  cli_poolsize_t count = s_cli.cmd_pool_count;
  char long_name[CLI_MAX_NAME_LEN + 1];

  memset(long_name, 'n', sizeof(long_name) - 1U);
  long_name[sizeof(long_name) - 1U] = '\0';

  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "", cmd_name, 0, 0, "x"), CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "a b", cmd_name, 0, 0, "x"), CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "a?", cmd_name, 0, 0, "x"), CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "a|b", cmd_name, 0, 0, "x"), CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, long_name, cmd_name, 0, 0, "x"),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_INVALID, "orphan", cmd_name, 0, 0, "x"),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, TEST_POOL_SIZE - 1, "orphan", cmd_name, 0, 0, "x"),
            CLI_CMD_INVALID);
#if CLI_ENABLE_ALIASES
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, s_h_show, "bad alias"), CLI_ERR);
#endif
  ASSERT_EQ(s_cli.cmd_pool_count, count);
  TEST_END();
}

static void test_reinit_clears_pool(void) {
  TEST_START("reinit_clears_pool");
  session_new();
  cli_poolsize_t count = s_cli.cmd_pool_count;

  session_new(); /* same pool, like a server accepting the next client */
  ASSERT_EQ(s_cli.cmd_pool_count, count);
  session_start();
  type("help\r");
  ASSERT_EQ(out_count("  exit"), 1);
  TEST_END();
}

static void test_remove_detaches_children(void) {
  TEST_START("remove_detaches_children");
  session_new();
  session_start();

  cli_cmd_handle_t net =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "net", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "Net");
  (void)cli_add_command(&s_cli, net, "ping", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "Ping");
  ASSERT_EQ(cli_remove_command(&s_cli, net), CLI_OK);

  /* The freed slot is reused; the old child must not reappear under the new node. */
  cli_cmd_handle_t foo =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "foo", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY, "Foo");
  ASSERT_EQ(foo, net);
  type("foo ping\r");
  ASSERT_NOT_OUT("RAN:ping");
  ASSERT_OUT("ARGS [ping]");

  /* Removing the submenu the user is in moves them back out. */
  type("calc\r");
  ASSERT_EQ(s_cli.context, s_h_calc);
  ASSERT_EQ(cli_remove_command_recursive(&s_cli, s_h_calc), CLI_OK);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  out_clear();
  type("\r");
  ASSERT_OUT("rtr> ");
  TEST_END();
}

static void test_remove_subtree(void) {
  static const char *const levels[] = {"l0", "l1", "l2", "l3", "l4", "l5", "l6", "l7"};
  cli_cmd_handle_t lab;
  cli_cmd_handle_t node;
  cli_poolsize_t count;

  TEST_START("remove_subtree");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "keep", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  count = s_cli.cmd_pool_count;
  /* lab: a chain of eight submenus ending in a command, and a command beside the chain (a
   * submenu with a handler is entered when typed on its own) */
  lab = cli_add_command(&s_cli, CLI_CMD_ROOT, "lab", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, lab, "side", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  node = lab;
  for (size_t i = 0U; i < sizeof(levels) / sizeof(levels[0]); i++) {
    node = cli_add_command(&s_cli, node, levels[i], cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  }
  (void)cli_add_command(&s_cli, node, "deep", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  ASSERT_EQ(s_cli.cmd_pool_count, count + 11);
  session_start();

  /* Inside the subtree, three levels down */
  type("lab\rl0\rl1\r");
  ASSERT_EQ(s_cli.nav_depth, 3);

  ASSERT_EQ(cli_remove_command_recursive(&s_cli, lab), CLI_OK);
  ASSERT_EQ(s_cli.cmd_pool_count, count);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(s_cli.nav_depth, 0);
  for (cli_poolsize_t i = 0; i < s_cli.cmd_pool_size; i++) {
    ASSERT_EQ(s_cli.cmd_pool[i].flags & CLI_CMD_FLAG_REMOVING, 0);
  }

  out_clear();
  type("lab\r");
  ASSERT_OUT("% Unknown command: lab");
  out_clear();
  type("keep\r");
  ASSERT_OUT("RAN:keep");
  TEST_END();
}

static cli_cmd_handle_t s_drop_root; /* the subtree cmd_drop_subtree() removes */

static int8_t cmd_drop_subtree(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                               const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_remove_command_recursive(cli, s_drop_root);
}

static void test_command_removes_enclosing_subtree(void) {
  cli_cmd_handle_t inner;
  cli_poolsize_t count;

  TEST_START("command_removes_enclosing_subtree");
  session_new();
  count = s_cli.cmd_pool_count;
  s_drop_root =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "lab", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  inner = cli_add_command(&s_cli, s_drop_root, "inner", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, inner, "drop", cmd_drop_subtree, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  type("lab\rinner\r");
  ASSERT_EQ(s_cli.context, inner);
  /* The running command removes the submenus it runs in: the session leaves them */
  type("drop\r");
  ASSERT_EQ(s_cli.cmd_pool_count, count);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(s_cli.nav_depth, 0);
  out_clear();
  type("\r");
  ASSERT_OUT("rtr> ");
  TEST_END();
}

/*=======================================================================================
 * Line Editor
 *=======================================================================================*/

static void test_csi_with_parameters(void) {
  TEST_START("csi_with_parameters");
  session_new();
  session_start();

  /* Ctrl+Right (ESC[1;5C) and a private-mode sequence must not insert text. */
  type("hel\x1b[1;5Cp\x1b[?25h\r");
  ASSERT_OUT("  exit");
  ASSERT_NOT_OUT("5C");
  ASSERT_NOT_OUT("25h");

  /* Ctrl+Left moves the cursor like Left. */
  out_clear();
  type("hep\x1b[1;5Dl\r");
  ASSERT_OUT("  exit");

  /* Linux console F1 (ESC [ [ A) and Shift+F1 as SS3 with a modifier (ESC O 2 P) insert
   * nothing; a modified SS3 arrow (ESC O 5 D) moves the cursor like Left. */
  out_clear();
  type("hel\x1b[[Ap\x1bO2P\r");
  ASSERT_OUT("  exit");
  out_clear();
  type("hep\x1bO5Dl\r");
  ASSERT_OUT("  exit");
  TEST_END();
}

#if CLI_ENABLE_TAB_COMPLETION
static void test_tab_completes_at_cursor(void) {
  TEST_START("tab_completes_at_cursor");
  session_new();
  session_start();

  type("show ve extra");
  type("\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"); /* cursor right after "ve" */
  type("\t");
  ASSERT_STR_EQ(s_cli.input, "show version  extra");
  out_clear();
  type("\r");
  ASSERT_OUT("RAN:version");
  TEST_END();
}
#endif

#if CLI_ENABLE_TAB_COMPLETION && CLI_ENABLE_ALIASES
static void test_tab_common_prefix_of_aliases(void) {
  TEST_START("tab_common_prefix_of_aliases");
  session_new();
  session_start();

  type("ze\t");
  ASSERT_STR_EQ(s_cli.input, "zeta");
  type("1\t");
  ASSERT_STR_EQ(s_cli.input, "zeta1 ");
  TEST_END();
}
#endif

static void test_question_mark(void) {
  TEST_START("question_mark");
  session_new();
  session_start();

  type("show ?");
  ASSERT_OUT("version");
  ASSERT_STR_EQ(s_cli.input, "show ");

  /* Inside quotes '?' is ordinary text. */
  type("\x15"); /* Ctrl+U */
  out_clear();
  type("echo \"a?b\"\r");
  ASSERT_OUT("ARGS [a?b]");
  TEST_END();
}

/*=======================================================================================
 * Tokenizer, Execution API, Filters
 *=======================================================================================*/

static void test_quoted_arguments(void) {
  TEST_START("quoted_arguments");
  session_new();
  session_start();

  type("echo \"a b\" c \"x\\\"y\" \"\"\r");
  ASSERT_OUT("ARGS [a b] [c] [x\"y] []");

  out_clear();
  type("echo \"open\r");
  ASSERT_OUT("% Unterminated quoted string.");
  ASSERT_NOT_OUT("ARGS");

  /* More words than CLI_MAX_ARGS: only testable when such a line fits the editor. */
#if 4 + 2 * (CLI_MAX_ARGS + 2) < CLI_MAX_INPUT_LEN
  {
    char many[4 + 2 * (CLI_MAX_ARGS + 2) + 2] = "echo";
    for (int i = 0; i < CLI_MAX_ARGS + 2; i++) {
      strcat(many, " a");
    }
    strcat(many, "\r");
    out_clear();
    type(many);
    ASSERT_OUT("% Too many arguments.");
    ASSERT_NOT_OUT("ARGS");
  }
#endif
  TEST_END();
}

static void test_exec_api(void) {
  TEST_START("exec_api");
  session_new();

  char too_long[CLI_MAX_INPUT_LEN + 8];
  memset(too_long, 'x', sizeof(too_long) - 1U);
  memcpy(too_long, "echo ", 5);
  too_long[sizeof(too_long) - 1U] = '\0';
  ASSERT_EQ(cli_exec(&s_cli, too_long), CLI_ERR_NOMEM);
  ASSERT_NOT_OUT("ARGS");

  const char *const argv[] = {"echo", "a b", "x|y", "", "q\"uote", "back\\slash"};
  ASSERT_EQ(cli_exec_argv(&s_cli, argv, 6), CLI_OK);
  ASSERT_OUT("ARGS [a b] [x|y] [] [q\"uote] [back\\slash]");
  TEST_END();
}

#if CLI_ENABLE_PRINT_TRANSPORT_CB
static int s_transport_lines;
static int s_transport_chars;
static char s_last_line[128];

static void capture_line(cli_struct_t *cli, const char *line) {
  (void)cli;
  s_transport_lines++;
  s_transport_chars += (int)strlen(line);
  snprintf(s_last_line, sizeof(s_last_line), "%s", line);
}
#endif

#if CLI_ENABLE_PIPE_FILTER && CLI_ENABLE_COMMAND_HELP
static void test_pipe_filters(void) {
  TEST_START("pipe_filters");
  session_new();
  session_start();

  type("help | include Exit\r");
  ASSERT_OUT("Exit session");
  ASSERT_NOT_OUT("Show commands");

  out_clear();
  type("help | inc \"Quit session\"\r");
  ASSERT_OUT("Quit session");
  ASSERT_NOT_OUT("Exit session");

  out_clear();
  type("usage keys | exclude Ctrl\r");
  ASSERT_OUT("Tab");
  ASSERT_NOT_OUT("Ctrl-W");

  out_clear();
  type("help | bogus x\r");
  ASSERT_OUT("% Invalid filter: bogus");
  ASSERT_NOT_OUT("Exit session");

  out_clear();
  type("help | include\r");
  ASSERT_OUT("% Missing filter pattern.");

  out_clear();
  type("echo \"a|b\"\r");
  ASSERT_OUT("ARGS [a|b]");

#if CLI_ENABLE_PRINT_TRANSPORT_CB
  /* The count total reaches a per-line consumer too. */
  s_transport_lines = 0;
  cli_set_print_transport_cb(&s_cli, capture_line);
  type("usage keys | count\r");
  ASSERT_STR_EQ(s_last_line, "Count: 16");
  cli_set_print_transport_cb(&s_cli, NULL);
#endif
  TEST_END();
}
#endif

static int s_v_kind;

static int capture_print_v(cli_struct_t *cli, cli_print_kind_enum_t kind, const char *fmt,
                           va_list ap) {
  char buf[64];
  (void)cli;
  s_v_kind = (int)kind;
  return vsnprintf(buf, sizeof(buf), fmt, ap);
}

static void test_print_cb_v_kind(void) {
  TEST_START("print_cb_v_kind");
  session_new();
  cli_set_print_cb_v(&s_cli, capture_print_v);

  ASSERT_EQ(cli_println(&s_cli, "x%d", 12), 3);
  ASSERT_EQ(s_v_kind, CLI_PRINT_KIND_PRINTLN);
  (void)cli_print(&s_cli, "y");
  ASSERT_EQ(s_v_kind, CLI_PRINT_KIND_PRINT);
  (void)cli_error(&s_cli, "z");
  ASSERT_EQ(s_v_kind, CLI_PRINT_KIND_ERROR);
  TEST_END();
}

/*=======================================================================================
 * History
 *=======================================================================================*/

#if CLI_ENABLE_HISTORY
static void test_history_ring_evicts_oldest(void) {
  TEST_START("history_ring_evicts_oldest");
  session_new();
  session_start();

  char line[32];
  for (int i = 0; i < 400; i++) {
    snprintf(line, sizeof(line), "c%d\r", i);
    type(line);
  }
  ASSERT_EQ(s_cli.history_count, CLI_MAX_HISTORY);

  /* Long entries (as long as the editor takes, at most 302 characters) force wrap-around:
   * the newest commands must survive intact. */
#define XS ((CLI_MAX_INPUT_LEN - 3 < 300) ? CLI_MAX_INPUT_LEN - 3 : 300)
  char long_line[XS + 4];
  for (int i = 0; i < 20; i++) {
    memset(long_line, 'x', XS);
    long_line[XS] = (char)('0' + i / 10); /* two-digit entry number */
    long_line[XS + 1] = (char)('0' + i % 10);
    long_line[XS + 2] = '\r';
    long_line[XS + 3] = '\0';
    type(long_line);
  }
  ASSERT_TRUE(s_cli.history_count >= CLI_HISTORY_BUF_SIZE / (XS + 3) - 1);

  /* The newest entries that fit next to 'history' itself (8 bytes) are listed whole; each
   * long entry takes XS + 3 bytes. */
  out_clear();
  type("history\r");
#if CLI_MAX_HISTORY >= 2 && (XS + 3) + 8 <= CLI_HISTORY_BUF_SIZE
  ASSERT_OUT("x19");
#endif
#if CLI_MAX_HISTORY >= 3 && 2 * (XS + 3) + 8 <= CLI_HISTORY_BUF_SIZE
  ASSERT_OUT("x18");
#endif
  ASSERT_OUT("history");
  TEST_END();
#undef XS
}
#endif

#if CLI_ENABLE_HISTORY
static void test_history_cleared_on_restart(void) {
  TEST_START("history_cleared_on_restart");
  session_new();
  session_start();

  type("show version\r");
  cli_restart_session(&s_cli);
  (void)run();
  out_clear();
  type("\x1b[A");
  ASSERT_NOT_OUT("show version");
  ASSERT_EQ(s_cli.history_count, 0);
  TEST_END();
}
#endif

/*=======================================================================================
 * Authentication
 *=======================================================================================*/

#if CLI_ENABLE_AUTH
static void test_enable_prompt_waits_for_password(void) {
  TEST_START("enable_prompt_waits_for_password");
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  session_start();

  type("enable\r");
  ASSERT_OUT("Password: ");
  ASSERT_NOT_OUT("rtr> ");
  out_clear();
  type("s3cret\r");
  ASSERT_OUT("rtr# ");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  type("exit\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static void test_password_keys_not_echoed(void) {
  TEST_START("password_keys_not_echoed");
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  session_start();

  type("show version\r");
  type("enable\r");
  out_clear();
  /* Home, Right x2, Delete, Up: none of these may reveal the secret or history. */
  type("hunter\x1b[H\x1b[C\x1b[C\x1b[3~\x1b[A\x1bOA");
  ASSERT_EQ((long long)s_out_len, 0);
  ASSERT_STR_EQ(s_cli.input, "hunter");
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static void test_login_prompt_hides_history(void) {
  TEST_START("login_prompt_hides_history");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  session_start();

  type("admin\rpw\r");
  type("show version\r");
  cli_request_auth(&s_cli);
  out_clear();
  type("\x1b[A");
  ASSERT_NOT_OUT("show version");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}

static int s_mode_exec_count;

/* Mode-change callback that runs a command, e.g. to log the change. */
static void mode_cb_runs_command(cli_struct_t *cli, cli_mode_t mode, cli_priv_t priv) {
  (void)mode;
  (void)priv;
  s_mode_exec_count++;
  (void)cli_exec(cli, "echo mode-changed");
}

static int8_t auth_cb_grants(cli_struct_t *cli, const char *user, const char *pass) {
  int8_t ok = CLI_ERR_AUTH;
  (void)user;
  if (strcmp(pass, "S3cretPW") == 0) {
    cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
    ok = CLI_OK;
  }
  return ok;
}

static void test_login_secret_never_shown(void) {
  TEST_START("login_secret_never_shown");

  /* Authorization callback: the privilege it grants notifies the mode-change callback. */
  session_new();
  cli_set_authorization_cb(&s_cli, auth_cb_grants);
  cli_require_authorization(&s_cli, true);
  cli_set_mode_change_cb(&s_cli, mode_cb_runs_command);
  session_start();
  type("admin\r");
  out_clear();
  s_mode_exec_count = 0;
  type("S3cretPW\r");
  ASSERT_TRUE(s_mode_exec_count > 0);
  ASSERT_OUT("ARGS [mode-changed]");
  ASSERT_NOT_OUT("S3cret");
  ASSERT_NOT_OUT("Password:");
  ASSERT_EQ(out_count("rtr# "), 1); /* shown once, after the login line is done */
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);

  /* Local user table: the same. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "S3cretPW", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  cli_set_mode_change_cb(&s_cli, mode_cb_runs_command);
  session_start();
  type("admin\r");
  out_clear();
  s_mode_exec_count = 0;
  type("S3cretPW\r");
  ASSERT_TRUE(s_mode_exec_count > 0);
  ASSERT_NOT_OUT("S3cret");
  ASSERT_NOT_OUT("Password:");
  ASSERT_EQ(out_count("rtr# "), 1);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  cli_set_mode_change_cb(&s_cli, NULL);
  TEST_END();
}

#if CLI_ENABLE_TIME_SOURCE
#if CLI_ENABLE_PERIODIC_CALLBACK
static int8_t periodic_requests_auth(cli_struct_t *cli) {
  cli_request_auth(cli);
  return CLI_OK;
}
#endif

static void test_lockout_survives_new_session(void) {
  TEST_START("lockout_survives_new_session");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  session_start();

  type("admin\rx\radmin\rx\radmin\rx\r");
  ASSERT_OUT("Lock-Out");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);

  /* A new session on the same line (a reconnecting client, a reopened terminal) does not
   * get a fresh round of guesses: it waits out the lockout. */
  out_clear();
  cli_start(&s_cli);
  type("admin\rpw\r");
  ASSERT_OUT("Lock-Out");
  ASSERT_NOT_OUT("Username:");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);

  /* The same for a restart (e.g. an 'exit' / 'quit' / idle reset policy). */
  cli_restart_session(&s_cli);
  type("admin\rpw\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);

  /* Nor does a request for a new login (cli_request_auth()). */
  cli_request_auth(&s_cli);
  type("admin\rpw\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);

  /* Once it is over, the new session starts at its own login. */
  out_clear();
  s_now += 31U;
  (void)run();
  ASSERT_OUT("Username: ");
  type("admin\rpw\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);

#if CLI_ENABLE_PERIODIC_CALLBACK
  /* An enable lockout: a request for a new login from a periodic callback during it drops
   * the user, and the lockout still runs to its end before the login. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3"), CLI_OK);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  session_start();
  type("admin\rpw\renable\rx\renable\rx\renable\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  cli_set_periodic_cb(&s_cli, periodic_requests_auth);
  s_now += 2U;
  (void)run();
  cli_set_periodic_cb(&s_cli, NULL);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  out_clear();
  s_now += 31U;
  (void)run();
  ASSERT_OUT("Username: ");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
#endif
  TEST_END();
}
#endif

static void test_login_empty_username_reprompts(void) {
  TEST_START("login_empty_username_reprompts");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  session_start();

  /* Enter alone at Username: asks again: no password prompt, no failed attempt. */
  type("\r\n\r\n\r\n\r\n");
  ASSERT_EQ(out_count("Username: "), 4);
  ASSERT_NOT_OUT("Password:");
  ASSERT_NOT_OUT("Authentication failed");
  ASSERT_EQ(s_cli.auth_attempts, 0);

  out_clear();
  type("admin\r\npw\r\n");
  ASSERT_OUT("rtr# ");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static void test_enable_attempt_limit(void) {
  TEST_START("enable_attempt_limit");
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  session_start();

  type("enable\rx\r");
  type("enable\rx\r");
  ASSERT_EQ(type("enable\rx\r"), CLI_ERR_AUTH);
  ASSERT_OUT("Closing Session");

#if CLI_ENABLE_TIME_SOURCE
  /* Lockout: input during the lockout is discarded, the shell returns afterwards. */
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 30U);
  session_start();
  /* "show version" arrives in the same burst that starts the lockout: discarded too. */
  type("enable\rx\renable\rx\renable\rx\rshow version\r");
  ASSERT_OUT("Lock-Out Session");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  ASSERT_EQ(s_in_pos, s_in_len);
  type("show version\r");
  s_now += 31U;
  out_clear();
  (void)run();
  ASSERT_OUT("rtr> ");
  ASSERT_NOT_OUT("RAN:version");
  type("show version\r");
  ASSERT_OUT("RAN:version");
#endif

  /* Lockout requested but no clock: the session is closed instead. */
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_time_source(&s_cli, NULL, NULL);
  session_start();
  type("enable\rx\renable\rx\r");
  ASSERT_EQ(type("enable\rx\r"), CLI_ERR_AUTH);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static cli_struct_t *s_cb_cli;

static int8_t auth_cb(cli_struct_t *cli, const char *user, const char *pass) {
  int8_t rc = CLI_ERR_AUTH;
  s_cb_cli = cli;
  if (strcmp(pass, "pw") == 0) {
    if (strcmp(user, "root") == 0) {
      cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
    }
    rc = CLI_OK;
  } else {
    cli_set_privilege(cli, CLI_PRIV_SUPERADMIN); /* must not survive a rejection */
  }
  return rc;
}
#endif

#if CLI_ENABLE_AUTH
static void test_auth_callback_sets_privilege(void) {
  TEST_START("auth_callback_sets_privilege");
  session_new();
  cli_set_authorization_cb(&s_cli, auth_cb);
  cli_require_authorization(&s_cli, true);
  session_start();

  type("root\rbad\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  type("root\rpw\r");
  ASSERT_TRUE(s_cb_cli == &s_cli);
  ASSERT_OUT("rtr# ");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT); /* privileged exec is the login floor */

  session_new();
  cli_set_authorization_cb(&s_cli, auth_cb);
  cli_require_authorization(&s_cli, true);
  session_start();
  type("bob\rpw\r");
  ASSERT_OUT("rtr> ");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}

static int8_t auth_cb_enters_config(cli_struct_t *cli, const char *user, const char *pass) {
  (void)pass;
  if (strcmp(user, "root") == 0) {
    cli_set_privilege(cli, CLI_PRIV_PRIVILEGED);
  }
  (void)cli_set_mode(cli, CLI_MODE_CONFIG);
  return CLI_OK;
}

/* A login starts at its floor (privileged or user exec), whatever mode its callback entered:
 * no level below it for 'exit' to return to. */
static void test_login_floor_after_callback_mode(void) {
  TEST_START("login_floor_after_callback_mode");
  session_new();
  cli_set_authorization_cb(&s_cli, auth_cb_enters_config);
  cli_require_authorization(&s_cli, true);
  session_start();
  type("root\rpw\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);

  session_new();
  cli_set_authorization_cb(&s_cli, auth_cb_enters_config);
  cli_require_authorization(&s_cli, true);
  session_start();
  type("bob\rpw\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  TEST_END();
}
#endif

/*=======================================================================================
 * Idle Timeout
 *=======================================================================================*/

#if CLI_ENABLE_IDLE_TIMEOUT
static int s_idle_calls;

static int8_t idle_cb(cli_struct_t *cli) {
  (void)cli;
  s_idle_calls++;
  return CLI_OK;
}

static void test_idle_check_only_while_running(void) {
  TEST_START("idle_check_only_while_running");
  session_new();
  s_idle_calls = 0;

  /* Not started: the callback is not run. */
  cli_set_idle_timeout_cb(&s_cli, 5U, idle_cb);
  s_now += 100U;
  ASSERT_EQ(cli_check_idle_timeout(&s_cli), CLI_OK);
  ASSERT_EQ(s_idle_calls, 0);

  /* Closed by the timeout: checking the stopped session again does nothing. */
  cli_set_idle_timeout_cb(&s_cli, 5U, NULL);
  cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_CLOSE);
  session_start();
  s_now += 6U;
  ASSERT_EQ(run(), CLI_ERR_QUIT);
  ASSERT_EQ(out_count("Idle timeout"), 1);
  s_now += 6U;
  ASSERT_EQ(cli_check_idle_timeout(&s_cli), CLI_OK);
  ASSERT_EQ(out_count("Idle timeout"), 1);
  TEST_END();
}
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
static void test_idle_callback_always_fires(void) {
  TEST_START("idle_callback_always_fires");
  session_new();
  session_start();
  s_idle_calls = 0;

  /* Default policy is RESET_SESSION and no login is required. */
  cli_set_idle_timeout_cb(&s_cli, 5U, idle_cb);
  s_now += 6U;
  (void)run();
  ASSERT_EQ(s_idle_calls, 1);
  (void)run();
  ASSERT_EQ(s_idle_calls, 1); /* re-armed, not re-fired */
  s_now += 6U;
  (void)run();
  ASSERT_EQ(s_idle_calls, 2);
  TEST_END();
}

static int8_t idle_quit_cb(cli_struct_t *cli) {
  (void)cli;
  s_idle_calls++;
  return CLI_ERR_QUIT;
}

static void test_idle_callback_end_handled_once(void) {
  TEST_START("idle_callback_end_handled_once");
  session_new();
  session_start();
  s_idle_calls = 0;

  /* Checked from the main loop: a callback that ends the session ends it at once, so the
   * next engine call does not run it again. */
  cli_set_idle_timeout_cb(&s_cli, 10U, idle_quit_cb);
  s_now += 11U;
  ASSERT_EQ(cli_check_idle_timeout(&s_cli), CLI_ERR_QUIT);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  ASSERT_EQ(run(), CLI_ERR_QUIT);
  ASSERT_EQ(s_idle_calls, 1);
  TEST_END();
}
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
static void test_idle_reset_fires_once(void) {
  TEST_START("idle_reset_fires_once");
  session_new();
  session_start();

  type("enable\r");
  cli_set_idle_timeout(&s_cli, 5U);
  s_now += 6U;
  (void)run();
  ASSERT_OUT("Idle timeout. Session restarted.");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  s_now += 100U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout"), 1);

  /* Enter on the empty line leaves the session as a reset would: nothing to reset. */
  type("\r\r");
  s_now += 6U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout"), 1);

  type("enable\r"); /* a change a reset undoes */
  s_now += 6U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout"), 2);
  TEST_END();
}
#endif

/*=======================================================================================
 * NULL Safety
 *=======================================================================================*/

/*=======================================================================================
 * Round 2: nesting, line endings, output, registration
 *=======================================================================================*/

static void test_nested_exec(void) {
  TEST_START("nested_exec");
  session_new();
  session_start();

  /* The handler's own argv survives a nested cli_exec() and the inner output appears. */
  type("nest outerarg\r");
  ASSERT_OUT("ARGS [inner]");
  ASSERT_OUT("OUTER:outerarg rc=0");

#if CLI_ENABLE_PIPE_FILTER
  /* The outer pipe filter applies to nested output. */
  out_clear();
  type("nest outerarg | include OUTER\r");
  ASSERT_OUT("OUTER:outerarg");
  ASSERT_NOT_OUT("ARGS [inner]");

  /* A nested line may not carry its own filter. */
  out_clear();
  type("nestpipe\r");
  ASSERT_OUT("% Pipe filters cannot be used in a nested command.");
#endif

  /* Self-recursion is stopped by the nesting limit instead of overflowing the stack. */
  out_clear();
  type("loop\r");
  ASSERT_OUT("% Command nesting too deep.");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
  TEST_END();
}

static void test_exec_preserves_editor(void) {
  TEST_START("exec_preserves_editor");
  session_new();
#if CLI_ENABLE_AUTH
  cli_set_enable_secret(&s_cli, "hunter");
  session_start();
#else
  session_start();
#endif

  /* A line being typed survives a programmatic command. */
  type("show ve");
  ASSERT_EQ(cli_exec(&s_cli, "echo hi"), CLI_OK);
  ASSERT_OUT("ARGS [hi]");
  ASSERT_STR_EQ(s_cli.input, "show ve");
  type("\x15"); /* Ctrl+U */

#if CLI_ENABLE_AUTH && CLI_ENABLE_HISTORY
  /* So does a half-typed password. */
  type("enable\r");
  type("hun");
  ASSERT_EQ(cli_exec(&s_cli, "echo x"), CLI_OK);
  type("ter\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);

  /* Programmatic commands are not added to the user's history. */
  ASSERT_EQ(s_cli.history_count, 1); /* only the typed "enable" */
#endif
  TEST_END();
}

static void test_line_ending_pairs(void) {
  TEST_START("line_ending_pairs");
  session_new();
  session_start();

  type("echo a\n\recho b\r\necho c\r\r");
  ASSERT_OUT("ARGS [a]");
  ASSERT_OUT("ARGS [b]");
  ASSERT_OUT("ARGS [c]");
  /* LF CR and CR LF are one line ending each; CR CR is two (one empty line). */
  ASSERT_EQ(out_count("rtr> "), 4);
  TEST_END();
}

static void test_output_line_handling(void) {
  TEST_START("output_line_handling");
  session_new();
  session_start();

  /* A partial last line is terminated before the prompt in every output mode. */
  type("ask\r");
  ASSERT_OUT("Are you sure? \r\nrtr> ");

  /* An error is shown after the output produced before it. */
  out_clear();
  type("warn\r");
  ASSERT_OUT("partial\r\n% bad thing\r\n");

#if CLI_ENABLE_PRINT_TRANSPORT_CB
  /* Lines longer than the output buffer are delivered in pieces, nothing is lost. */
  s_transport_lines = 0;
  s_transport_chars = 0;
  cli_set_print_transport_cb(&s_cli, capture_line);
  type("longline\r");
  cli_set_print_transport_cb(&s_cli, NULL);
  ASSERT_EQ(s_transport_chars, 1500);
  ASSERT_EQ(s_transport_lines, (1500 + CLI_MAX_OUTPUT_BUF - 2) / (CLI_MAX_OUTPUT_BUF - 1));
#endif
  TEST_END();
}

static void test_short_writes(void) {
  TEST_START("short_writes");
  session_new();
  session_start();

  s_write_chunk = 3;
  type("help\r");
#if CLI_ENABLE_COMMAND_HELP
  ASSERT_OUT("  exit                Exit session");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
#else
  ASSERT_OUT("  exit\r\n");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
#endif
  TEST_END();
}

static void test_registration_rules(void) {
  TEST_START("registration_rules");
  session_new();

  /* Same name (any case) in overlapping modes is rejected; disjoint modes are fine. */
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "ECHO", cmd_echo, 0, CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_TRUE(cli_add_command(&s_cli, CLI_CMD_ROOT, "cfg", cmd_name, 0, CLI_MODE_CONFIG, "") >= 0);
  ASSERT_TRUE(cli_add_command(&s_cli, CLI_CMD_ROOT, "cfg", cmd_name, 0, CLI_MODE_EXEC, "") >= 0);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "cfg", cmd_name, 0, CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
#if CLI_ENABLE_ALIASES
  /* An alias may not shadow a sibling name either. */
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, s_h_show, "showall"), CLI_ERR);
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, s_h_show, "SHOW"), CLI_ERR);
#endif

#if CLI_ENABLE_AUTH
  /* Over-long enable secrets are refused instead of being silently shortened. */
  char long_secret[CLI_MAX_ENABLE_SECRET_LEN + 4];
  memset(long_secret, 's', sizeof(long_secret) - 1U);
  long_secret[sizeof(long_secret) - 1U] = '\0';
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "ok"), CLI_OK);
  ASSERT_EQ(cli_set_enable_secret(&s_cli, long_secret), CLI_ERR);
  ASSERT_STR_EQ(s_cli.enable_privilege_secret, "ok");
#endif
  TEST_END();
}

static void test_hidden_command_shadows_only_exactly(void) {
  cli_cmd_handle_t menu;

  TEST_START("hidden_command_shadows_only_exactly");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "debug", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  menu = cli_add_command(&s_cli, CLI_CMD_ROOT, "lab", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  /* A hidden command matches only its full name: "debug" does not reach "debugger", so it
   * does not take the built-in's keyword either. */
  cli_hide_command(&s_cli, cli_add_command(&s_cli, menu, "debugger", cmd_echo, CLI_PRIV_USER,
                                           CLI_MODE_ANY, ""));
  session_start();
  type("lab\r");

  out_clear();
  type("debug\r");
  ASSERT_OUT("RAN:debug");
  ASSERT_NOT_OUT("ARGS");
  out_clear();
  type("debugger\r");
  ASSERT_OUT("ARGS");
  TEST_END();
}

static void test_shadowed_root_keyword(void) {
  cli_cmd_handle_t menu;

  TEST_START("shadowed_root_keyword");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "debug", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "deploy", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  menu = cli_add_command(&s_cli, CLI_CMD_ROOT, "lab", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, menu, "item", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  /* A hidden submenu command (prints "ARGS") takes the built-in's keyword 'debug'. */
  cli_hide_command(&s_cli,
                   cli_add_command(&s_cli, menu, "debug", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY, ""));
  session_start();
  type("lab\r");

  /* An abbreviation of the taken keyword reaches neither command: Enter, '?' and Tab agree. */
  out_clear();
  type("deb\r");
  ASSERT_OUT("% Unknown command: deb");
  ASSERT_NOT_OUT("RAN:");
  ASSERT_NOT_OUT("ARGS");
  out_clear();
  type("deb?");
  ASSERT_OUT("% Unknown command.");
  type("\x15");

  /* The full keyword selects the submenu's command. */
  out_clear();
  type("debug\r");
  ASSERT_OUT("ARGS");
  ASSERT_NOT_OUT("RAN:");

#if CLI_SUBMENU_LISTS_BUILTINS
  /* 'de' is not ambiguous: the only built-in it can still reach is 'deploy'. */
  out_clear();
  type("de\r");
  ASSERT_NOT_OUT("Ambiguous");
  ASSERT_OUT("RAN:deploy");
  out_clear();
  type("de?");
  ASSERT_OUT("deploy");
  ASSERT_NOT_OUT("  debug");
  type("\x15");
#else
  /* Built-ins are not abbreviated in a submenu. */
  out_clear();
  type("de\r");
  ASSERT_OUT("% Unknown command: de");
#endif
  out_clear();
  type("deploy\r");
  ASSERT_OUT("RAN:deploy");
  TEST_END();
}

static void test_help_offers_cr_only_when_runnable(void) {
  cli_cmd_handle_t h;

  TEST_START("help_offers_cr_only_when_runnable");
  session_new();
  /* A container whose only subcommand is hidden: Enter on it cannot run anything. */
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "maint", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  cli_hide_command(&s_cli,
                   cli_add_command(&s_cli, h, "reboot", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, ""));
  session_start();

  type("maint ?");
  ASSERT_OUT("% Incomplete command.");
  ASSERT_NOT_OUT("<cr>");
  type("\x15");
  out_clear();
  type("help maint\r");
  ASSERT_OUT("% Incomplete command.");
  ASSERT_NOT_OUT("<cr>");
  out_clear();
  type("maint\r");
  ASSERT_OUT("% Incomplete command.");

  /* A command that runs and has subcommands: both are offered. */
  out_clear();
  type("usage ?");
  ASSERT_OUT("commands");
  ASSERT_OUT("<cr>");
  type("\x15");
  TEST_END();
}

static void test_help_and_completion_ui(void) {
  TEST_START("help_and_completion_ui");
  session_new();
  session_start();

  /* "word?" lists matching commands at this level, not the children of one of them. */
  type("sh?");
#if CLI_ENABLE_COMMAND_HELP
  ASSERT_OUT("show ");
  ASSERT_OUT("showall");
#else
  ASSERT_OUT("  show\r\n");
  ASSERT_OUT("showall");
#endif
  ASSERT_NOT_OUT("version");
  type("\x15");

#if CLI_ENABLE_TAB_COMPLETION
  /* Completion rewrites a plainly typed word in the keyword's case. */
  type("SH\t");
  ASSERT_STR_EQ(s_cli.input, "show");
  type("\x15");
#endif

  /* Usage text only mentions what exists. */
  out_clear();
  type("usage commands\r");
#if CLI_ENABLE_ALIASES
  ASSERT_OUT("clear / cls");
#else
  ASSERT_OUT("  clear  ");
#endif
  ASSERT_NOT_OUT("help show");

  /* Ctrl+L on a dumb terminal does not emit ANSI codes. */
  cli_set_ansi_supported(&s_cli, false);
  out_clear();
  type("\x0c");
  ASSERT_NOT_OUT("\x1b[2J");
  ASSERT_OUT("rtr> ");
  TEST_END();
}

static void test_remove_relocates_descendants(void) {
  TEST_START("remove_relocates_descendants");
  session_new();
  session_start();

  type("calc\r");
  type("arith\r");
  ASSERT_TRUE(s_cli.context != CLI_CMD_ROOT && s_cli.context != s_h_calc);
  /* Non-recursive removal of 'calc' while inside its child submenu 'arith'. */
  ASSERT_EQ(cli_remove_command(&s_cli, s_h_calc), CLI_OK);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  for (uint8_t i = 0U; i < s_cli.nav_depth; i++) {
    ASSERT_EQ(s_cli.nav_stack[i].context, CLI_CMD_ROOT);
  }
  TEST_END();
}

static void test_engine_rejects_bad_transport(void) {
  TEST_START("engine_rejects_bad_transport");
  ASSERT_EQ(cli_session_engine(NULL), CLI_ERR);

  session_new();
  s_cli.transport.read = NULL; /* e.g. a transport init that failed */
  cli_start(&s_cli);
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}

static void test_write_error_ends_session(void) {
  TEST_START("write_error_ends_session");
  session_new();
  session_start();

  s_write_fails = true; /* peer went away */
  ASSERT_EQ(type("help\r"), CLI_ERR);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}

/*=======================================================================================
 * Round 3
 *=======================================================================================*/

static void test_restart_keeps_line_ending(void) {
  TEST_START("restart_keeps_line_ending");
  session_new();
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_RESET_SESSION);
  session_start();

  /* The LF of "quit\r\n" belongs to the same line: exactly one prompt follows. */
  ASSERT_EQ(type("quit\r\n"), CLI_OK);
  ASSERT_EQ(out_count("rtr> "), 1);
  TEST_END();
}

static void test_help_after_arguments(void) {
  TEST_START("help_after_arguments");
  session_new();
  session_start();

  /* Words after a command without subcommands are arguments, not unknown commands. */
  ASSERT_EQ(type("echo 1 ?"), CLI_OK);
  ASSERT_OUT("<cr>");
  ASSERT_NOT_OUT("Unknown");
#if CLI_ENABLE_TAB_COMPLETION
  out_clear();
  ASSERT_EQ(type("\x15"
                 "echo 1 x\t"),
            CLI_OK);
  ASSERT_OUT("\a");
#endif
  TEST_END();
}

static void test_submenu_offers_only_its_commands(void) {
  TEST_START("submenu_offers_only_its_commands");
  session_new();
  session_start();

  ASSERT_EQ(type("calc\r"), CLI_OK);
  ASSERT_TRUE(s_cli.context == s_h_calc);
  out_clear();

#if CLI_ENABLE_TAB_COMPLETION
  /* The top-level 'echo' is not offered in a submenu. */
  ASSERT_EQ(type("ec\t"), CLI_OK);
  ASSERT_OUT("\a");
  out_clear();
#endif
  ASSERT_EQ(type("\x15?"), CLI_OK);
  ASSERT_OUT("arith");
  ASSERT_NOT_OUT("echo");
  ASSERT_NOT_OUT("  show");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_LISTED("exit");
  ASSERT_LISTED("help");
#else
  ASSERT_NOT_OUT("exit");
  ASSERT_NOT_OUT("help");
#endif
  out_clear();
  ASSERT_EQ(type("\x15help\r"), CLI_OK);
  ASSERT_OUT("arith");
  ASSERT_NOT_OUT("echo");
  out_clear();
  type("help echo\r");
  ASSERT_OUT("Unknown");
  out_clear();
  type("echo hi\r");
  ASSERT_OUT("% Unknown command: echo");
  out_clear();
  type("show version\r");
  ASSERT_OUT("% Unknown command: show");
  out_clear();
  type("quit\r"); /* top-level only */
  ASSERT_OUT("% Unknown command: quit");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);

#if CLI_ENABLE_HISTORY
  /* Built-ins run by their full keyword; abbreviated only where they are listed. */
  out_clear();
  type("history\r");
  ASSERT_NOT_OUT("Unknown");
  out_clear();
  type("hist\r");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_NOT_OUT("Unknown");
#else
  ASSERT_OUT("% Unknown command: hist");
#endif
#endif

  /* Ctrl-D ends the session from a submenu too. */
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(type("\x04"), CLI_ERR_QUIT);
  TEST_END();
}

static void test_start_begins_fresh_session(void) {
  TEST_START("start_begins_fresh_session");
  session_new();
  session_start();

  ASSERT_EQ(type("enable\r"), CLI_OK);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  ASSERT_EQ(type("quit\r"), CLI_ERR_QUIT);

  /* A new session on the same struct starts unprivileged with empty history. */
  cli_start(&s_cli);
  ASSERT_EQ(run(), CLI_OK);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
#if CLI_ENABLE_HISTORY
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(s_cli.history_count, 0);
#else
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
#endif

  /* A write failure of the previous peer does not end the next session. */
  s_write_fails = true;
  ASSERT_EQ(type("help\r"), CLI_ERR);
  s_write_fails = false;
  cli_start(&s_cli);
  ASSERT_EQ(run(), CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
  TEST_END();
}

static void test_set_mode_restores_privilege(void) {
  TEST_START("set_mode_restores_privilege");
  session_new();
  session_start();

  ASSERT_EQ(cli_set_mode(&s_cli, CLI_MODE_ANY), CLI_ERR);
  ASSERT_EQ(type("enable\r"), CLI_OK);
  ASSERT_EQ(type("configure\r"), CLI_OK);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_CONFIG);

  /* Returning to exec mode leaves the level 'enable' entered, with its privilege. */
  ASSERT_EQ(cli_set_mode(&s_cli, CLI_MODE_EXEC), CLI_OK);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(s_cli.nav_depth, 0);
  TEST_END();
}

static void test_rx_budget_per_tick(void) {
  TEST_START("rx_budget_per_tick");
  session_new();
  session_start();

  /* One budget and half another: the first tick takes the budget, the second the rest. */
  for (size_t i = 0; i < (size_t)CLI_MAX_RX_BYTES_PER_TICK * 3U / 2U; i++) {
    s_in[s_in_len++] = 'a';
  }
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_OK);
  ASSERT_EQ(s_in_pos, (size_t)CLI_MAX_RX_BYTES_PER_TICK);
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_OK);
  ASSERT_EQ(s_in_pos, s_in_len);
  TEST_END();
}

static void test_no_commands_after_write_error(void) {
  TEST_START("no_commands_after_write_error");
  session_new();
  session_start();

  s_write_fails = true;
  ASSERT_EQ(type("showall\rshowall\r"), CLI_ERR);
  ASSERT_EQ(s_cb_count, 0);
  TEST_END();
}

#if CLI_ENABLE_AUTH
static void test_auth_prompt_keeps_running_args(void) {
  TEST_START("auth_prompt_keeps_running_args");
  session_new();
  session_start();

  ASSERT_EQ(type("relogin\r"), CLI_OK);
  ASSERT_OUT("ARG0:relogin");
  ASSERT_OUT("Username: ");
  ASSERT_EQ(s_cli.input_len, 0);
  ASSERT_EQ(s_cli.input[0], '\0');

  /* The same through cli_exec() from outside a command, with a half-typed line. */
  session_new();
  session_start();
  ASSERT_EQ(type("ech"), CLI_OK);
  ASSERT_EQ(cli_exec(&s_cli, "relogin"), CLI_OK);
  ASSERT_OUT("ARG0:relogin");
  ASSERT_EQ(s_cli.input_len, 0);
  ASSERT_EQ(s_cli.input[0], '\0');
  TEST_END();
}
#endif

#if CLI_ENABLE_IDLE_TIMEOUT && CLI_ENABLE_AUTH
static void test_idle_untouched_session_not_reset(void) {
  TEST_START("idle_untouched_session_not_reset");

  /* Waiting at the first login prompt: nothing to reset. */
  session_new();
  cli_require_authorization(&s_cli, true);
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  s_now += 100U;
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");

  /* Enter on an empty username leaves the login prompt as it was: still nothing to reset. */
  type("\r\r\r\r");
  s_now += 100U;
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);

  /* Once something was typed, the reset applies (half-typed credentials are dropped). */
  type("adm");
  s_now += 6U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout. Session restarted."), 1);

  /* A username entered (waiting for the password) is dropped too. */
  session_new();
  cli_require_authorization(&s_cli, true);
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("admin\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_PASSWORD);
  s_now += 6U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout. Session restarted."), 1);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);

  /* A logged-in user is logged out, even at an untouched prompt. */
  session_new();
  (void)cli_add_user(&s_cli, "guest", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("guest\rpw\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_AUTHENTICATED);
  s_now += 6U;
  (void)run();
  ASSERT_EQ(out_count("Idle timeout. Session restarted."), 1);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);

  /* Without a login: Enter at the first prompt changes nothing either. */
  session_new();
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("\r\r");
  s_now += 100U;
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");

  /* The LF of a CR LF that restarted the session is not new activity. */
  session_new();
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_RESET_SESSION);
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("quit\r\n");
  s_now += 100U;
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");

  /* Closing still counts from the start: an unused connection is closed. */
  session_new();
  cli_set_idle_timeout(&s_cli, 5U);
  cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_CLOSE);
  session_start();
  s_now += 6U;
  ASSERT_EQ(run(), CLI_ERR_QUIT);
  ASSERT_OUT("Idle timeout.");
  TEST_END();
}
#endif

/* Round 4 regressions ------------------------------------------------------------------*/

#if CLI_ENABLE_AUTH
static void test_overlong_credentials_rejected(void) {
  char user[CLI_MAX_USERNAME_LEN];
  char pass[CLI_MAX_PASSWORD_LEN];
  char line[CLI_MAX_USERNAME_LEN + CLI_MAX_PASSWORD_LEN + 8];

  TEST_START("overlong_credentials_rejected");
  /* Longest valid username / password: typing one more character must not be cut back to a
   * matching value. */
  memset(user, 'u', sizeof(user) - 1U);
  user[sizeof(user) - 1U] = '\0';
  memset(pass, 'p', sizeof(pass) - 1U);
  pass[sizeof(pass) - 1U] = '\0';

  session_new();
  ASSERT_EQ(cli_add_user(&s_cli, user, pass, CLI_PRIV_USER), CLI_OK);
  cli_require_authorization(&s_cli, true);
  session_start();
  (void)snprintf(line, sizeof(line), "%s\r%sX\r", user, pass);
  type(line);
  ASSERT_OUT("Authentication failed");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  (void)snprintf(line, sizeof(line), "%sX\r%s\r", user, pass);
  type(line);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  (void)snprintf(line, sizeof(line), "%s\r%s\r", user, pass);
  type(line);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_AUTHENTICATED);

  /* Enable secret of the maximum length, typed with an extra character. */
  memset(pass, 's', sizeof(pass) - 1U);
  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, pass), CLI_OK);
  session_start();
  (void)snprintf(line, sizeof(line), "enable\r%sX\r", pass);
  type(line);
  ASSERT_OUT("Access denied");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
static void test_lockout_survives_idle_timeout(void) {
  TEST_START("lockout_survives_idle_timeout");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 30U);
  cli_set_idle_timeout(&s_cli, 10U);
  session_start();

  type("x\rx\rx\rx\rx\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  s_now += 11U; /* idle period over, lockout not */
  out_clear();
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);

  s_now += 20U; /* lockout over: login prompt, and a fresh idle period */
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_NOT_OUT("Idle timeout");
  type("admin\rpw\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_AUTHENTICATED);
  TEST_END();
}
#endif

static void test_empty_word_is_no_command(void) {
  TEST_START("empty_word_is_no_command");
  session_new();
  session_start();

  /* "show" has a single subcommand: an empty word must not select it. */
  type("show \"\"\r");
  ASSERT_EQ(s_cb_count, 0);
  ASSERT_OUT("Unknown command");
  out_clear();
  type("help show \"\"\r");
  ASSERT_OUT("Unknown command");
  TEST_END();
}

#if CLI_ENABLE_AUTH && CLI_ENABLE_HISTORY
static void test_relogin_not_in_new_history(void) {
  TEST_START("relogin_not_in_new_history");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_RESET_SESSION);
  session_start();

  type("admin\rpw\rshow version\rrelogin\radmin\rpw\r");
  ASSERT_EQ(s_cli.history_count, 0);
  type("show version\rquit\r");
  (void)run();
  type("admin\rpw\r");
  ASSERT_EQ(s_cli.history_count, 0);
  TEST_END();
}
#endif

/* Round 5 regressions ------------------------------------------------------------------*/

#if CLI_ENABLE_PERIODIC_CALLBACK
static int8_t periodic_restart_cb(cli_struct_t *cli) {
  cli_restart_session(cli);
  return CLI_OK;
}
#endif

static void test_restart_holds_pending_input(void) {
  TEST_START("restart_holds_pending_input");

#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
  /* Idle reset in the tick that also brings a keystroke: it waits for the login prompt
   * instead of reaching the command editor (no command list before login). */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("admin\rpw\r");
  s_now += 10U;
  out_clear();
  type("?");
  ASSERT_OUT("Idle timeout. Session restarted.");
  ASSERT_NOT_OUT("Show commands");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_STR_EQ(s_cli.input, "?");
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
  /* Without login: the whole line appears after the new prompt and runs as shown. */
  session_new();
  cli_set_idle_timeout(&s_cli, 5U);
  session_start();
  type("x");
  s_now += 10U;
  out_clear();
  type("echo abc\r"); /* the restart dropped the typed "x" */
  ASSERT_OUT("rtr> echo abc");
  ASSERT_OUT("ARGS [abc]");
#endif

#if CLI_ENABLE_PERIODIC_CALLBACK
  /* Same for a periodic callback that restarts the session. */
  session_new();
  cli_set_periodic_cb(&s_cli, periodic_restart_cb);
  cli_set_periodic_interval(&s_cli, 1U);
  session_start();
  s_now += 2U;
  out_clear();
  type("echo abc\r");
  ASSERT_OUT("rtr> echo abc");
  ASSERT_OUT("ARGS [abc]");
#endif
  TEST_END();
}

#if CLI_ENABLE_AUTH
static int8_t cmd_enable_twice(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                               const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  (void)cli_exec(cli, "enable");
  return cli_exec(cli, "enable"); /* a password prompt is already pending: refused */
}

#if CLI_ENABLE_TIME_SOURCE
static char s_enable_user[CLI_MAX_USERNAME_LEN + 1];

static int8_t enable_user_cb(cli_struct_t *cli, const char *user, const char *pass) {
  (void)cli;
  (void)snprintf(s_enable_user, sizeof(s_enable_user), "%s", user);
  return (strcmp(pass, "s3") == 0) ? CLI_OK : CLI_ERR_AUTH;
}
#endif
#endif

#if CLI_ENABLE_AUTH
static void test_enable_state_handling(void) {
  TEST_START("enable_state_handling");

  /* A second 'enable' while the password prompt is pending must not become the state to
   * return to: after the right secret the shell works normally again. */
  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3"), CLI_OK);
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "dbl", cmd_enable_twice, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();
  type("dbl\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_ENABLE_MODE_PASSWORD);
  type("s3\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  ASSERT_FALSE(s_cli.auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD);
  out_clear();
  type("echo x\r");
  ASSERT_OUT("ARGS [x]");

#if CLI_ENABLE_TIME_SOURCE
  /* The end of an enable lockout keeps the logged-in user's name. */
  session_new();
  (void)cli_add_user(&s_cli, "alice", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_enable_privilege_cb(&s_cli, enable_user_cb);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 30U);
  session_start();
  type("alice\rpw\r");
  type("enable\rx\renable\rx\renable\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  s_now += 31U;
  (void)run();
  s_enable_user[0] = '\0';
  type("enable\rs3\r");
  ASSERT_STR_EQ(s_enable_user, "alice");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
#endif
  TEST_END();
}
#endif

#if CLI_ENABLE_HISTORY
static void test_history_browse_ends_on_submit(void) {
  TEST_START("history_browse_ends_on_submit");
  session_new();
  session_start();

  type("echo aa\r");
  type("echo bb\r");
  type("\x1b[A\r"); /* re-run the newest entry: a duplicate, not stored again */
  type("\x1b[A");
  ASSERT_STR_EQ(s_cli.input, "echo bb");

  /* Browsing, then submitting an empty line, also ends the browse. */
  type("\x1b[A\x15\r");
  type("\x1b[A");
  ASSERT_STR_EQ(s_cli.input, "echo bb");
  TEST_END();
}
#endif

static int8_t quit_hook_partial(cli_struct_t *cli) {
  cli_print(cli, "Really quit?");
  return CLI_ERR;
}

static void test_ctrl_d_output_like_quit(void) {
  TEST_START("ctrl_d_output_like_quit");
  session_new();
  cli_set_quit_cb(&s_cli, quit_hook_partial);
  session_start();

  type("\x04");
  ASSERT_OUT("Really quit?\r\nrtr> ");
  TEST_END();
}

static void test_exec_from_outside_redraws(void) {
  TEST_START("exec_from_outside_redraws");
  session_new();
  session_start();

  /* A callback runs a command while the user is typing: its output goes below the line,
   * then the prompt and the typed text are shown again. */
  type("ec");
  out_clear();
  ASSERT_EQ(cli_exec(&s_cli, "echo hi"), CLI_OK);
  ASSERT_OUT("\r\nARGS [hi]\r\n");
  ASSERT_OUT("rtr> ec");
  type("ho x\r");
  ASSERT_OUT("ARGS [x]");
  TEST_END();
}

static void test_escape_parameter_saturates(void) {
  TEST_START("escape_parameter_saturates");
  session_new();
  session_start();

  type("\x1b[999999");
  ASSERT_EQ(s_cli.esc_param, 9999);
  type("~x");
  ASSERT_STR_EQ(s_cli.input, "x");
  TEST_END();
}

static void test_hostname_that_does_not_fit(void) {
  cli_transport_struct_t tp;
  char name[CLI_MAX_PROMPT_LEN + 1];

  TEST_START("hostname_that_does_not_fit");
  session_new();
  session_start();

  /* The longest name that fits is taken; one more character is refused, the old name
   * stays (a cut name would show another name in the prompt). */
  memset(name, 'h', sizeof(name));
  name[CLI_MAX_PROMPT_LEN - 1] = '\0';
  ASSERT_EQ(cli_set_hostname(&s_cli, name), CLI_OK);
  ASSERT_STR_EQ(s_cli.hostname, name);
  ASSERT_EQ(cli_set_hostname(&s_cli, "rtr"), CLI_OK);
  name[CLI_MAX_PROMPT_LEN - 1] = 'h';
  name[CLI_MAX_PROMPT_LEN] = '\0';
  ASSERT_EQ(cli_set_hostname(&s_cli, name), CLI_ERR);
  ASSERT_STR_EQ(s_cli.hostname, "rtr");
  out_clear();
  type("\r");
  ASSERT_OUT("rtr> ");
  ASSERT_EQ(cli_set_hostname(NULL, "x"), CLI_ERR);

  /* cli_init() keeps its default for a name that does not fit. */
  memset(&tp, 0, sizeof(tp));
  tp.available = t_available;
  tp.read = t_read;
  tp.write = t_write;
  cli_init(&s_cli, name, &tp, NULL, s_pool, TEST_POOL_SIZE);
  ASSERT_STR_EQ(s_cli.hostname, "cli");
  TEST_END();
}

static void test_banner_that_does_not_fit(void) {
#if CLI_ENABLE_BANNER
  char text[CLI_MAX_BANNER_LEN + 1];
#endif

  TEST_START("banner_that_does_not_fit");
  session_new();

#if CLI_ENABLE_BANNER
  /* The longest banner that fits is taken; one more character is refused, the old banner
   * stays (a cut banner would end in the middle of a line). */
  memset(text, 'b', sizeof(text));
  text[CLI_MAX_BANNER_LEN - 1] = '\0';
  ASSERT_EQ(cli_set_banner(&s_cli, text), CLI_OK);
  ASSERT_STR_EQ(s_cli.banner, text);
  ASSERT_EQ(cli_set_banner(&s_cli, "Welcome"), CLI_OK);
  text[CLI_MAX_BANNER_LEN - 1] = 'b';
  text[CLI_MAX_BANNER_LEN] = '\0';
  ASSERT_EQ(cli_set_banner(&s_cli, text), CLI_ERR);
  ASSERT_STR_EQ(s_cli.banner, "Welcome");
  ASSERT_EQ(cli_set_banner(&s_cli, NULL), CLI_OK);
  ASSERT_STR_EQ(s_cli.banner, "");
  ASSERT_EQ(cli_set_banner(NULL, "x"), CLI_ERR);
#else
  /* No banner storage: the setter reports that it cannot keep one. */
  ASSERT_EQ(cli_set_banner(&s_cli, "Welcome"), CLI_ERR);
#endif
  TEST_END();
}

static void test_registration_reports_failures(void) {
  cli_transport_struct_t tp;
  cli_cmd_struct_t small_pool[4];

  TEST_START("registration_reports_failures");
  session_new();

#if CLI_ENABLE_MODE_NAMES
  /* A mode name that does not fit is refused; the old one stays. */
  ASSERT_EQ(cli_set_mode_name(&s_cli, CLI_MODE_USER_BASE, "lab"), CLI_OK);
  ASSERT_EQ(cli_set_mode_name(&s_cli, CLI_MODE_USER_BASE,
                              "a-mode-name-that-is-much-longer-than-the-buffer"),
            CLI_ERR);
#endif

  /* Built-ins that do not fit the pool are reported. */
  memset(&tp, 0, sizeof(tp));
  tp.available = t_available;
  tp.read = t_read;
  tp.write = t_write;
  cli_init(&s_cli, "rtr", &tp, NULL, small_pool, 4);
  ASSERT_EQ(cli_add_builtin_cmds(&s_cli), CLI_ERR);
  session_new();
  ASSERT_EQ(s_cli.cmd_pool_count > 0, true);
  TEST_END();
}

/* Round 6 regressions ------------------------------------------------------------------*/

#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
static int8_t idle_relogin_cb(cli_struct_t *cli) {
  cli_restart_session(cli);
  cli_request_auth(cli); /* during the restart: must not be lost */
  return CLI_OK;
}
#endif

#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
static void test_relogin_requested_during_restart(void) {
  TEST_START("relogin_requested_during_restart");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_set_idle_timeout_cb(&s_cli, 5U, idle_relogin_cb);
  session_start();

  type("x");
  s_now += 10U;
  out_clear();
  (void)run();
  ASSERT_OUT("Username: ");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  out_clear();
  type("echo hi\r"); /* a username, not a command */
  ASSERT_NOT_OUT("ARGS [hi]");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_PASSWORD);

  /* A new connection (cli_start) forgets a request made for the previous one. */
  session_new();
  cli_set_idle_timeout_cb(&s_cli, 5U, idle_relogin_cb);
  session_start();
  type("x");
  s_now += 10U;
  (void)run();
  cli_start(&s_cli);
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_NONE);
  TEST_END();
}
#endif

static void test_unreachable_children_ignored(void) {
  cli_cmd_handle_t h;

  TEST_START("unreachable_children_ignored");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "info", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY,
                      "Info");
  (void)cli_add_command(&s_cli, h, "secret", cmd_name, CLI_PRIV_PRIVILEGED, CLI_MODE_ANY, "");
  session_start();

  /* For a user the privileged child does not exist: 'info' takes arguments, is no submenu. */
  type("info abc\r");
  ASSERT_OUT("ARGS [abc]");
  type("info\r");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  out_clear();
  type("info ?");
  ASSERT_NOT_OUT("secret");
  TEST_END();
}

static int8_t cmd_quit_inside(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                              const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  (void)cli_exec(cli, "quit");
  return CLI_OK; /* the session is stopped all the same */
}

static void test_engine_reports_stop_at_once(void) {
  const char *line = "qi\r";

  TEST_START("engine_reports_stop_at_once");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "qi", cmd_quit_inside, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  session_start();

  memcpy(&s_in[s_in_len], line, strlen(line));
  s_in_len += strlen(line);
  int8_t rc = cli_session_engine(&s_cli); /* one tick: ASSERT_EQ evaluates twice */
  ASSERT_EQ(rc, CLI_ERR_QUIT);
  TEST_END();
}

#if CLI_ENABLE_AUTH
static int8_t cmd_lock(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_request_auth(cli);
  cli_println(cli, "Session locked.");
  return CLI_OK;
}
#endif

#if CLI_ENABLE_AUTH
static void test_credential_prompt_placement(void) {
  TEST_START("credential_prompt_placement");

  /* From a command: the prompt follows the command's output. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "lock", cmd_lock, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();
  type("lock\r");
  ASSERT_OUT("Session locked.\r\nUsername: ");

  /* From outside any command while the user types: on a fresh line. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  session_start();
  type("ech");
  out_clear();
  cli_request_auth(&s_cli);
  ASSERT_TRUE(strncmp(s_out, "\r\nUsername: ", 12U) == 0);

  /* cli_exec() of such a command at the login prompt: the prompt is shown once. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "lock", cmd_lock, CLI_PRIV_USER, CLI_MODE_ANY, "");
  cli_require_authorization(&s_cli, true);
  session_start();
  out_clear();
  (void)cli_exec(&s_cli, "lock");
  ASSERT_EQ(out_count("Username: "), 1);

  /* The enable password prompt follows the command's output too. */
  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3"), CLI_OK);
  session_start();
  out_clear();
  type("enable\r");
  ASSERT_OUT("enable\r\nPassword: ");
  ASSERT_EQ(out_count("Password: "), 1);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static void test_partial_secret_erased(void) {
  TEST_START("partial_secret_erased");

  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  session_start();
  type("admin\rhunter");
  ASSERT_EQ(s_cli.input_len, 6);
  cli_restart_session(&s_cli);
  ASSERT_TRUE(s_cli.input[0] == '\0' && s_cli.input[1] == '\0' && s_cli.input[5] == '\0');

  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3cret"), CLI_OK);
  session_start();
  type("enable\rs3cr");
  cli_start(&s_cli);
  ASSERT_TRUE(s_cli.input[0] == '\0' && s_cli.input[1] == '\0' && s_cli.input[3] == '\0');
  TEST_END();
}
#endif

/* Round 7 regressions ------------------------------------------------------------------*/

#define TEST_MODE_IF (CLI_MODE_USER_BASE + 7)

static int8_t cmd_interface(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_set_mode(cli, TEST_MODE_IF); /* its subcommands live in TEST_MODE_IF */
}

static void test_submenu_entered_after_mode_switch(void) {
  cli_cmd_handle_t h;

  TEST_START("submenu_entered_after_mode_switch");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "interface", cmd_interface, CLI_PRIV_USER,
                      CLI_MODE_EXEC, "Interface");
  (void)cli_add_command(&s_cli, h, "shutdown", cmd_name, CLI_PRIV_USER, TEST_MODE_IF, "Shut");
  session_start();

  type("interface\r");
  ASSERT_EQ(s_cli.context, h);
  ASSERT_EQ(cli_get_mode(&s_cli), TEST_MODE_IF);
  out_clear();
  type("shutdown\r");
  ASSERT_OUT("RAN:shutdown");
  type("exit\r");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  TEST_END();
}

static void test_new_mode_starts_at_root(void) {
  cli_cmd_handle_t net;

  TEST_START("new_mode_starts_at_root");
  session_new();
  /* A submenu that stays in exec mode, and a built-in that switches mode from it. */
  net = cli_add_command(&s_cli, CLI_CMD_ROOT, "net", cmd_name, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  (void)cli_add_command(&s_cli, net, "ping", cmd_name, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "elevate", cli_cmd_builtin_enable,
                        CLI_PRIV_USER, CLI_MODE_EXEC, "");
  session_start();

  type("net\r");
  ASSERT_EQ(s_cli.context, net);
  out_clear();
  type("enable\r"); /* a top-level command: not reached in a submenu */
  ASSERT_OUT("% Unknown command: enable");
  ASSERT_EQ(s_cli.context, net);
  out_clear();
  type("elevate\r"); /* no secret: privileged exec, which has nothing to do with 'net' */
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_OUT("rtr# ");
  type("exit\r"); /* back where 'elevate' was typed */
  ASSERT_EQ(s_cli.context, net);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  TEST_END();
}

static void test_unusable_container_hidden(void) {
  cli_cmd_handle_t h;

  TEST_START("unusable_container_hidden");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "debug", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "Debug");
  (void)cli_add_command(&s_cli, h, "memory", cmd_name, CLI_PRIV_PRIVILEGED, CLI_MODE_ANY, "");
  session_start();

  type("debug memory\r");
  ASSERT_OUT("% Unknown command: debug");
  out_clear();
  type("help\r");
  ASSERT_NOT_OUT("debug");

  /* Once a subcommand is usable, the container is too. */
  type("enable\r");
  out_clear();
  type("debug memory\r");
  ASSERT_OUT("RAN:memory");
  TEST_END();
}

static void test_container_reached_through_privileged_level(void) {
  cli_cmd_handle_t svc;
  cli_cmd_handle_t admin;

  TEST_START("container_reached_through_privileged_level");
  session_new();
  /* svc's only command lies below a privileged submenu */
  svc = cli_add_command(&s_cli, CLI_CMD_ROOT, "svc", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  admin = cli_add_command(&s_cli, svc, "admin", NULL, CLI_PRIV_PRIVILEGED, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, admin, "reset", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  /* hollow: submenus without a command to run below them */
  (void)cli_add_command(
      &s_cli, cli_add_command(&s_cli, CLI_CMD_ROOT, "hollow", NULL, CLI_PRIV_USER, CLI_MODE_ANY, ""),
      "void", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  type("svc admin reset\r");
  ASSERT_OUT("% Unknown command: svc");
  out_clear();
  type("help\r");
  ASSERT_NOT_OUT("svc");
  ASSERT_NOT_OUT("hollow");

  type("enable\r");
  out_clear();
  type("svc admin reset\r");
  ASSERT_OUT("RAN:reset");
  out_clear();
  type("help\r");
  ASSERT_OUT("svc");
  ASSERT_NOT_OUT("hollow"); /* nothing to run below it, at any privilege */
  TEST_END();
}

#if CLI_ENABLE_AUTH
static int8_t enable_relogin_cb(cli_struct_t *cli, const char *user, const char *pass) {
  int8_t rc = CLI_OK;

  (void)user;
  if (strcmp(pass, "s3") != 0) {
    cli_request_auth(cli); /* a wrong secret logs the user out */
    rc = CLI_ERR_AUTH;
  }
  return rc;
}

static void test_enable_callback_relogin(void) {
  TEST_START("enable_callback_relogin");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_enable_privilege_cb(&s_cli, enable_relogin_cb);
  session_start();

  type("admin\rpw\r");
  out_clear();
  type("enable\rwrong\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_EQ(out_count("Username: "), 1);
  ASSERT_NOT_OUT("Access denied");
  out_clear();
  type("echo hi\r"); /* a username now, not a command */
  ASSERT_NOT_OUT("ARGS [hi]");
  TEST_END();
}
#endif

/* Round 8 regressions ------------------------------------------------------------------*/

static size_t s_flushed_len; /* s_out_len at the last transport flush */

static cli_transport_ret_t t_flush(void *ctx) {
  (void)ctx;
  s_flushed_len = s_out_len;
  return 0;
}

static void test_output_flushed_every_tick(void) {
  TEST_START("output_flushed_every_tick");
  session_new();
  s_cli.transport.flush = t_flush;
  s_flushed_len = 0;
  session_start();

  type("hel"); /* echo only: no prompt follows */
  ASSERT_EQ(s_flushed_len, s_out_len);
#if CLI_ENABLE_TAB_COMPLETION
  type("\t");
  ASSERT_OUT("p ");
  ASSERT_EQ(s_flushed_len, s_out_len);
#endif
  type("\r");
  out_clear();
  s_flushed_len = 0;
  (void)cli_exec(&s_cli, "echo x"); /* from the main loop, outside any tick */
  ASSERT_OUT("ARGS [x]");
  ASSERT_EQ(s_flushed_len, s_out_len);
  TEST_END();
}

static int8_t cmd_bye(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_print(cli, "line one\n");
  cli_print(cli, "Goodbye"); /* no newline: the command's output ends it */
  cli_restart_session(cli);
  return CLI_OK;
}

static void test_restart_keeps_command_output(void) {
  TEST_START("restart_keeps_command_output");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "bye", cmd_bye, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  type("bye\r");
  ASSERT_OUT("line one\r\nGoodbye\r\n");
#if CLI_ENABLE_PIPE_FILTER
  out_clear();
  type("bye | count\r");
  ASSERT_OUT("Count: 2");
  out_clear();
  type("bye | include Good\r");
  ASSERT_OUT("Goodbye\r\n");
  ASSERT_NOT_OUT("line one");
#endif

  /* Outside any command the new session starts below the line being typed. */
  type("sho");
  out_clear();
  cli_restart_session(&s_cli);
  (void)run();
  ASSERT_TRUE(strncmp(s_out, "\r\n", 2) == 0);
  ASSERT_OUT("rtr> ");
  TEST_END();
}

static int8_t cmd_leave(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cli;
  (void)cmd;
  (void)argc;
  (void)argv;
  return CLI_ERR_QUIT; /* ends the session */
}

static void test_exec_quit_ends_session(void) {
  TEST_START("exec_quit_ends_session");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "leave", cmd_leave, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  ASSERT_EQ(cli_exec(&s_cli, "leave"), CLI_ERR_QUIT);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  ASSERT_NOT_OUT("rtr> ");
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR_QUIT);
  TEST_END();
}

static int8_t cmd_su(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_privilege(cli, (cli_priv_t)15);
  return CLI_OK;
}

static void test_enable_keeps_higher_privilege(void) {
  TEST_START("enable_keeps_higher_privilege");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "su", cmd_su, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "admin", cmd_name, (cli_priv_t)15, CLI_MODE_ANY, "");
  session_start();

  type("su\renable\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), (cli_priv_t)15);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  out_clear();
  type("admin\r");
  ASSERT_OUT("RAN:admin");
  TEST_END();
}

#if CLI_ENABLE_AUTH
static int8_t restart_cb(cli_struct_t *cli, const char *user, const char *pass) {
  (void)user;
  (void)pass;
  cli_restart_session(cli);
  return CLI_ERR_AUTH;
}

static int8_t login_relogin_cb(cli_struct_t *cli, const char *user, const char *pass) {
  (void)user;
  (void)pass;
  cli_request_auth(cli); /* asks for a new login instead of granting this one */
  return CLI_OK;
}

static void test_credential_callback_restart(void) {
  TEST_START("credential_callback_restart");
  session_new();
  cli_set_enable_privilege_cb(&s_cli, restart_cb);
  session_start();

  type("enable\rx\r");
  ASSERT_EQ(out_count("rtr> "), 1); /* only the new session's prompt */
  ASSERT_NOT_OUT("Access denied");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);

  session_new();
  cli_require_authorization(&s_cli, true);
  cli_set_authorization_cb(&s_cli, restart_cb);
  session_start();
  type("admin\rpw\r");
  ASSERT_EQ(out_count("Username: "), 1);
  ASSERT_NOT_OUT("Authentication failed");
  ASSERT_EQ(s_cli.auth_attempts, 0);

  session_new();
  cli_require_authorization(&s_cli, true);
  cli_set_authorization_cb(&s_cli, login_relogin_cb);
  session_start();
  type("admin\rpw\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_EQ(out_count("Username: "), 1);
  ASSERT_NOT_OUT("rtr> ");
  TEST_END();
}

static void mode_cb_restarts_on_enable(cli_struct_t *cli, cli_mode_t mode, cli_priv_t priv) {
  (void)priv;
  if (mode == CLI_MODE_ENABLE) {
    cli_restart_session(cli);
  }
}

static void mode_cb_relogin_on_enable(cli_struct_t *cli, cli_mode_t mode, cli_priv_t priv) {
  (void)priv;
  if (mode == CLI_MODE_ENABLE) {
    cli_request_auth(cli);
  }
}

static void test_callback_replaces_session(void) {
  cli_cmd_handle_t h;

  TEST_START("callback_replaces_session");

  /* 'enable' whose mode-change callback restarts the session: the privilege belonged to
   * the old session, the new one starts unprivileged. */
  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3"), CLI_OK);
  cli_set_mode_change_cb(&s_cli, mode_cb_restarts_on_enable);
  session_start();
  type("enable\rs3\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_NOT_OUT("rtr# ");

  /* The same without a secret. */
  session_new();
  cli_set_mode_change_cb(&s_cli, mode_cb_restarts_on_enable);
  session_start();
  type("enable\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  ASSERT_NOT_OUT("rtr# ");

  /* A callback that asks for a new login instead: the login starts unprivileged. */
  session_new();
  ASSERT_EQ(cli_set_enable_secret(&s_cli, "s3"), CLI_OK);
  cli_set_mode_change_cb(&s_cli, mode_cb_relogin_on_enable);
  session_start();
  type("enable\rs3\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);

  /* A submenu command that asks for a new login does not enter its submenu. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "lockmenu", cmd_lock, CLI_PRIV_USER, CLI_MODE_ANY,
                      "");
  (void)cli_add_command(&s_cli, h, "leaf", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();
  type("admin\rpw\r");
  out_clear();
  type("lockmenu\r");
  ASSERT_OUT("Session locked.\r\nUsername: ");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  ASSERT_EQ(s_cli.nav_depth, 0);
  TEST_END();
}
#endif

static int8_t cmd_nop(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cli;
  (void)cmd;
  (void)argc;
  (void)argv;
  return CLI_OK;
}

#if CLI_ENABLE_PRINT_TRANSPORT_CB
static char s_lines[256];

static void t_line(cli_struct_t *cli, const char *line) {
  (void)cli;
  size_t len = strlen(s_lines);
  (void)snprintf(&s_lines[len], sizeof(s_lines) - len, "<%s>", line);
}
#endif

/* Round 8 regressions ------------------------------------------------------------------*/

#if CLI_ENABLE_PIPE_FILTER
/* One line longer than the output line buffer, printed in parts (nothing is cut off by
 * the format buffer). "NEEDLE" starts three characters before the first piece ends. */
static int8_t cmd_long_line(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[]) {
  char part[CLI_MAX_OUTPUT_BUF];

  (void)cmd;
  (void)argc;
  (void)argv;
  memset(part, 'a', sizeof(part) - 4U);
  part[sizeof(part) - 4U] = '\0';
  cli_print(cli, "%s", part);
  cli_println(cli, "NEEDLE tail");
  cli_println(cli, "other");
  return CLI_OK;
}

static void test_filter_long_line_pieces(void) {
  TEST_START("filter_long_line_pieces");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "long", cmd_long_line, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* A pattern split by the piece boundary is still found. */
  type("long | include NEEDLE\r");
  ASSERT_OUT("NEEDLE tail\r\n");
  ASSERT_NOT_OUT("other");
  out_clear();
  type("long | exclude NEEDLE\r");
  ASSERT_NOT_OUT("DLE tail");
  ASSERT_OUT("other\r\n");
  out_clear();
  type("long | begin NEEDLE\r");
  ASSERT_OUT("NEEDLE tail\r\n");
  ASSERT_OUT("other\r\n");

  /* The pieces of a line stay one line on the terminal. */
  out_clear();
  type("long | exclude other\r");
  ASSERT_OUT("aaaaNEEDLE tail\r\n");
  ASSERT_NOT_OUT("a\r\na");
  TEST_END();
}

static size_t s_pattern_pos;

/* One line longer than the output line buffer: dots with "abc" at s_pattern_pos. */
static int8_t cmd_pattern_line(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                               const char *argv[]) {
  char chunk[CLI_MAX_OUTPUT_BUF];
  size_t total = (size_t)CLI_MAX_OUTPUT_BUF + 40U;
  size_t i = 0U;

  (void)cmd;
  (void)argc;
  (void)argv;
  while (i < total) {
    size_t n = 0U;
    while (n < sizeof(chunk) - 1U && i < total) {
      bool in_pattern = (i >= s_pattern_pos && i < s_pattern_pos + 3U);
      chunk[n] = in_pattern ? (char)('a' + (i - s_pattern_pos)) : '.';
      n++;
      i++;
    }
    chunk[n] = '\0';
    cli_print(cli, "%s", chunk);
  }
  cli_println(cli, "");
  return CLI_OK;
}

static void test_filter_pattern_at_piece_boundary(void) {
  size_t cap = (size_t)CLI_MAX_OUTPUT_BUF - 1U; /* characters a full line buffer holds */

  TEST_START("filter_pattern_at_piece_boundary");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "pline", cmd_pattern_line, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* Every position around the end of the first full buffer: the pattern is found wherever
   * the piece boundary splits it. ("abc" also appears once in the echoed command.) */
  for (s_pattern_pos = cap - 6U; s_pattern_pos <= cap + 2U; s_pattern_pos++) {
    out_clear();
    type("pline | include abc\r");
    ASSERT_EQ(out_count("abc"), 2);
    out_clear();
    type("pline | exclude abc\r");
    ASSERT_EQ(out_count("abc"), 1);
    if (s_pattern_pos + 3U <= cap) {
      ASSERT_NOT_OUT(".."); /* found before any piece went out: nothing of the line shown */
    }
    out_clear();
    type("pline | begin abc\r");
    ASSERT_EQ(out_count("abc"), 2);
  }
  TEST_END();
}
#endif

static cli_cmd_handle_t s_swap_self;

/* Removes itself and registers a submenu, which takes over the freed slot. */
static int8_t cmd_swap(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  cli_cmd_handle_t h;

  (void)argc;
  (void)argv;
  (void)cli_remove_command(cli, s_swap_self);
  h = cli_add_command(cli, CLI_CMD_ROOT, "other", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(cli, h, "child", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  cli_println(cli, "cmd=%s reused=%d", cmd, (h == s_swap_self) ? 1 : 0);
  return CLI_OK;
}

static void test_command_removed_while_running(void) {
  TEST_START("command_removed_while_running");
  session_new();
  s_swap_self =
      cli_add_command(&s_cli, CLI_CMD_ROOT, "swap", cmd_swap, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  type("swap\r");
  ASSERT_OUT("cmd=swap reused=1"); /* its name survives the removal */
  ASSERT_EQ(s_cli.nav_depth, 0);   /* not taken for the submenu now in its slot */
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  TEST_END();
}

/* Prints a partial line, then runs an unknown command. */
static int8_t cmd_part_exec(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_print(cli, "partial ");
  (void)cli_exec(cli, "zz");
  cli_println(cli, "after");
  return CLI_OK;
}

static void test_nested_error_placement(void) {
  TEST_START("nested_error_placement");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "part", cmd_part_exec, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* On a line of its own, after the output already produced. */
  type("part\r");
  ASSERT_OUT("partial \r\n% Unknown command: zz\r\nafter\r\n");
#if CLI_ENABLE_PIPE_FILTER
  out_clear();
  type("part | include partial\r");
  ASSERT_OUT("partial \r\n% Unknown command: zz\r\n");
  ASSERT_NOT_OUT("after");

  /* A line that is only a filter is reported. */
  out_clear();
  type("| include a\r");
  ASSERT_OUT("% Missing command before '|'.");
#endif
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  /* Delivered like cli_error() lines. */
  s_lines[0] = '\0';
  cli_set_print_transport_cb(&s_cli, t_line);
  type("bogus\r");
  cli_set_print_transport_cb(&s_cli, NULL);
  ASSERT_STR_EQ(s_lines, "<% Unknown command: bogus>");
#endif
  TEST_END();
}

static void test_keyword_printable_ascii(void) {
  TEST_START("keyword_printable_ascii");
  session_new();
  /* Bytes the line editor does not accept could never be typed. */
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "caf\xC3\xA9", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "del\x7F", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_TRUE(cli_add_command(&s_cli, CLI_CMD_ROOT, "cafe~", cmd_name, CLI_PRIV_USER,
                              CLI_MODE_ANY, "") != CLI_CMD_INVALID);
  TEST_END();
}

#if CLI_ENABLE_LINE_WRAP
/* A VT100 screen of VT_WIDTH columns: what the terminal shows for the session's output.
 * Printable characters wrap the way terminals do: the last column of a row leaves the cursor
 * there until the next character arrives (deferred wrap). */
#define VT_WIDTH 20
#define VT_ROWS  12

static char s_vt[VT_ROWS][VT_WIDTH + 1];
static int s_vt_row;
static int s_vt_col;
static bool s_vt_pending;
static size_t s_vt_fed;
static int s_vt_queries; /* width queries (cursor position reports asked for) */

static void vt_clear_from(int row, int col) {
  for (int r = row; r < VT_ROWS; r++) {
    for (int c = (r == row) ? col : 0; c < VT_WIDTH; c++) {
      s_vt[r][c] = ' ';
    }
  }
}

static void vt_reset(void) {
  vt_clear_from(0, 0);
  for (int r = 0; r < VT_ROWS; r++) {
    s_vt[r][VT_WIDTH] = '\0';
  }
  s_vt_row = 0;
  s_vt_col = 0;
  s_vt_pending = false;
  s_vt_fed = s_out_len;
  s_vt_queries = 0;
}

static void vt_csi(int n, char final) {
  int count = (n > 0) ? n : 1;

  s_vt_pending = false;
  if (final == 'A') {
    s_vt_row = (s_vt_row - count < 0) ? 0 : s_vt_row - count;
  } else if (final == 'B') {
    s_vt_row = (s_vt_row + count >= VT_ROWS) ? VT_ROWS - 1 : s_vt_row + count;
  } else if (final == 'C') {
    s_vt_col = (s_vt_col + count >= VT_WIDTH) ? VT_WIDTH - 1 : s_vt_col + count;
  } else if (final == 'D') {
    s_vt_col = (s_vt_col - count < 0) ? 0 : s_vt_col - count;
  } else if (final == 'K') {
    for (int c = s_vt_col; c < VT_WIDTH; c++) {
      s_vt[s_vt_row][c] = ' ';
    }
  } else if (final == 'J') {
    if (n == 2) {
      vt_clear_from(0, 0);
    } else {
      vt_clear_from(s_vt_row, s_vt_col);
    }
  } else if (final == 'H') {
    s_vt_row = 0;
    s_vt_col = 0;
  } else if (final == 'n' && n == 6) {
    s_vt_queries++;
  } else {
    /* Not used by the editor. */
  }
}

/** Show on the screen what the session wrote since the last call. */
static void vt_update(void) {
  while (s_vt_fed < s_out_len) {
    unsigned char c = (unsigned char)s_out[s_vt_fed++];

    if (c == 0x1BU && s_vt_fed < s_out_len && s_out[s_vt_fed] == '[') {
      int n = 0;
      s_vt_fed++;
      bool first = true; /* only the first parameter is used */
      while (s_vt_fed < s_out_len &&
             ((s_out[s_vt_fed] >= '0' && s_out[s_vt_fed] <= '9') || s_out[s_vt_fed] == ';')) {
        if (s_out[s_vt_fed] == ';') {
          first = false;
        } else if (first) {
          n = n * 10 + (s_out[s_vt_fed] - '0');
        } else {
          /* A later parameter (e.g. a colour). */
        }
        s_vt_fed++;
      }
      vt_csi(n, s_out[s_vt_fed++]);
    } else if (c == '\r') {
      s_vt_col = 0;
      s_vt_pending = false;
    } else if (c == '\n') {
      s_vt_row = (s_vt_row + 1 < VT_ROWS) ? s_vt_row + 1 : s_vt_row;
      s_vt_pending = false;
    } else if (c == 0x08U) {
      s_vt_col = (s_vt_pending || s_vt_col == 0) ? s_vt_col : s_vt_col - 1;
      s_vt_pending = false;
    } else if (c >= 0x20U && c < 0x7FU) {
      if (s_vt_pending) {
        s_vt_col = 0;
        s_vt_row = (s_vt_row + 1 < VT_ROWS) ? s_vt_row + 1 : s_vt_row;
        s_vt_pending = false;
      }
      s_vt[s_vt_row][s_vt_col] = (char)c;
      if (s_vt_col == VT_WIDTH - 1) {
        s_vt_pending = true;
      } else {
        s_vt_col++;
      }
    } else {
      /* BEL and other controls do not change the screen. */
    }
  }
}

/** Assert that screen row @p row shows @p text (blanks to the end of the row). */
static void vt_assert_row(int row, const char *text, int line) {
  char expect[VT_WIDTH + 1];

  memset(expect, ' ', VT_WIDTH);
  expect[VT_WIDTH] = '\0';
  memcpy(expect, text, strlen(text));
  s_asserts++;
  if (strcmp(s_vt[row], expect) != 0) {
    fprintf(stderr, "  FAIL [%s] line %d: screen row %d is \"%s\", expected \"%s\"\n",
            s_cur_test, line, row, s_vt[row], expect);
    s_tests_fail++;
  }
}

#define ASSERT_ROW(row, text) vt_assert_row((row), (text), (int)__LINE__)

static void test_editor_follows_line_wrap(void) {
  TEST_START("editor_follows_line_wrap");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "echo", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  cli_set_terminal_width(&s_cli, VT_WIDTH);
  out_clear();
  vt_reset();
  cli_start(&s_cli);
  (void)run();

  /* "rtr> " and 30 characters: two rows. */
  type("echo abcdefghijklmnopqrstuvwxy");
  vt_update();
  ASSERT_ROW(0, "rtr> echo abcdefghij");
  ASSERT_ROW(1, "klmnopqrstuvwxy");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 15);

  /* Home goes to the first row; an insertion there pushes the rest along both rows. */
  type("\x01" "X");
  vt_update();
  ASSERT_ROW(0, "rtr> Xecho abcdefghi");
  ASSERT_ROW(1, "jklmnopqrstuvwxy");
  ASSERT_EQ(s_vt_row, 0);
  ASSERT_EQ(s_vt_col, 6);

  /* Deleting it again, and moving across the row boundary with the arrow keys. */
  type("\x08" "\x1b[C\x1b[C\x1b[C\x1b[C");
  vt_update();
  ASSERT_ROW(0, "rtr> echo abcdefghij");
  ASSERT_ROW(1, "klmnopqrstuvwxy");
  ASSERT_EQ(s_vt_col, 9);
  type("\x05\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"
       "\x1b[D\x1b[D");
  vt_update();
  ASSERT_EQ(s_vt_row, 0); /* 16 to the left of the end: the last column of the first row */
  ASSERT_EQ(s_vt_col, 19);

  /* A line that ends exactly at the end of a row ("rtr> " and 15 characters): the cursor
   * waits on the next row. */
  type("\x05\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08\x08");
  vt_update();
  ASSERT_ROW(0, "rtr> echo abcdefghij");
  ASSERT_ROW(1, "");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 0);
  type("\x08");
  vt_update();
  ASSERT_ROW(0, "rtr> echo abcdefghi");
  ASSERT_EQ(s_vt_row, 0);
  ASSERT_EQ(s_vt_col, 19);

  /* Ctrl+K from the middle clears the rest, on the rows below too. */
  type("klmnopqrstuvwxyz\x01\x1b[C\x1b[C\x1b[C\x1b[C\x0b");
  vt_update();
  ASSERT_ROW(0, "rtr> echo");
  ASSERT_ROW(1, "");

  /* Enter from the middle of a long line: the output starts below the whole line. */
  type(" abcdefghijklmnopqrstuvw\x01\r");
  vt_update();
  ASSERT_ROW(0, "rtr> echo abcdefghij");
  ASSERT_ROW(1, "klmnopqrstuvw");
  ASSERT_ROW(2, "ARGS [abcdefghijklmn");
  TEST_END();
}

static void test_edit_keys_follow_line_wrap(void) {
  TEST_START("edit_keys_follow_line_wrap");
  session_new();
  cli_set_terminal_width(&s_cli, VT_WIDTH);
  out_clear();
  vt_reset();
  cli_start(&s_cli);
  (void)run();

  /* "rtr> " and 33 characters: two rows. */
  type("echo one twothreefourfivesixseven");
  vt_update();
  ASSERT_ROW(0, "rtr> echo one twothr");
  ASSERT_ROW(1, "eefourfivesixseven");

  /* Esc D from the first row clears the second. */
  type("\033b\033d");
  vt_update();
  ASSERT_STR_EQ(s_cli.input, "echo one ");
  ASSERT_ROW(0, "rtr> echo one");
  ASSERT_ROW(1, "");
  ASSERT_EQ(s_vt_row, 0);
  ASSERT_EQ(s_vt_col, 14);

  /* Ctrl-U pulls the rest back across the rows. */
  type("twothreefourfivesixseven\033b\x15");
  vt_update();
  ASSERT_STR_EQ(s_cli.input, "twothreefourfivesixseven");
  ASSERT_ROW(0, "rtr> twothreefourfiv");
  ASSERT_ROW(1, "esixseven");
  ASSERT_EQ(s_vt_row, 0);
  ASSERT_EQ(s_vt_col, 5);

  /* Esc U across the row boundary leaves the cursor after the word. */
  type("\033u");
  vt_update();
  ASSERT_ROW(0, "rtr> TWOTHREEFOURFIV");
  ASSERT_ROW(1, "ESIXSEVEN");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 9);

  /* A case change that ends at the end of a row: the cursor moves to the next one. */
  type("\x01\033l\x01");
  for (int i = 0; i < 15; i++) {
    type("\033c");
  }
  vt_update();
  ASSERT_ROW(0, "rtr> TWOTHREEFOURFIV");
  ASSERT_ROW(1, "esixseven");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 0);
  type("X");
  vt_update();
  ASSERT_ROW(1, "Xesixseven");

  /* Ctrl-T across the row boundary, then one that ends at the end of a row. */
  type("\x02\x14");
  vt_update();
  ASSERT_STR_EQ(s_cli.input, "TWOTHREEFOURFIXVesixseven");
  ASSERT_ROW(0, "rtr> TWOTHREEFOURFIX");
  ASSERT_ROW(1, "Vesixseven");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 1);
  type("\x01");
  for (int i = 0; i < 14; i++) {
    type("\x06");
  }
  type("\x14");
  vt_update();
  ASSERT_ROW(0, "rtr> TWOTHREEFOURFXI");
  ASSERT_ROW(1, "Vesixseven");
  ASSERT_EQ(s_vt_row, 1);
  ASSERT_EQ(s_vt_col, 0);
  type("Y");
  vt_update();
  ASSERT_ROW(1, "YVesixseven");

  /* Ctrl-R from the first row: the line again below its last row, the cursor where it was. */
  type("\x01\x12");
  vt_update();
  ASSERT_ROW(2, "rtr> TWOTHREEFOURFXI");
  ASSERT_ROW(3, "YVesixseven");
  ASSERT_EQ(s_vt_row, 2);
  ASSERT_EQ(s_vt_col, 5);
  TEST_END();
}

static void test_terminal_width_query(void) {
  TEST_START("terminal_width_query");
  session_new();
  out_clear();
  vt_reset();
  cli_start(&s_cli);
  (void)run();
  vt_update();
  /* The session start asks the terminal for its width; the reply sets it. */
  ASSERT_EQ(s_vt_queries, 1);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0U);
  type("\x1b[24;132R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 132U);
  ASSERT_EQ(s_cli.input_len, 0);

  /* The same bytes without a query pending (a modified F3 key) change nothing. */
  type("\x1b[1;5R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 132U);

  /* Ctrl+L asks again: the terminal may have been resized. */
  type("\x0c");
  vt_update();
  ASSERT_EQ(s_vt_queries, 2);
  type("\x1b[30;80R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 80U);

  /* An explicit width (Telnet window size) leaves a pending query waiting: its reply, which
   * arrives later, is still the terminal's (not typed in) and the newer width. */
  type("\x0c");
  cli_set_terminal_width(&s_cli, 100U);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 100U);
  type("\x1b[30;60R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 60U);
  ASSERT_EQ(s_cli.input_len, 0);

#if CLI_ENABLE_AUTH
  /* A reply that arrives during the login is not typed into it. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  session_start();
  type("ad\x1b[24;90Rmin\rpw\r");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 90U);
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_AUTHENTICATED);
#endif
  TEST_END();
}

static void test_width_reply_handling(void) {
  TEST_START("width_reply_handling");

#if CLI_ENABLE_TIME_SOURCE
  /* A query not answered in time is given up: a modified F3 pressed later (the same bytes
   * as a reply) is not taken for one. */
  session_new();
  session_start();
  s_now += 3U;
  (void)run();
  type("\x1b[1;2R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0U);

  /* A reply already being received when the time runs out is still taken whole: its last
   * bytes are not a key. */
  session_new();
  session_start();
  type("\x1b[24;8");
  s_now += 2U;
  (void)run();
  type("0R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 80U);
  ASSERT_EQ(s_cli.input_len, 0);
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
  /* The terminal's reply is not user activity: an idle session is reset once, not again in
   * every period because each new session's query is answered. */
  {
    int answered = 0;

    session_new();
    cli_set_idle_timeout(&s_cli, 5U);
    cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION);
    session_start();
    type("\x1b[24;80R"
         "ab");
    out_clear();
    for (int i = 0; i < 4; i++) {
      s_now += 6U;
      (void)run();
      if (out_count("\x1b[6n") > answered) {
        type("\x1b[24;80R");
        answered++;
      }
    }
    ASSERT_EQ(out_count("Session restarted"), 1);

    /* Nor when a Telnet window size arrives before it: nobody typed, nothing is reset. */
    session_new();
    cli_set_idle_timeout(&s_cli, 5U);
    cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION);
    session_start();
    cli_set_terminal_width(&s_cli, 80U);
    type("\x1b[24;80R");
    out_clear();
    s_now += 6U;
    (void)run();
    ASSERT_EQ(out_count("Session restarted"), 0);
  }
#endif

#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
  /* An Esc typed during a lockout is discarded with the rest: the username typed after it
   * is taken whole (an open ESC would turn its 'O' into a key sequence). */
  session_new();
  (void)cli_add_user(&s_cli, "Oscar", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 30U);
  session_start();
  type("\x1b[24;50R"
       "x\rx\rx\rx\rx\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  type("\x1b");
  s_now += 31U;
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  type("Oscar\rpw\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_AUTHENTICATED);

  /* A width reply split across the lockout's end is still taken whole. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 30U);
  session_start();
  type("x\rx\rx\rx\rx\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  type("\x0c"); /* discarded: no new query */
  s_now += 29U;
  cli_restart_session(&s_cli);
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT); /* survives the new session, which asks */
  type("\x1b[24;");
  s_now += 1U; /* the lockout ends while the reply is being received */
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  type("45R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 45U);
  ASSERT_EQ(s_cli.input_len, 0);
#endif

#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
  /* A reply that arrives during a lockout (a new session asked) is still taken. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  session_start();
  type("\x1b[24;50R"
       "admin\rx\radmin\rx\radmin\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  cli_restart_session(&s_cli);
  (void)run();
  type("\x1b[24;30R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 30U);
#endif

  /* A width change while a line reaching the end of a row is shown draws it again on a
   * fresh row; a line within one row at both widths is left alone. */
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "echo", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  cli_set_terminal_width(&s_cli, 20U);
  session_start();
  type("echo abcdefghijklmnopqrstuvwxy");
  out_clear();
  cli_set_terminal_width(&s_cli, 40U);
  ASSERT_OUT("\r\n\x1b[J\rrtr> echo abcdefghijklmnopqrstuvwxy");
  type("\x15");
  out_clear();
  cli_set_terminal_width(&s_cli, 30U);
  ASSERT_EQ(s_out_len, 0U);
  TEST_END();
}

static void test_wrap_prompt_edges(void) {
  TEST_START("wrap_prompt_edges");

  /* The prompt takes the columns it shows: colours take none. */
  session_new();
  (void)cli_set_hostname(&s_cli, "\x1b[1;32mrtr\x1b[0m");
  cli_set_terminal_width(&s_cli, VT_WIDTH);
  out_clear();
  vt_reset();
  cli_start(&s_cli);
  (void)run();
  type("abcdefghijklmnopqrstuvwxyz0123\x01"
       "X");
  vt_update();
  ASSERT_ROW(0, "rtr> Xabcdefghijklmn");
  ASSERT_ROW(1, "opqrstuvwxyz0123");
  ASSERT_EQ(s_vt_row, 0);
  ASSERT_EQ(s_vt_col, 6);

  /* Every kind of escape sequence takes no column, and a tab runs to the next tab stop. */
  {
    static const struct {
      const char *hostname;
      cli_len_t columns; /* of the prompt: the hostname and "> " */
    } cases[] = {
        {"\x1b(Brtr", 5},                    /* character set: ESC, intermediate, final */
        {"\x1b#8rtr", 5},                    /* ESC # 8 */
        {"\x1bPq#0\x1b\\rtr", 5},            /* DCS, closed by ESC \ */
        {"\x1b_note\artr", 5},               /* APC, closed by BEL */
        {"\x1b]0;title\x1b\\rtr", 5},        /* OSC, closed by ESC \ */
        {"\x1b[1\x1b[0mrtr", 5},             /* CSI cut short by another ESC */
        {"\x1b[1\rrtr", 5},                  /* CSI cut short by a control character */
        {"\x1bOrtr", 5},                     /* SS3: the next character is still shown */
        {"r\tx", 11},                        /* tab from column 1 to 8 */
    };

    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
      session_new();
      ASSERT_EQ(cli_set_hostname(&s_cli, cases[k].hostname), CLI_OK);
      cli_set_terminal_width(&s_cli, VT_WIDTH);
      session_start();
      ASSERT_EQ(s_cli.prompt_len, cases[k].columns);
    }
  }

  /* '?' on a line that fills its row: the help starts below it, the '?' on the row it took. */
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "echo", cmd_echo, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  cli_set_terminal_width(&s_cli, VT_WIDTH);
  out_clear();
  vt_reset();
  cli_start(&s_cli);
  (void)run();
  type("echo aaaaaaaaaa?");
  vt_update();
  ASSERT_ROW(0, "rtr> echo aaaaaaaaaa");
  ASSERT_ROW(1, "?");
  ASSERT_ROW(2, "  <cr>");
  ASSERT_ROW(3, "rtr> echo aaaaaaaaaa");

#if CLI_ENABLE_AUTH
  /* A "Password: " prompt that fills its row leaves the cursor at the start of the next. */
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_terminal_width(&s_cli, 10U);
  session_start();
  type("admin\r");
  ASSERT_OUT("Password: \r\n");
#endif
  TEST_END();
}
#endif

static void test_async_partial_line_kept_apart(void) {
  TEST_START("async_partial_line_kept_apart");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "nop", cmd_nop, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  (void)cli_print(&s_cli, "[tick]"); /* outside any command, e.g. from a callback */
  type("nop\r");
  ASSERT_NOT_OUT("\r\n\r\n");
  ASSERT_OUT("[tick]nop\r\nrtr> ");

#if CLI_ENABLE_PRINT_TRANSPORT_CB
  s_lines[0] = '\0';
  cli_set_print_transport_cb(&s_cli, t_line);
  (void)cli_print(&s_cli, "[tick]");
  type("echo hi\r");
  ASSERT_STR_EQ(s_lines, "<[tick]><ARGS [hi]>");
#endif
  TEST_END();
}

#if CLI_ENABLE_HISTORY
static void test_history_lists_whole_entries(void) {
  /* Longest line that fits next to the 'history' command itself. */
  enum {
    ENTRY_LEN = (CLI_MAX_INPUT_LEN - 1 < CLI_HISTORY_BUF_SIZE - 9) ? CLI_MAX_INPUT_LEN - 1
                                                                   : CLI_HISTORY_BUF_SIZE - 9
  };
  static char entry[ENTRY_LEN + 2];

  TEST_START("history_lists_whole_entries");
  session_new();
  session_start();

  memset(entry, 'a', ENTRY_LEN);
  entry[0] = 'x';
  entry[1] = ' ';
  entry[ENTRY_LEN] = '\r';
  entry[ENTRY_LEN + 1] = '\0';
  type(entry);
  out_clear();
  type("history\r");
  entry[ENTRY_LEN] = '\0';
  ASSERT_OUT(entry); /* not cut at CLI_MAX_OUTPUT_BUF */
  TEST_END();
}
#endif

static void test_print_contracts(void) {
  TEST_START("print_contracts");
  session_new();
  session_start();

  ASSERT_EQ(cli_println(&s_cli, "abc"), 5); /* includes the \r\n */
  ASSERT_EQ(s_out_len, 5U);
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  s_lines[0] = '\0';
  cli_set_print_transport_cb(&s_cli, t_line);
  type("warn\r");
  ASSERT_STR_EQ(s_lines, "<partial><% bad thing>");
#endif
  TEST_END();
}

#if CLI_ENABLE_ALIASES
static void test_duplicate_of_submenu_rejected(void) {
  cli_cmd_handle_t leaf;

  TEST_START("duplicate_of_submenu_rejected");
  session_new();
  ASSERT_EQ(cli_add_command_duplicate(&s_cli, s_h_show, "sh2"), CLI_CMD_INVALID);
  leaf = cli_add_command(&s_cli, CLI_CMD_ROOT, "ping", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  ASSERT_TRUE(cli_add_command_duplicate(&s_cli, leaf, "pong") >= 0);
  session_start();
  type("pong\r");
  ASSERT_OUT("RAN:pong"); /* the duplicate's handler is called with its own name */
  TEST_END();
}
#endif

/* Round 9 regressions ------------------------------------------------------------------*/

/* Used by the clock-change tests below (periodic, lockout, idle, width query). */
#if CLI_ENABLE_PERIODIC_CALLBACK || CLI_ENABLE_IDLE_TIMEOUT ||                                      \
    ((CLI_ENABLE_AUTH || CLI_ENABLE_LINE_WRAP) && CLI_ENABLE_TIME_SOURCE)
static uint32_t s_now2; /* a second clock */

static uint32_t t_now2(void *ctx) {
  (void)ctx;
  return s_now2;
}
#endif

#if CLI_ENABLE_LINE_WRAP && CLI_ENABLE_TIME_SOURCE
static void test_time_source_change_keeps_width_query(void) {
  TEST_START("time_source_change_keeps_width_query");
  session_new();
  s_now = 1000U;
  session_start(); /* asks for the width */
  s_now2 = 5U;
  cli_set_time_source(&s_cli, t_now2, NULL);
  (void)run();
  /* Not given up: no time has passed, whatever the new clock reads. */
  type("\x1b[24;70R");
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 70U);
  ASSERT_EQ(s_cli.input_len, 0);
  TEST_END();
}
#endif

#if CLI_ENABLE_PERIODIC_CALLBACK
static int s_periodic_calls;

static int8_t periodic_count_cb(cli_struct_t *cli) {
  (void)cli;
  s_periodic_calls++;
  return CLI_OK;
}

static void test_time_source_change_keeps_periodic(void) {
  TEST_START("time_source_change_keeps_periodic");
  session_new();
  cli_set_periodic_cb(&s_cli, periodic_count_cb);
  cli_set_periodic_interval(&s_cli, 60U);
  session_start();
  s_periodic_calls = 0;

  s_now += 10U; /* 10 s of the 60 s period have passed */
  (void)run();
  s_now2 = 5U;
  cli_set_time_source(&s_cli, t_now2, NULL);
  (void)run();
  ASSERT_EQ(s_periodic_calls, 0); /* the new clock's reading is not "time passed" */
  s_now2 += 49U;
  (void)run();
  ASSERT_EQ(s_periodic_calls, 0);
  s_now2 += 1U; /* 60 s in all */
  (void)run();
  ASSERT_EQ(s_periodic_calls, 1);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
static void test_time_source_change_keeps_lockout(void) {
  TEST_START("time_source_change_keeps_lockout");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 300U);
  session_start();

  type("x\rx\rx\rx\rx\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  s_now += 10U;
  s_now2 = 5U;
  cli_set_time_source(&s_cli, t_now2, NULL);
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  s_now2 += 289U; /* 299 s in all */
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  s_now2 += 1U;
  (void)run();
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_USERNAME);
  TEST_END();
}
#endif

#if CLI_ENABLE_ALIASES
static void test_duplicate_sees_all_children(void) {
  cli_cmd_handle_t h;

  TEST_START("duplicate_sees_all_children");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "show2", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "running", cmd_name, CLI_PRIV_PRIVILEGED, CLI_MODE_ANY, "");
  ASSERT_EQ(cli_add_command_duplicate(&s_cli, h, "display"), CLI_CMD_INVALID);
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "iface", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, h, "mtu", cmd_name, CLI_PRIV_USER, CLI_MODE_CONFIG, "");
  ASSERT_EQ(cli_add_command_duplicate(&s_cli, h, "intf"), CLI_CMD_INVALID);
  TEST_END();
}
#endif

#if CLI_ENABLE_COMMAND_CONTEXT
/* Commands with a context (cli_add_command_ctx()): the context counts the runs. */
static int8_t cmd_ctx_count(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[], void *context) {
  int *runs = (int *)context;

  (void)argv;
  (*runs)++;
  cli_println(cli, "CTX:%s:%d:%d", cmd, (int)argc, *runs);
  return CLI_OK;
}

/* The context is the command's own handle: the command removes itself. */
static int8_t cmd_ctx_remove_self(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                  const char *argv[], void *context) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_remove_command(cli, *(const cli_cmd_handle_t *)context);
}

/* Commands with the same name under different parents each run with their own context. */
static void test_ctx_command_gets_its_context(void) {
  int rx_runs = 0;
  int tx_runs = 0;
  cli_cmd_handle_t rx;
  cli_cmd_handle_t tx;

  TEST_START("ctx_command_gets_its_context");
  session_new();
  rx = cli_add_command(&s_cli, CLI_CMD_ROOT, "ctxrx", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  tx = cli_add_command(&s_cli, CLI_CMD_ROOT, "ctxtx", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  ASSERT_TRUE(cli_add_command_ctx(&s_cli, rx, "count", cmd_ctx_count, &rx_runs, CLI_PRIV_USER,
                                  CLI_MODE_ANY, "Count rx") >= 0);
  ASSERT_TRUE(cli_add_command_ctx(&s_cli, tx, "count", cmd_ctx_count, &tx_runs, CLI_PRIV_USER,
                                  CLI_MODE_ANY, "Count tx") >= 0);
  session_start();

  type("ctxrx count\r");
  ASSERT_OUT("CTX:count:1:1");
  ASSERT_EQ(rx_runs, 1);
  ASSERT_EQ(tx_runs, 0);
  out_clear();
  type("ctxtx count\r");
  ASSERT_OUT("CTX:count:1:1");
  ASSERT_EQ(rx_runs, 1);
  ASSERT_EQ(tx_runs, 1);
  out_clear();
  ASSERT_EQ(cli_exec(&s_cli, "ctxrx count a b"), CLI_OK);
  ASSERT_OUT("CTX:count:3:2");
  ASSERT_EQ(rx_runs, 2);
  ASSERT_EQ(tx_runs, 1);
  TEST_END();
}

/* A command with a context handler runs and is offered like any other; without a handler
 * (and without subcommands) it is a container with nothing to run. */
static void test_ctx_command_is_runnable(void) {
  int runs = 0;

  TEST_START("ctx_command_is_runnable");
  session_new();
  (void)cli_add_command_ctx(&s_cli, CLI_CMD_ROOT, "ctxping", cmd_ctx_count, &runs,
                            CLI_PRIV_USER, CLI_MODE_ANY, "Ping");
  (void)cli_add_command_ctx(&s_cli, CLI_CMD_ROOT, "ctxnone", NULL, &runs, CLI_PRIV_USER,
                            CLI_MODE_ANY, "");
  session_start();

  type("ctxping ?");
  ASSERT_OUT("<cr>");
  type("\x15");
  out_clear();
  type("ctxping\r");
  ASSERT_OUT("CTX:ctxping:1:1");
  out_clear();
  type("ctxnone\r");
  ASSERT_NOT_OUT("CTX:");
  ASSERT_EQ(runs, 1);
  TEST_END();
}

/* The handler may remove its own command while it runs. */
static void test_ctx_command_removes_itself(void) {
  cli_cmd_handle_t self;

  TEST_START("ctx_command_removes_itself");
  session_new();
  self = cli_add_command_ctx(&s_cli, CLI_CMD_ROOT, "ctxself", cmd_ctx_remove_self, &self,
                             CLI_PRIV_USER, CLI_MODE_ANY, "");
  ASSERT_TRUE(self >= 0);
  session_start();

  ASSERT_EQ(cli_exec(&s_cli, "ctxself"), CLI_OK);
  ASSERT_TRUE(cli_exec(&s_cli, "ctxself") != CLI_OK); /* gone */
  TEST_END();
}

#if CLI_ENABLE_ALIASES
/* A duplicate runs the same handler with the same context. */
static void test_ctx_duplicate_keeps_context(void) {
  int runs = 0;
  cli_cmd_handle_t h;

  TEST_START("ctx_duplicate_keeps_context");
  session_new();
  h = cli_add_command_ctx(&s_cli, CLI_CMD_ROOT, "ctxping", cmd_ctx_count, &runs, CLI_PRIV_USER,
                          CLI_MODE_ANY, "Ping");
  ASSERT_TRUE(cli_add_command_duplicate(&s_cli, h, "ctxp2") >= 0);
  session_start();

  ASSERT_EQ(cli_exec(&s_cli, "ctxp2"), CLI_OK);
  ASSERT_OUT("CTX:ctxp2:1:1");
  ASSERT_EQ(cli_exec(&s_cli, "ctxping"), CLI_OK);
  ASSERT_EQ(runs, 2);
  TEST_END();
}
#endif
#endif /* CLI_ENABLE_COMMAND_CONTEXT */

static void test_error_after_callback_output(void) {
  TEST_START("error_after_callback_output");
  session_new();
  session_start();

  /* Default transport: a partial line, then the error on a line of its own. */
  (void)cli_print(&s_cli, "temp=42");
  ASSERT_EQ(cli_error(&s_cli, "abc"), 7); /* "% abc\r\n" */
  ASSERT_OUT("temp=42\r\n% abc\r\n");
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  s_lines[0] = '\0';
  cli_set_print_transport_cb(&s_cli, t_line);
  (void)cli_print(&s_cli, "temp=");
  (void)cli_print(&s_cli, "42");
  (void)cli_error(&s_cli, "sensor fault");
  ASSERT_STR_EQ(s_lines, "<temp=42><% sensor fault>");
#endif
  TEST_END();
}

/* Line endings in an error message are written as in command output (cli_println()): a '\n'
 * starts a new line, a '\r' is dropped; print_transport_cb receives the lines one by one. */
static void test_error_line_endings(void) {
  TEST_START("error_line_endings");
  session_new();
  session_start();

  (void)cli_error(&s_cli, "a\nb\r");
  ASSERT_OUT("% a\r\nb\r\n");
  ASSERT_NOT_OUT("\r\r");
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  s_lines[0] = '\0';
  cli_set_print_transport_cb(&s_cli, t_line);
  (void)cli_error(&s_cli, "x\ny");
  ASSERT_STR_EQ(s_lines, "<% x><y>");
  cli_set_print_transport_cb(&s_cli, NULL);
#endif
  TEST_END();
}

#if CLI_ENABLE_IDLE_TIMEOUT
static void test_idle_reset_message_placement(void) {
  TEST_START("idle_reset_message_placement");
  session_new();
  cli_set_idle_timeout(&s_cli, 5U);
  cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION);
  session_start();

  type("ab");
  out_clear();
  s_now += 5U;
  (void)run();
#if CLI_ENABLE_LINE_WRAP
  /* The new session asks for the terminal width before its prompt. */
  ASSERT_OUT("\r\n% Idle timeout. Session restarted.\r\n\x1b[999C\x1b[6n\rrtr> ");
#else
  ASSERT_OUT("\r\n% Idle timeout. Session restarted.\r\nrtr> ");
#endif
  ASSERT_NOT_OUT("\r\n\r\n");
  TEST_END();
}
#endif

#if CLI_ENABLE_TAB_COMPLETION
static void test_tab_inside_word_completes_word(void) {
  TEST_START("tab_inside_word_completes_word");
  session_new();
  session_start();

  type("ech");
  type("\x1b[D\x1b[D"); /* cursor between "e" and "ch" */
  type("\t");
  ASSERT_STR_EQ(s_cli.input, "echo ");
  ASSERT_EQ(s_cli.cursor, 5);

  type("\x15"); /* Ctrl-U: empty line */
  type("show vers extra");
  type("\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"); /* inside "vers" */
  type("\t");
  ASSERT_STR_EQ(s_cli.input, "show version  extra");
  TEST_END();
}
#endif

#if CLI_ENABLE_PIPE_FILTER
static void test_help_after_pipe(void) {
  TEST_START("help_after_pipe");
  session_new();
  session_start();

  type("show | ?"); /* 'show' has subcommands: the filter part is described */
  ASSERT_NOT_OUT("Unknown command");
  ASSERT_OUT("  grep ");
  ASSERT_OUT("  include ");
  ASSERT_OUT("  count ");
  type("\x15");
  out_clear();
  type("echo x | ex?");
  ASSERT_OUT("  exclude ");
  ASSERT_NOT_OUT("  grep ");
  type("\x15");
  out_clear();
  type("echo x | inc ?");
  ASSERT_OUT("  <pattern> ");
  type("\x15");
  out_clear();
  type("echo x | count ?");
  ASSERT_OUT("  <cr>");
  type("\x15");
  out_clear();
  type("echo x | foo ?");
  ASSERT_OUT("% Invalid filter");
  TEST_END();
}
#endif

#if CLI_ENABLE_PIPE_FILTER && CLI_ENABLE_TAB_COMPLETION
static void test_tab_after_pipe(void) {
  TEST_START("tab_after_pipe");
  session_new();
  session_start();

  type("echo x | inc\t");
  ASSERT_STR_EQ(s_cli.input, "echo x | include ");
  type("\x15");
  type("echo x | CO\t");
  ASSERT_STR_EQ(s_cli.input, "echo x | count ");
  type("\x15");
  out_clear();
  type("echo x |\t"); /* every keyword is listed */
  ASSERT_OUT("  begin ");
  ASSERT_OUT("  exclude ");
  type("\x15");
  type("echo x | include fo\t"); /* the pattern is free text: nothing is completed */
  ASSERT_STR_EQ(s_cli.input, "echo x | include fo");
  TEST_END();
}
#endif

/* Round 10 regressions -----------------------------------------------------------------*/

#if CLI_ENABLE_TAB_COMPLETION
static void test_tab_word_boundaries(void) {
  static char line[CLI_MAX_INPUT_LEN + 1];

  TEST_START("tab_word_boundaries");
  session_new();
  session_start();

#if CLI_ENABLE_PIPE_FILTER
  /* An unquoted '|' ends the word under the cursor. */
  type("sh|count");
  type("\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"); /* cursor after "sh" */
  type("\t");
  ASSERT_STR_EQ(s_cli.input, "show|count");
  type("\x05\x15");
#endif

  /* Inside an open quote there is no word to complete: the cursor stays. */
  type("echo \"abc def\"");
  type("\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"); /* cursor after "\"a" */
  cli_len_t before = s_cli.cursor;
  type("\t");
  ASSERT_EQ(s_cli.cursor, before);
  ASSERT_STR_EQ(s_cli.input, "echo \"abc def\"");
  type("\x05\x15");

  /* A completion that does not fit is not made at all. */
  memset(line, ' ', CLI_MAX_INPUT_LEN - 4);
  line[CLI_MAX_INPUT_LEN - 4] = 'e';
  line[CLI_MAX_INPUT_LEN - 3] = 'c'; /* one free character left; "echo " needs three */
  line[CLI_MAX_INPUT_LEN - 2] = '\0';
  type(line);
  out_clear();
  type("\t");
  ASSERT_STR_EQ(s_cli.input, line);
  ASSERT_EQ(out_count("\a"), 1);
  TEST_END();
}
#endif

static void test_help_mid_line_echo(void) {
  TEST_START("help_mid_line_echo");
  session_new();
  session_start();

  type("echo");
  type("\x1b[D\x1b[D"); /* cursor after "ec" */
  out_clear();
  type("?");
  ASSERT_OUT("ho?"); /* the rest of the line, then '?' after it */
  ASSERT_NOT_OUT("?o");
  ASSERT_EQ(s_cli.cursor, 2);
  ASSERT_STR_EQ(s_cli.input, "echo");
  TEST_END();
}

#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
static void test_lockout_clock_removed(void) {
  TEST_START("lockout_clock_removed");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);
  cli_set_auth_lockout_duration(&s_cli, 60U);
  session_start();

  type("x\rx\rx\rx\rx\rx\r");
  ASSERT_EQ(s_cli.auth_state, CLI_AUTH_LOCKOUT);
  cli_set_time_source(&s_cli, NULL, NULL);
  out_clear();
  ASSERT_EQ(type("a"), CLI_ERR_AUTH); /* the timed lockout could never end */
  ASSERT_OUT("Closing Session");
  ASSERT_NOT_OUT("Username:");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
static void test_time_source_change_keeps_idle(void) {
  TEST_START("time_source_change_keeps_idle");
  session_new();
  cli_set_idle_timeout(&s_cli, 10U);
  cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION);
  session_start();

  type("ab"); /* activity: the idle period starts */
  s_now += 9U;
  (void)run();
  s_now2 = 500U;
  cli_set_time_source(&s_cli, t_now2, NULL);
  out_clear();
  (void)run();
  ASSERT_NOT_OUT("Idle timeout");
  s_now2 += 1U; /* 10 s in all */
  (void)run();
  ASSERT_OUT("Idle timeout");
  TEST_END();
}
#endif

/* Round 12 regressions -----------------------------------------------------------------*/

#if CLI_ENABLE_ALIASES && CLI_ENABLE_TAB_COMPLETION
static void test_tab_keeps_exact_alias(void) {
  cli_cmd_handle_t h;

  TEST_START("tab_keeps_exact_alias");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "interface", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                      "if");
  ASSERT_EQ(cli_cmd_add_alias(&s_cli, h, "int"), CLI_OK);
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "internal", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  session_start();

  /* "int" is a complete keyword (the alias): Tab lists the candidates instead of widening
   * it to "inter", which would no longer name any command. */
  type("int\t");
  ASSERT_STR_EQ(s_cli.input, "int");
  ASSERT_OUT("interface");
  ASSERT_OUT("internal");
  out_clear();
  type("\r");
  ASSERT_OUT("RAN:interface");
  TEST_END();
}
#endif

static void test_exit_after_current_submenu_removed(void) {
  cli_cmd_handle_t net;

  TEST_START("exit_after_current_submenu_removed");
  session_new();
  net = cli_add_command(&s_cli, CLI_CMD_ROOT, "net", cmd_name, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  (void)cli_add_command(&s_cli, net, "ping", cmd_name, CLI_PRIV_USER, CLI_MODE_EXEC, "");
  session_start();

  type("net\r");
  ASSERT_EQ(s_cli.context, net);
  ASSERT_EQ(cli_remove_command(&s_cli, net), CLI_OK);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(s_cli.nav_depth, 0); /* the level of the removed submenu is gone */
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT); /* at the root: the first exit closes */
  TEST_END();
}

static void test_null_safety(void) {
  TEST_START("null_safety");
  session_new();

  ASSERT_EQ(cli_get_privilege(NULL), CLI_PRIV_USER);
  ASSERT_EQ(cli_get_mode(NULL), -1);
  ASSERT_EQ(cli_print(NULL, "x"), -1);
  cli_print_flush(NULL);
  cli_set_hostname(&s_cli, NULL);
  ASSERT_STR_EQ(s_cli.hostname, "");
  cli_set_banner(&s_cli, NULL);
  ASSERT_EQ(cli_add_user(&s_cli, NULL, "pw", 0), CLI_ERR);
  ASSERT_EQ(cli_add_user(&s_cli, "", "pw", 0), CLI_ERR);
  cli_init(NULL, "x", NULL, NULL, s_pool, TEST_POOL_SIZE);
  ASSERT_STR_EQ(cli_get_username(NULL), "");
#if CLI_ENABLE_COMMAND_LOG
  cli_set_command_log_cb(NULL, NULL);
#endif

  /* The built-in handlers are public: without a session they report an error. */
  {
    const char *argv[2] = {"help", "show"};
    ASSERT_EQ(cli_cmd_builtin_exit(NULL, "exit", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_quit(NULL, "quit", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_enable(NULL, "enable", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_disable(NULL, "disable", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_end(NULL, "end", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_configure(NULL, "configure", 1, argv), CLI_ERR);
#if CLI_ENABLE_HISTORY
    ASSERT_EQ(cli_cmd_builtin_history(NULL, "history", 1, argv), CLI_ERR);
#endif
    ASSERT_EQ(cli_cmd_builtin_help(NULL, "help", 2, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_clear_screen(NULL, "clear", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_usage(NULL, "usage", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_usage_commands(NULL, "commands", 1, argv), CLI_ERR);
    ASSERT_EQ(cli_cmd_builtin_usage_keys(NULL, "keys", 1, argv), CLI_ERR);
  }
  TEST_END();
}

/*=======================================================================================
 * Line Editing
 *=======================================================================================*/

/* A minimal terminal: the line the cursor is on, as the output since out_clear() draws it
 * over @p start (the line shown before, with the cursor at its end). Handles printable
 * characters, BS, CR, LF, ESC [ K / ESC [ 2J / ESC [ H; ignores BEL. */
static char s_screen[1024];
static int s_screen_col;

static void screen_render(const char *start) {
  int len = (int)strlen(start);

  memcpy(s_screen, start, (size_t)len + 1U);
  s_screen_col = len;
  for (size_t i = 0; i < s_out_len; i++) {
    char c = s_out[i];

    if (c == '\x1b' && i + 1 < s_out_len && s_out[i + 1] == '[') {
      size_t j = i + 2;
      while (j < s_out_len && !(s_out[j] >= 0x40 && s_out[j] <= 0x7E)) {
        j++;
      }
      if (j < s_out_len && s_out[j] == 'K') {
        len = s_screen_col;
      } else if (j < s_out_len && s_out[j] == 'J') {
        len = 0;
      } else if (j < s_out_len && s_out[j] == 'H') {
        s_screen_col = 0;
      }
      i = j;
    } else if (c == '\r') {
      s_screen_col = 0;
    } else if (c == '\n') {
      len = 0; /* a new, empty line */
    } else if (c == '\b') {
      if (s_screen_col > 0) {
        s_screen_col--;
      }
    } else if (c == '\a') {
      /* Bell. */
    } else if ((unsigned char)c >= 0x20 && s_screen_col < (int)sizeof(s_screen) - 1) {
      while (len < s_screen_col) {
        s_screen[len++] = ' ';
      }
      s_screen[s_screen_col++] = c;
      if (s_screen_col > len) {
        len = s_screen_col;
      }
    }
    s_screen[len] = '\0';
  }
  while (len > 0 && s_screen[len - 1] == ' ') {
    s_screen[--len] = '\0'; /* spaces that erased characters */
  }
}

/* The screen shows the prompt and the edited line, with the cursor where the editor has it. */
#define ASSERT_SCREEN(prompt, start)                                                               \
  do {                                                                                             \
    char want_[sizeof(s_screen)];                                                                  \
    size_t wl_;                                                                                    \
    screen_render(start);                                                                          \
    (void)snprintf(want_, sizeof(want_), "%s%s", (prompt), s_cli.input);                           \
    wl_ = strlen(want_);                                                                           \
    while (wl_ > 0U && want_[wl_ - 1U] == ' ') {                                                   \
      want_[--wl_] = '\0';                                                                         \
    }                                                                                              \
    ASSERT_STR_EQ(s_screen, want_);                                                                \
    ASSERT_EQ(s_screen_col, (int)strlen(prompt) + (int)s_cli.cursor);                              \
  } while (0)

static void test_line_editing_keys(void) {
  TEST_START("line_editing_keys");
  session_new();
  session_start();

  type("echo abc def");
  type("\x17"); /* Ctrl-W: the word before the cursor */
  ASSERT_STR_EQ(s_cli.input, "echo abc ");
  type("\x17"); /* the spaces before the cursor, then the word */
  ASSERT_STR_EQ(s_cli.input, "echo ");
  type("xy");
  type("\x01"); /* Ctrl-A */
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x06\x06\x06\x06\x06"); /* Ctrl-F x5 */
  ASSERT_EQ(s_cli.cursor, 5);
  type("\x0b"); /* Ctrl-K */
  ASSERT_STR_EQ(s_cli.input, "echo ");
  type("12345");
  type("\x1b[H");
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x1b[F");
  ASSERT_EQ(s_cli.cursor, 10);
  type("\x1b[1~");
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x1b[4~");
  ASSERT_EQ(s_cli.cursor, 10);
  type("\x1b[7~");
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x1b[8~");
  ASSERT_EQ(s_cli.cursor, 10);
  type("\x1bOH");
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x1bOF");
  ASSERT_EQ(s_cli.cursor, 10);
  type("\x1b[D\x1b[3~"); /* Left, Delete */
  ASSERT_STR_EQ(s_cli.input, "echo 1234");
  type("\x08"); /* Backspace sent as BS */
  ASSERT_STR_EQ(s_cli.input, "echo 123");
  type("\x02\x04"); /* Ctrl-B, Ctrl-D: the character under the cursor */
  ASSERT_STR_EQ(s_cli.input, "echo 12");
  ASSERT_EQ(s_cli.cursor, 7);
  type("\x1b[1;5D"); /* Ctrl-Left: the modifier is ignored, the cursor moves left */
  ASSERT_EQ(s_cli.cursor, 6);
  type("\x01\x02\x1b[D"); /* nothing left of position 0 */
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x05\x06\x1b[C"); /* nothing right of the end */
  ASSERT_EQ(s_cli.cursor, 7);
  ASSERT_SCREEN("rtr> ", "rtr> ");

  out_clear();
  type("\r");
  ASSERT_OUT("ARGS [12]");
  TEST_END();
}

static void test_line_editing_mid_line(void) {
  TEST_START("line_editing_mid_line");
  session_new();
  session_start();

  /* Edits in the middle of the line keep the screen in step with the line. */
  type("echo one two three");
  type("\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D"); /* before "three" */
  type("\x17");                            /* deletes "two " */
  ASSERT_STR_EQ(s_cli.input, "echo one three");
  ASSERT_EQ(s_cli.cursor, 9);
  ASSERT_SCREEN("rtr> ", "rtr> ");
  type("X");
  ASSERT_STR_EQ(s_cli.input, "echo one Xthree");
  ASSERT_SCREEN("rtr> ", "rtr> ");
  type("\x0b"); /* Ctrl-K */
  ASSERT_STR_EQ(s_cli.input, "echo one X");
  type("\x01\x1b[3~\x1b[3~"); /* Delete at the start */
  ASSERT_STR_EQ(s_cli.input, "ho one X");
  type("\x0c"); /* Ctrl-L redraws the line */
  ASSERT_SCREEN("rtr> ", "rtr> ");
  ASSERT_EQ(s_cli.cursor, 0);
  TEST_END();
}

static void test_line_editing_word_keys(void) {
  TEST_START("line_editing_word_keys");
  session_new();
  session_start();

  /* Esc B / Esc F: word left / right, across spaces; either case. */
  type("echo one  two three");
  type("\033b");
  ASSERT_EQ(s_cli.cursor, 14);
  type("\033B\033b");
  ASSERT_EQ(s_cli.cursor, 5);
  type("\033f");
  ASSERT_EQ(s_cli.cursor, 8);
  type("\033F");
  ASSERT_EQ(s_cli.cursor, 13);

  /* Esc C: the character at the cursor; Esc U / Esc L: to the end of the word. */
  type("\033C\033c");
  ASSERT_STR_EQ(s_cli.input, "echo one  two Three");
  ASSERT_EQ(s_cli.cursor, 15);
  type("\033u");
  ASSERT_STR_EQ(s_cli.input, "echo one  two THREE");
  ASSERT_EQ(s_cli.cursor, 19);
  type("\033c"); /* nothing at the end */
  ASSERT_EQ(s_cli.cursor, 19);
  type("\033b\033L");
  ASSERT_STR_EQ(s_cli.input, "echo one  two three");
  ASSERT_EQ(s_cli.cursor, 19);
  ASSERT_SCREEN("rtr> ", "rtr> ");

  /* Esc D: to the end of the word, from the middle of the line. */
  type("\x01\033f\033d");
  ASSERT_STR_EQ(s_cli.input, "echo  two three");
  ASSERT_EQ(s_cli.cursor, 4);
  type("\x05\033D"); /* nothing at the end */
  ASSERT_STR_EQ(s_cli.input, "echo  two three");
  ASSERT_SCREEN("rtr> ", "rtr> ");

  /* Ctrl-U: from the cursor to the start of the line. */
  type("\033b\033b\x15");
  ASSERT_STR_EQ(s_cli.input, "two three");
  ASSERT_EQ(s_cli.cursor, 0);
  type("\x15"); /* nothing before the cursor */
  ASSERT_STR_EQ(s_cli.input, "two three");
  ASSERT_SCREEN("rtr> ", "rtr> ");

  /* Other keys after Esc are typed as before. */
  type("\033x");
  ASSERT_STR_EQ(s_cli.input, "xtwo three");

  out_clear();
  type("\001echo \r");
  ASSERT_OUT("ARGS [xtwo] [three]");
  TEST_END();
}

static void test_line_editing_swap_quote_keys(void) {
  TEST_START("line_editing_swap_quote_keys");
  session_new();
  session_start();

  /* Ctrl-T: the characters before and at the cursor, or the last two at the end; the cursor
   * moves past them. */
  type("echo abcd\x02\x02\x14");
  ASSERT_STR_EQ(s_cli.input, "echo acbd");
  ASSERT_EQ(s_cli.cursor, 8);
  type("\x05\x14");
  ASSERT_STR_EQ(s_cli.input, "echo acdb");
  ASSERT_EQ(s_cli.cursor, 9);
  ASSERT_SCREEN("rtr> ", "rtr> ");
  type("\x01\x14"); /* nothing before the cursor */
  ASSERT_STR_EQ(s_cli.input, "echo acdb");
  ASSERT_EQ(s_cli.cursor, 0);

  /* Ctrl-X: as Ctrl-U. */
  type("\x06\x06\x06\x06\x06\x18");
  ASSERT_STR_EQ(s_cli.input, "acdb");
  ASSERT_EQ(s_cli.cursor, 0);
  ASSERT_SCREEN("rtr> ", "rtr> ");

  /* Ctrl-V and Esc Q: a '?' is typed instead of showing help. */
  out_clear();
  type("echo \x05 x\x16?y\033Q?\033q z");
  ASSERT_STR_EQ(s_cli.input, "echo acdb x?y? z");
  ASSERT_SCREEN("rtr> ", "rtr> ");

  /* Any other key after them acts as usual. */
  out_clear();
  type("\x16\x1b[D");
  ASSERT_EQ(s_cli.cursor, 15);
  type("\x16\x02\x16\x04");
  ASSERT_STR_EQ(s_cli.input, "echo acdb x?y?z");
  ASSERT_EQ(s_cli.cursor, 14);
  ASSERT_SCREEN("rtr> ", "rtr> echo acdb x?y? z");

  /* Ctrl-R: the line again on a new row, the cursor where it was. */
  out_clear();
  type("\x12");
  ASSERT(strncmp(s_out, "\r\n", 2) == 0);
  ASSERT_SCREEN("rtr> ", "");
  ASSERT_EQ(s_cli.cursor, 14);

  out_clear();
  type("\r");
  ASSERT_OUT("ARGS [acdb] [x?y?z]");
  TEST_END();
}

#if CLI_ENABLE_HISTORY
static void test_history_keys(void) {
  TEST_START("history_keys");
  session_new();
  session_start();

  type("echo first\r");
  type("echo second\r");
  out_clear();
  type("draft");
  type("\x10"); /* Ctrl-P */
  ASSERT_STR_EQ(s_cli.input, "echo second");
  type("\x10");
  ASSERT_STR_EQ(s_cli.input, "echo first");
  out_clear();
  type("\x10"); /* the oldest entry: bell */
  ASSERT_OUT("\a");
  ASSERT_STR_EQ(s_cli.input, "echo first");
  type("\x0e"); /* Ctrl-N */
  ASSERT_STR_EQ(s_cli.input, "echo second");
  type("\x1b[B"); /* Down: back to the line being typed */
#if CLI_HISTORY_RESTORE_PREBROWSE_LINE
  ASSERT_STR_EQ(s_cli.input, "draft");
#else
  ASSERT_STR_EQ(s_cli.input, "");
#endif
  out_clear();
  type("\x0e"); /* already at the tip: bell, line unchanged */
  ASSERT_OUT("\a");
  out_clear();
  type("\x10\x1bOB"); /* SS3 Down */
  ASSERT_SCREEN("rtr> ", (CLI_HISTORY_RESTORE_PREBROWSE_LINE ? "rtr> draft" : "rtr> "));
  TEST_END();
}
#endif

static void test_escape_sequences(void) {
  TEST_START("escape_sequences");
  session_new();
  session_start();

  type("ab");
  type("\x1bx"); /* Alt-x: the ESC is dropped, x is typed */
  ASSERT_STR_EQ(s_cli.input, "abx");
  type("\x1b\x1b[D"); /* a repeated ESC starts over */
  ASSERT_EQ(s_cli.cursor, 2);
  type("\x1b[\x1b[D"); /* ESC inside a sequence starts a new one */
  ASSERT_EQ(s_cli.cursor, 1);
  type("\x1b[?25h");  /* private sequence: ignored */
  type("\x1b[200~");  /* bracketed paste marker: ignored */
  type("\x1b[ q");    /* intermediate byte: ignored */
  type("\x1bO5");     /* malformed SS3: the byte is dropped */
  ASSERT_STR_EQ(s_cli.input, "abx");
  ASSERT_EQ(s_cli.cursor, 1);
  type("\x1bO\x05"); /* control byte after ESC O: processed (Ctrl-E) */
  ASSERT_EQ(s_cli.cursor, 3);
  ASSERT_STR_EQ(s_cli.input, "abx");
  type("\x1b[\x01"); /* control byte inside CSI: the sequence ends, Ctrl-A acts */
  ASSERT_EQ(s_cli.cursor, 0);
  out_clear();
  type("\005\025echo z\033[\r"); /* Enter inside a sequence submits the line */
  ASSERT_OUT("ARGS [z]");
  TEST_END();
}

#if CLI_ENABLE_AUTH
static void test_login_line_editing(void) {
  TEST_START("login_line_editing");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  session_start();

  /* Username: echoed, Backspace and Ctrl-U erase what was typed. */
  type("adx\x7f");
  ASSERT_STR_EQ(s_cli.input, "ad");
  type("\x15");
  ASSERT_STR_EQ(s_cli.input, "");
  ASSERT_SCREEN("Username: ", "Username: ");
  type("\033b\x1a"); /* Esc B and Ctrl-Z: neither is typed */
  ASSERT_STR_EQ(s_cli.input, "");
  type("ab\x18"); /* Ctrl-X as Ctrl-U */
  ASSERT_STR_EQ(s_cli.input, "");
  type("\033q?\x16?\x14\x12"); /* Esc Q, Ctrl-V, Ctrl-T, Ctrl-R: no keys here; '?' typed */
  ASSERT_STR_EQ(s_cli.input, "??");
  ASSERT_SCREEN("Username: ", "Username: ");
  type("\x15");
  type("admjn\x08\x08in\r");
  /* Password: nothing is echoed, not even the erasing. */
  out_clear();
  type("zz\x7f\x7fpq\x0b");
  ASSERT_STR_EQ(s_out, "");
  ASSERT_STR_EQ(s_cli.input, "");
  type("pw\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  TEST_END();
}
#endif

/*=======================================================================================
 * Session Hooks and Policies
 *=======================================================================================*/

static int s_exit_hook_calls;
static int8_t s_exit_hook_rc;

static int8_t exit_hook(cli_struct_t *cli) {
  (void)cli;
  s_exit_hook_calls++;
  return s_exit_hook_rc;
}

static void test_exit_root_policies(void) {
  TEST_START("exit_root_policies");
  session_new();
  cli_set_exit_root_policy(&s_cli, CLI_EXIT_ROOT_POLICY_IGNORE);
  session_start();

  ASSERT_EQ(type("exit\r"), CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);

  type("echo keep\r");
  cli_set_exit_root_policy(&s_cli, CLI_EXIT_ROOT_POLICY_RESET_SESSION);
#if CLI_ENABLE_BANNER
  ASSERT_EQ(cli_set_banner(&s_cli, "WELCOME"), CLI_OK);
#endif
  out_clear();
  ASSERT_EQ(type("exit\r"), CLI_OK);
#if CLI_ENABLE_BANNER
  ASSERT_OUT("WELCOME");
#endif
  ASSERT_OUT("rtr> ");
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
#if CLI_ENABLE_HISTORY
  ASSERT_EQ(s_cli.history_count, 0); /* a fresh logical session */
#endif

  cli_set_exit_root_policy(&s_cli, CLI_EXIT_ROOT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  TEST_END();
}

static void test_exit_hook(void) {
  TEST_START("exit_hook");
  session_new();
  cli_set_exit_cb(&s_cli, exit_hook);
  session_start();
  s_exit_hook_calls = 0;

  /* A hook that refuses keeps the session where it is, in a submenu too. */
  s_exit_hook_rc = CLI_ERR;
  type("calc\r");
  ASSERT_EQ(s_cli.nav_depth, 1);
  ASSERT_EQ(type("exit\r"), CLI_OK);
  ASSERT_EQ(s_cli.nav_depth, 1);
  ASSERT_EQ(s_exit_hook_calls, 1);

  s_exit_hook_rc = CLI_OK;
  type("exit\r");
  ASSERT_EQ(s_cli.nav_depth, 0);
  ASSERT_EQ(type("exit\r"), CLI_ERR_QUIT);
  ASSERT_EQ(s_exit_hook_calls, 3);
  TEST_END();
}

static int s_mode_cb_calls;
static cli_mode_t s_mode_cb_mode;
static cli_priv_t s_mode_cb_priv;

static void mode_cb(cli_struct_t *cli, cli_mode_t mode, cli_priv_t priv) {
  (void)cli;
  s_mode_cb_calls++;
  s_mode_cb_mode = mode;
  s_mode_cb_priv = priv;
}

static void test_mode_change_callback(void) {
  TEST_START("mode_change_callback");
  session_new();
  cli_set_mode_change_cb(&s_cli, mode_cb);
  session_start();
  s_mode_cb_calls = 0;

  type("enable\r");
  ASSERT_EQ(s_mode_cb_mode, CLI_MODE_ENABLE);
  ASSERT_EQ(s_mode_cb_priv, CLI_PRIV_PRIVILEGED);
  type("configure\r");
  ASSERT_EQ(s_mode_cb_mode, CLI_MODE_CONFIG);
  int calls = s_mode_cb_calls;
  type("exit\r");
  ASSERT_EQ(s_mode_cb_calls, calls + 1);
  ASSERT_EQ(s_mode_cb_mode, CLI_MODE_ENABLE);
  type("disable\r");
  ASSERT_EQ(s_mode_cb_mode, CLI_MODE_EXEC);
  ASSERT_EQ(s_mode_cb_priv, CLI_PRIV_USER);
  TEST_END();
}

static int8_t cmd_release(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_done(cli); /* a shutdown command releasing its own session */
  return CLI_OK;
}

static void test_session_accessors(void) {
  int data = 7;

  TEST_START("session_accessors");
  session_new();

  ASSERT_TRUE(cli_get_userdata(&s_cli) == NULL);
  cli_set_userdata(&s_cli, &data);
  ASSERT_TRUE(cli_get_userdata(&s_cli) == &data);
  ASSERT_TRUE(cli_get_userdata(NULL) == NULL);
  ASSERT_EQ(cli_get_transport_kind(NULL), CLI_TRANSPORT_UNKNOWN);
  ASSERT_EQ(cli_get_transport_kind(&s_cli), s_cli.transport.kind);

  /* cli_done() leaves a stopped session behind. */
  session_start();
  cli_done(&s_cli);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  ASSERT_TRUE(cli_get_userdata(&s_cli) == NULL);
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR);
  cli_done(NULL);

  /* Released by one of its own commands: the session ends there, nothing more runs. */
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "release", cmd_release, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();
  ASSERT_TRUE(type("release\recho after\r") != CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  ASSERT_NOT_OUT("ARGS [after]");
  TEST_END();
}

static bool s_available_fails;
static bool s_read_fails;

static cli_transport_ret_t t_available_err(void *ctx) {
  return s_available_fails ? -1 : t_available(ctx);
}

static cli_transport_ret_t t_read_err(void *ctx) {
  return s_read_fails ? -1 : t_read(ctx);
}

static void test_transport_read_errors(void) {
  TEST_START("transport_read_errors");
  session_new();
  s_cli.transport.available = t_available_err;
  s_cli.transport.read = t_read_err;
  s_available_fails = false;
  s_read_fails = false;
  session_start();

  /* A failing available() or read() ends the session with CLI_ERR. */
  s_available_fails = true;
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  s_available_fails = false;

  cli_start(&s_cli);
  (void)run();
  s_read_fails = true;
  ASSERT_EQ(type("x"), CLI_ERR);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  s_read_fails = false;
  TEST_END();
}

#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
static int8_t periodic_fails(cli_struct_t *cli) {
  (void)cli;
  return CLI_ERR_QUIT;
}

static void test_periodic_callback_ends_session(void) {
  TEST_START("periodic_callback_ends_session");
  session_new();
  cli_set_periodic_cb(&s_cli, periodic_fails);
  cli_set_periodic_interval(&s_cli, 5U);
  session_start();

  s_now += 5U;
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR_QUIT); /* its result is the engine's */
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}
#endif

static char s_print_cb_text[64];
static cli_print_kind_enum_t s_print_cb_kind;

static void capture_print(cli_struct_t *cli, const char *text, cli_print_kind_enum_t kind) {
  (void)cli;
  (void)snprintf(s_print_cb_text, sizeof(s_print_cb_text), "%s", text);
  s_print_cb_kind = kind;
}

static void test_print_callback(void) {
  TEST_START("print_callback");
  session_new();
  session_start();
  cli_set_print_cb(&s_cli, capture_print);

  /* The formatted text, with the function it came from; nothing reaches the transport. */
  ASSERT_EQ(cli_print(&s_cli, "a=%d", 1), 3);
  ASSERT_STR_EQ(s_print_cb_text, "a=1");
  ASSERT_EQ(s_print_cb_kind, CLI_PRINT_KIND_PRINT);
  ASSERT_EQ(cli_println(&s_cli, "b"), 3);
  ASSERT_EQ(s_print_cb_kind, CLI_PRINT_KIND_PRINTLN);
  ASSERT_EQ(cli_error(&s_cli, "c"), 5);
  ASSERT_STR_EQ(s_print_cb_text, "c");
  ASSERT_EQ(s_print_cb_kind, CLI_PRINT_KIND_ERROR);
  ASSERT_STR_EQ(s_out, "");
  cli_set_print_cb(&s_cli, NULL);
  ASSERT_EQ(cli_println(&s_cli, "d"), 3);
  ASSERT_OUT("d\r\n");
  TEST_END();
}

static void test_clear_command(void) {
  TEST_START("clear_command");
  session_new();
  session_start();

  type("clear\r");
  ASSERT_OUT("\x1b[2J");
  out_clear();
  cli_set_ansi_supported(&s_cli, false);
  type("clear\r");
  ASSERT_NOT_OUT("\x1b");
  ASSERT_OUT("Clear not supported");
  TEST_END();
}

#if CLI_ENABLE_PIPE_FILTER
static void test_begin_and_count_filters(void) {
  TEST_START("begin_and_count_filters");
  session_new();
  session_start();

  type("usage keys | begin Ctrl-U\r");
  ASSERT_NOT_OUT("Ctrl-B/F");
  ASSERT_OUT("Ctrl-U/X delete to line start");
  ASSERT_OUT("Ctrl-W   delete prev word"); /* every line after the first match */
  out_clear();
  type("usage keys | begin nothing-like-this\r");
  ASSERT_NOT_OUT("Ctrl");

  out_clear();
  type("usage keys | count x\r");
  ASSERT_OUT("% The count filter takes no pattern.");
  ASSERT_NOT_OUT("Ctrl");
  out_clear();
  type("usage keys | include \"a\" b\r");
  ASSERT_OUT("% Invalid filter pattern.");
  out_clear();
  type("usage keys | include \"\"\r");
  ASSERT_OUT("% Invalid filter pattern.");
  out_clear();
  type("usage keys | include Ctrl-K \t \r"); /* trailing blanks are not part of the pattern */
  ASSERT_OUT("Ctrl-K   delete to EOL");

  /* A line longer than the line buffer reaches the filter in pieces: it is still one line,
   * and a match in its first piece decides the rest of it. */
  out_clear();
  type("wideline | count\r");
  ASSERT_OUT("Count: 2");
  out_clear();
  type("wideline | include HEAD\r");
  ASSERT_OUT("HEADyyy");
  ASSERT_OUT("yyyTAIL");
  ASSERT_NOT_OUT("short");
  out_clear();
  type("wideline | exclude HEAD\r");
  ASSERT_NOT_OUT("HEADyyy");
  ASSERT_NOT_OUT("yyyTAIL");
  ASSERT_OUT("short");
  TEST_END();
}
#endif

#if CLI_ENABLE_TIMMING_STATS
static uint32_t s_micros;

static uint32_t t_micros(void *ctx) {
  (void)ctx;
  s_micros += 10U; /* every reading 10 us later */
  return s_micros;
}

static uint32_t t_micros_far(void *ctx) {
  (void)ctx;
  return 5000000U; /* another clock, far from the first */
}

static int8_t cmd_clock_on(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                           const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_micros_source(cli, t_micros_far, NULL);
  return CLI_OK;
}

static void test_tick_stats(void) {
  cli_tick_stats_struct_t st;

  TEST_START("tick_stats");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "clockon", cmd_clock_on, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* No clock: nothing is measured. */
  cli_tick_stats_get(&s_cli, &st);
  ASSERT_EQ(st.count, 0U);

  /* A clock installed during a tick: that tick has no start time, it is not measured. */
  type("clockon\r");
  cli_tick_stats_get(&s_cli, &st);
  ASSERT_EQ(st.max_us, 0U);

  /* A clock replaced during a tick: the two readings are from different clocks. */
  cli_set_micros_source(&s_cli, t_micros, NULL);
  cli_tick_stats_reset(&s_cli);
  type("clockon\r");
  cli_tick_stats_get(&s_cli, &st);
  ASSERT_TRUE(st.max_us < 1000U);

  cli_set_micros_source(&s_cli, t_micros, NULL);
  cli_tick_stats_reset(&s_cli);
  s_micros = 0U;
  (void)cli_session_engine(&s_cli);
  (void)cli_session_engine(&s_cli);
  cli_tick_stats_get(&s_cli, &st);
  ASSERT_EQ(st.count, 2U);
  ASSERT_EQ(st.min_us, 10U);
  ASSERT_EQ(st.max_us, 10U);
  ASSERT_EQ(st.avg_us, 10U);
  cli_tick_stats_get(NULL, &st);
  ASSERT_EQ(st.count, 0U);

  /* cli_done() reports the statistics before releasing the session. */
  out_clear();
  cli_set_micros_source(&s_cli, t_micros, NULL);
  (void)cli_session_engine(&s_cli);
  cli_done(&s_cli);
  ASSERT_OUT("--- Tick Timing Stats ---");
  TEST_END();
}
#endif

/*=======================================================================================
 * Abbreviations, Inline Help and Limits
 *=======================================================================================*/

static void test_abbreviated_commands(void) {
  TEST_START("abbreviated_commands");
  session_new();
  session_start();

  type("ech hi\r"); /* a unique prefix runs the command */
  ASSERT_OUT("ARGS [hi]");
  out_clear();
  type("show ver\r");
  ASSERT_OUT("RAN:version");
  out_clear();
  type("al\r"); /* alpha, alpine */
  ASSERT_OUT("% Ambiguous command: al");
  ASSERT_NOT_OUT("RAN:");
  ASSERT_EQ(cli_exec(&s_cli, "al"), CLI_ERR_AMBIG);
  out_clear();
  type("show\r"); /* a container without a handler */
  ASSERT_OUT("% Incomplete command.");
  out_clear();
  type("usage\r"); /* a container with a handler runs it */
  ASSERT_OUT("Usage information.");
  type("exit\r");
#if CLI_ENABLE_COMMAND_HELP
  out_clear();
  type("help al\r");
  ASSERT_OUT("% Ambiguous command.");
#endif
#if CLI_ENABLE_HISTORY
  session_new();
  session_start();
  ASSERT_EQ(cli_exec(&s_cli, "history"), CLI_OK); /* not typed: nothing recorded */
  ASSERT_OUT("History is empty.");
#endif
  TEST_END();
}

#if CLI_ENABLE_TAB_COMPLETION
static void test_tab_lists_candidates(void) {
  TEST_START("tab_lists_candidates");
  session_new();
  session_start();

  /* "a": alpha, alpine, ask share only the typed letter: Tab lists them, the line stays. */
  type("a\t");
  ASSERT_OUT("alpha");
  ASSERT_OUT("alpine");
  ASSERT_OUT("ask");
  ASSERT_STR_EQ(s_cli.input, "a");
  ASSERT_OUT("rtr> a"); /* the line is drawn again below the list */
  TEST_END();
}
#endif

static int8_t cmd_returns_one(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                              const char *argv[]) {
  (void)cli;
  (void)cmd;
  (void)argc;
  (void)argv;
  return 1; /* outside the handler contract; it is CLI_EXEC_REPLAY_INPUT's value */
}

static void test_handler_result_one_keeps_prompt(void) {
  TEST_START("handler_result_one_keeps_prompt");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "one", cmd_returns_one, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  /* No history entry is being recalled, so the next prompt is shown as usual. */
  ASSERT_EQ(type("one\r"), CLI_OK);
  ASSERT_OUT("rtr> ");
  ASSERT_STR_EQ(s_cli.input, "");
  TEST_END();
}

#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
static int8_t cmd_nested_recall(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  return cli_exec(cli, "history 1");
}

static void test_history_index_recall(void) {
  TEST_START("history_index_recall");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "recall", cmd_nested_recall, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  session_start();

  type("echo one\r");
  type("echo two\r");
  out_clear();
  type("history 1\r"); /* the oldest entry, loaded for editing */
  ASSERT_STR_EQ(s_cli.input, "echo one");
  ASSERT_EQ(s_cli.cursor, 8);
  ASSERT_OUT("rtr> echo one");
  ASSERT_EQ(s_cli.history_count, 2); /* 'history N' itself is not recorded */
  out_clear();
  type("\r");
  ASSERT_OUT("ARGS [one]");

  /* Invalid indexes. */
  out_clear();
  type("history 0\r");
  ASSERT_OUT("% Invalid history index.");
  out_clear();
  type("history 99\r");
  ASSERT_OUT("% Invalid history index.");
  out_clear();
  type("history x\r");
  ASSERT_OUT("% Invalid history index.");
  out_clear();
  type("history 1 2\r");
  ASSERT_OUT("% Invalid history index.");
  ASSERT_STR_EQ(s_cli.input, "");

  /* From cli_exec() outside any command: loaded when the editor is free, else dropped.
   * Either way the request succeeded (CLI_EXEC_REPLAY_INPUT is internal). */
  ASSERT_EQ(cli_exec(&s_cli, "history 2"), CLI_OK);
  ASSERT_STR_EQ(s_cli.input, "echo two");
  type("\x15" "abc");
  ASSERT_EQ(cli_exec(&s_cli, "history 2"), CLI_OK);
  ASSERT_STR_EQ(s_cli.input, "abc");

  /* From inside another command: discarded, the editor stays free. */
  type("\x15");
  out_clear();
  ASSERT_EQ(type("recall\r"), CLI_OK);
  ASSERT_STR_EQ(s_cli.input, "");
  ASSERT_OUT("rtr> ");
  TEST_END();
}
#endif

static void test_submenu_hides_shadowed_root_command(void) {
  TEST_START("submenu_hides_shadowed_root_command");
  session_new();
  /* "ar" is a top-level command, so not reached in calc: "ar" abbreviates "arith" there. */
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "ar", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "AR");
  session_start();

  type("calc\r");
  out_clear();
  type("?");
  ASSERT_OUT("arith");
  ASSERT_NOT_OUT("  ar ");
  type("\x15" "ar\r");
  ASSERT_NOT_OUT("RAN:ar");
  ASSERT_EQ(s_cli.nav_depth, 2);
  TEST_END();
}

/* Built-ins (CLI_CMD_BUILTIN) and top-level commands (CLI_CMD_ROOT) ---------------------*/

/** The in-use command named @p name, or CLI_CMD_INVALID. */
static cli_cmd_handle_t find_cmd(const char *name) {
  cli_cmd_handle_t found = CLI_CMD_INVALID;

  for (int i = 0; i < TEST_POOL_SIZE && found == CLI_CMD_INVALID; i++) {
    if ((s_pool[i].flags & CLI_CMD_FLAG_IN_USE) != 0U && strcmp(s_pool[i].name, name) == 0) {
      found = (cli_cmd_handle_t)i;
    }
  }
  return found;
}

static void test_builtin_registration(void) {
  TEST_START("builtin_registration");
  session_new();

  ASSERT_EQ(s_pool[find_cmd("exit")].parent, CLI_CMD_BUILTIN);
  ASSERT_EQ(s_pool[find_cmd("end")].parent, CLI_CMD_BUILTIN);
  ASSERT_EQ(s_pool[find_cmd("help")].parent, CLI_CMD_BUILTIN);
  ASSERT_EQ(s_pool[find_cmd("usage")].parent, CLI_CMD_BUILTIN);
#if CLI_ENABLE_HISTORY
  ASSERT_EQ(s_pool[find_cmd("history")].parent, CLI_CMD_BUILTIN);
#endif
  if (s_cli.ansi_supported) {
    ASSERT_EQ(s_pool[find_cmd("clear")].parent, CLI_CMD_BUILTIN);
  }
  ASSERT_EQ(s_pool[find_cmd("quit")].parent, CLI_CMD_ROOT);
  ASSERT_EQ(s_pool[find_cmd("logout")].parent, CLI_CMD_ROOT);
  ASSERT_TRUE(s_pool[find_cmd("logout")].callback == cli_cmd_builtin_quit);
  ASSERT_EQ(s_pool[find_cmd("enable")].parent, CLI_CMD_ROOT);
  ASSERT_EQ(s_pool[find_cmd("disable")].parent, CLI_CMD_ROOT);
  ASSERT_EQ(s_pool[find_cmd("configure")].parent, CLI_CMD_ROOT);

  /* The top level and the built-ins share keywords; a submenu may take a built-in's. */
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "help", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                            ""),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_BUILTIN, "echo", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_BUILTIN, "exit", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_EQ(cli_add_command(&s_cli, (cli_cmd_handle_t)-4, "zzz", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
  ASSERT_TRUE(cli_add_command(&s_cli, s_h_calc, "help", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                              "") != CLI_CMD_INVALID);
  TEST_END();
}

static void test_top_level_unchanged(void) {
  const char *exit_at;
  const char *quit_at;
  const char *echo_at;

  TEST_START("top_level_unchanged");
  session_new();
  session_start();

  /* One list in registration order: the built-ins, then the test commands. */
  type("help\r");
  exit_at = listed_at("exit");
  quit_at = listed_at("quit");
  echo_at = listed_at("echo");
  ASSERT_TRUE(exit_at != NULL && quit_at != NULL && echo_at != NULL);
  ASSERT_TRUE(exit_at < quit_at && quit_at < echo_at);

  /* Abbreviations across both, as before. */
  out_clear();
  type("e\r");
  ASSERT_OUT("% Ambiguous command: e");
#if CLI_ENABLE_HISTORY
  out_clear();
  type("his\r");
  ASSERT_NOT_OUT("Unknown");
  ASSERT_NOT_OUT("Ambiguous");
#endif
  TEST_END();
}

static void test_submenu_takes_builtin_keywords(void) {
  cli_cmd_handle_t menu;

  TEST_START("submenu_takes_builtin_keywords");
  session_new();
  menu = cli_add_command(&s_cli, CLI_CMD_ROOT, "lab2", cmd_ok, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, menu, "clear", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, menu, "export", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, menu, "helpdesk", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();
  type("lab2\r");

  /* The submenu's own 'clear' runs; the built-in is still reached by 'cls'. */
  out_clear();
  type("clear\r");
  ASSERT_OUT("RAN:clear");
#if CLI_ENABLE_ALIASES
  if (s_cli.ansi_supported) {
    out_clear();
    type("cls\r");
    ASSERT_OUT("\x1b[2J");
    ASSERT_NOT_OUT("RAN:");
  }
#endif

  /* An exact built-in keyword wins over an abbreviation of a submenu command. */
  out_clear();
  type("help\r");
  ASSERT_OUT("helpdesk");
  ASSERT_NOT_OUT("RAN:helpdesk");

  out_clear();
  type("hel\r");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_OUT("% Ambiguous command: hel");
#else
  ASSERT_OUT("RAN:helpdesk");
#endif
  out_clear();
  type("ex\r");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_OUT("% Ambiguous command: ex");
#else
  ASSERT_OUT("RAN:export");
#endif
  TEST_END();
}

static void test_enable_submenu_hides_top_level(void) {
  cli_cmd_handle_t adm;

  TEST_START("enable_submenu_hides_top_level");
  session_new();
  /* A submenu that stays in privileged exec mode. */
  adm = cli_add_command(&s_cli, CLI_CMD_ROOT, "adm", cmd_name, CLI_PRIV_PRIVILEGED,
                        CLI_MODE_ENABLE, "");
  (void)cli_add_command(&s_cli, adm, "stat", cmd_name, CLI_PRIV_PRIVILEGED, CLI_MODE_ENABLE, "");
  session_start();

  type("enable\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  type("adm\r");
  ASSERT_EQ(s_cli.context, adm);
  out_clear();
  type("configure\r");
  ASSERT_OUT("% Unknown command: configure");
  out_clear();
  type("disable\r");
  ASSERT_OUT("% Unknown command: disable");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  TEST_END();
}

static void test_exec_commands_in_privileged_exec(void) {
  TEST_START("exec_commands_in_privileged_exec");
  session_new();
  session_start();

  /* 'calc' is registered for exec mode: privileged exec runs it too. */
  type("enable\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(s_cli.nav_depth, 1);
  out_clear();
  type("?");
  ASSERT_LISTED("calc");
  ASSERT_LISTED("disable");
  type("\x15");
  type("calc\r");
  ASSERT_TRUE(s_cli.context == s_h_calc);
  type("exit\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);

  /* 'enable' while privileged changes nothing. */
  type("enable\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(s_cli.nav_depth, 1);

  /* One keyword per command across exec and privileged exec. */
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "calc", cmd_name, CLI_PRIV_USER,
                            CLI_MODE_ENABLE, ""),
            CLI_CMD_INVALID);
  TEST_END();
}

static void test_end_in_config_submode(void) {
  cli_cmd_handle_t h;

  TEST_START("end_in_config_submode");
  session_new();
  /* An application's own configuration sub-mode, entered from config mode. */
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "iface", cmd_interface, CLI_PRIV_PRIVILEGED,
                      CLI_MODE_CONFIG, "");
  (void)cli_add_command(&s_cli, h, "shutdown", cmd_name, CLI_PRIV_PRIVILEGED, TEST_MODE_IF, "");
  session_start();

  type("enable\r");
  type("configure\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_CONFIG);
  type("iface\r");
  ASSERT_EQ(cli_get_mode(&s_cli), TEST_MODE_IF);
  ASSERT_EQ(s_cli.context, h);
  out_clear();
  type("?");
  ASSERT_OUT("shutdown");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_LISTED("end");
#endif
  type("\x15");
  type("end\r");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);

  /* A mode entered from exec, not from config: no 'end'. */
  type("disable\r");
  type("calc\r");
  out_clear();
  type("end\r");
  ASSERT_OUT("% Unknown command: end");
  TEST_END();
}

static void test_ctrl_z_ends_config(void) {
  cli_cmd_handle_t h;

  TEST_START("ctrl_z_ends_config");
  session_new();
  h = cli_add_command(&s_cli, CLI_CMD_ROOT, "iface", cmd_interface, CLI_PRIV_PRIVILEGED,
                      CLI_MODE_CONFIG, "");
  (void)cli_add_command(&s_cli, h, "shutdown", cmd_name, CLI_PRIV_PRIVILEGED, TEST_MODE_IF, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "leave", cmd_leave, CLI_PRIV_PRIVILEGED,
                        CLI_MODE_CONFIG, "");
  session_start();

  /* Outside config mode it does nothing. */
  type("echo a\x1a");
  ASSERT_STR_EQ(s_cli.input, "echo a");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);
  type("\x15");

  /* In config mode: 'end'. */
  type("enable\r");
  type("configure\r");
  out_clear();
  type("\x1a");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(s_cli.nav_depth, 1);
  ASSERT_OUT("rtr#");

  /* In a mode entered from config, with a line typed: the line runs, then 'end'. */
  type("configure\r");
  type("iface\r");
  ASSERT_EQ(cli_get_mode(&s_cli), TEST_MODE_IF);
  out_clear();
  type("shutdown\x1a");
  ASSERT_OUT("RAN:shutdown");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(s_cli.nav_depth, 1);
  ASSERT_STR_EQ(s_cli.input, "");
#if CLI_ENABLE_HISTORY
  type("\x1b[A");
  ASSERT_STR_EQ(s_cli.input, "shutdown");
  type("\x15");
#endif

  /* A line that fails still ends the mode. */
  type("configure\r");
  out_clear();
  type("bogus\x1a");
  ASSERT_OUT("% Unknown command: bogus");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);

  /* Below privileged level it does nothing. */
  type("configure\r");
  cli_set_privilege(&s_cli, CLI_PRIV_USER);
  type("\x1a");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_CONFIG);
  cli_set_privilege(&s_cli, CLI_PRIV_PRIVILEGED);

  /* A line that ends the session: nothing after it. */
  ASSERT_EQ(type("leave\x1a"), CLI_ERR_QUIT);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}

static void test_logout_is_quit(void) {
  TEST_START("logout_is_quit");
  session_new();
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_IGNORE);
  session_start();

  /* The quit handler: its policy applies, at the top level only. */
  ASSERT_EQ(type("logout\r"), CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
  type("calc\r");
  out_clear();
  type("logout\r");
  ASSERT_OUT("% Unknown command: logout");
  type("exit\r");
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(type("logout\r"), CLI_ERR_QUIT);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_STOP);
  TEST_END();
}

#if CLI_ENABLE_COMMAND_LOG
static int s_log_calls;
static cli_mode_t s_log_mode;
static cli_argc_t s_log_argc;
static int8_t s_log_rc;
static char s_log_words[128];
static char s_log_user[64];
static bool s_log_prints;

/* Records the call; the words joined with '|'. */
static void log_command(cli_struct_t *cli, cli_mode_t mode, cli_argc_t argc, const char *argv[],
                        int8_t rc) {
  size_t used = 0U;

  s_log_calls++;
  s_log_mode = mode;
  s_log_argc = argc;
  s_log_rc = rc;
  s_log_words[0] = '\0';
  for (cli_argc_t i = 0; i < argc && used < sizeof(s_log_words); i++) {
    used += (size_t)snprintf(&s_log_words[used], sizeof(s_log_words) - used, "%s%s",
                             (i > 0) ? "|" : "", argv[i]);
  }
  (void)snprintf(s_log_user, sizeof(s_log_user), "%s", cli_get_username(cli));
  if (s_log_prints) {
    cli_println(cli, "LOGGED");
  }
}

static void test_command_log(void) {
  const char *args_at;
  const char *logged_at;
  int logged;

  TEST_START("command_log");
  session_new();
  cli_set_command_log_cb(&s_cli, log_command);
  s_log_calls = 0;
  s_log_prints = false;
  session_start();

  /* Each typed command after it ran: its words, the mode it was typed in, its result. */
  type("echo  a \"b c\"\r");
  ASSERT_EQ(s_log_calls, 1);
  ASSERT_EQ(s_log_argc, 3);
  ASSERT_STR_EQ(s_log_words, "echo|a|b c");
  ASSERT_EQ(s_log_mode, CLI_MODE_EXEC);
  ASSERT_EQ(s_log_rc, CLI_OK);
  ASSERT_STR_EQ(s_log_user, "");
  type("bogus x\r");
  ASSERT_EQ(s_log_calls, 2);
  ASSERT_STR_EQ(s_log_words, "bogus|x");
  ASSERT_EQ(s_log_rc, CLI_ERR);
  type("e\r");
  ASSERT_EQ(s_log_calls, 3);
  ASSERT_EQ(s_log_rc, CLI_ERR_AMBIG);

  /* The cli_exec() a command makes is not reported. */
  type("nest x\r");
  ASSERT_EQ(s_log_calls, 4);
  ASSERT_STR_EQ(s_log_words, "nest|x");

  /* Not reported: lines that do not run, keys, cli_exec(). */
  type("\r");
  type("echo \"open\r");
  (void)cli_exec(&s_cli, "echo z");
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_IGNORE);
  type("\x04");
  ASSERT_EQ(s_log_calls, 4);

  /* The mode typed in, not the one the command leads to; Ctrl-Z reports its line only. */
  type("enable\r");
  ASSERT_EQ(s_log_mode, CLI_MODE_EXEC);
  type("configure\r");
  ASSERT_EQ(s_log_mode, CLI_MODE_ENABLE);
  type("exit\r");
  ASSERT_EQ(s_log_mode, CLI_MODE_CONFIG);
  type("configure\r");
  type("echo cfg\x1a");
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_ENABLE);
  ASSERT_STR_EQ(s_log_words, "echo|cfg");
  ASSERT_EQ(s_log_mode, CLI_MODE_CONFIG);
  ASSERT_EQ(s_log_calls, 9);

  /* What the callback prints follows the command's output. */
  s_log_prints = true;
  out_clear();
  type("echo b\r");
  args_at = strstr(s_out, "ARGS [b]");
  logged_at = strstr(s_out, "LOGGED");
  ASSERT_TRUE(args_at != NULL && logged_at != NULL && args_at < logged_at);
  ASSERT_OUT("LOGGED\r\nrtr#");
  logged = 10;
#if CLI_ENABLE_PIPE_FILTER
  /* A filter is not one of the words, and does not filter the callback's output. */
  out_clear();
  type("echo b | include zzz\r");
  ASSERT_STR_EQ(s_log_words, "echo|b");
  ASSERT_NOT_OUT("ARGS");
  ASSERT_OUT("LOGGED");
  out_clear();
  type("echo b | count\r");
  args_at = strstr(s_out, "Count: 1");
  logged_at = strstr(s_out, "LOGGED");
  ASSERT_TRUE(args_at != NULL && logged_at != NULL && args_at < logged_at);
  type("| include x\r"); /* a filter alone: no command */
  logged = 12;
#endif
  s_log_prints = false;
  ASSERT_EQ(s_log_calls, logged);

  /* NULL stops it. */
  cli_set_command_log_cb(&s_cli, NULL);
  type("echo q\r");
  ASSERT_EQ(s_log_calls, logged);

  /* A command that ends the session is reported before it stops. */
  cli_set_command_log_cb(&s_cli, log_command);
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(type("quit\r"), CLI_ERR_QUIT);
  ASSERT_STR_EQ(s_log_words, "quit");
  ASSERT_EQ(s_log_rc, CLI_ERR_QUIT);
  TEST_END();
}
#endif

#if CLI_ENABLE_AUTH
static void test_username(void) {
  TEST_START("username");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_USER);
  cli_require_authorization(&s_cli, true);
  (void)cli_set_enable_secret(&s_cli, "sec");
#if CLI_ENABLE_COMMAND_LOG
  cli_set_command_log_cb(&s_cli, log_command);
  s_log_calls = 0;
  s_log_prints = false;
#endif
  session_start();

  ASSERT_STR_EQ(cli_get_username(&s_cli), "");
  type("admin\r");
  ASSERT_STR_EQ(cli_get_username(&s_cli), ""); /* not logged in yet */
  type("pw\r");
  ASSERT_STR_EQ(cli_get_username(&s_cli), "admin");
  type("enable\r");
  ASSERT_STR_EQ(cli_get_username(&s_cli), "admin"); /* while the enable password is asked for */
#if CLI_ENABLE_COMMAND_LOG
  ASSERT_STR_EQ(s_log_user, "admin");
  ASSERT_STR_EQ(s_log_words, "enable");
#endif
  type("sec\r");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  ASSERT_STR_EQ(cli_get_username(&s_cli), "admin");
#if CLI_ENABLE_COMMAND_LOG
  ASSERT_EQ(s_log_calls, 1); /* credentials are not commands */
#endif
  cli_request_auth(&s_cli);
  ASSERT_STR_EQ(cli_get_username(&s_cli), "");
  TEST_END();
}
#endif

static void test_builtin_submenu_navigation(void) {
  cli_cmd_handle_t usage;

  TEST_START("builtin_submenu_navigation");
  session_new();
  session_start();
  usage = find_cmd("usage");

  /* Entered from calc: it doesn't offer itself, and 'exit' goes back to calc. */
  type("calc\r");
  type("usage\r");
  ASSERT_EQ(s_cli.context, usage);
  out_clear();
  type("?");
  ASSERT_OUT("commands");
  ASSERT_OUT("keys");
  ASSERT_NOT_OUT("  usage");
  type("\x15");
  out_clear();
  type("usage\r");
  ASSERT_OUT("% Unknown command: usage");
  type("exit\r");
  ASSERT_EQ(s_cli.context, s_h_calc);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE);

  /* Removed while inside it: back to calc, and the next 'exit' to the top level. */
  type("usage\r");
  ASSERT_EQ(s_cli.context, usage);
  ASSERT_EQ(cli_remove_command_recursive(&s_cli, usage), CLI_OK);
  ASSERT_EQ(s_cli.context, s_h_calc);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_USER_BASE);
  out_clear();
  type("\r");
  ASSERT_OUT("calc> ");
  type("exit\r");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(cli_get_mode(&s_cli), CLI_MODE_EXEC);

  /* Entered from the top level and removed: back to the top level. */
  session_new();
  session_start();
  usage = find_cmd("usage");
  type("usage\r");
  ASSERT_EQ(s_cli.context, usage);
  ASSERT_EQ(cli_remove_command_recursive(&s_cli, usage), CLI_OK);
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  ASSERT_EQ(s_cli.nav_depth, 0);
  TEST_END();
}

static void test_exec_runs_at_current_level(void) {
  TEST_START("exec_runs_at_current_level");
  session_new();
  session_start();
  type("calc\r");

  out_clear();
  ASSERT_EQ(cli_exec(&s_cli, "show version"), CLI_ERR);
  ASSERT_OUT("% Unknown command: show");
  ASSERT_EQ(cli_exec(&s_cli, "quit"), CLI_ERR);
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_CLOSE_SESSION);
  ASSERT_EQ(cli_cmd_builtin_quit(&s_cli, "quit", 0, NULL), CLI_ERR_QUIT);
  TEST_END();
}

static void test_embedded_demo_registration(void) {
  cli_cmd_handle_t show;
  cli_cmd_handle_t calc;

  TEST_START("embedded_demo_registration");
  /* As the embedded demos register: their own built-ins, CLI_MODE_ANY top-level commands. */
  session_new_empty();
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "exit", cli_cmd_builtin_exit, CLI_PRIV_USER,
                        CLI_MODE_ANY, "Exit Context");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "quit", cli_cmd_builtin_quit, CLI_PRIV_USER,
                        CLI_MODE_ANY, "Quit Session");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "logout", cli_cmd_builtin_quit, CLI_PRIV_USER,
                        CLI_MODE_ANY, "Log out");
  (void)cli_add_command(&s_cli, CLI_CMD_BUILTIN, "help", cli_cmd_builtin_help, CLI_PRIV_USER,
                        CLI_MODE_ANY, "Show commands");
  show = cli_add_command(&s_cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, show, "version", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "led", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "reboot", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "");
  calc = cli_add_command(&s_cli, CLI_CMD_ROOT, "calc", cmd_calc, CLI_PRIV_USER, CLI_MODE_ANY,
                         "Enter calc menu");
  (void)cli_add_command(&s_cli, calc, "arith", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY,
                        "Enter arithmetic submenu");
  session_start();

  type("calc\r");
  out_clear();
  type("help\r");
  ASSERT_LISTED("arith");
  ASSERT_NOT_LISTED("led");
  ASSERT_NOT_LISTED("show");
  ASSERT_NOT_LISTED("reboot");
  ASSERT_NOT_LISTED("calc");
  ASSERT_NOT_LISTED("quit");
  ASSERT_NOT_LISTED("logout");
#if CLI_SUBMENU_LISTS_BUILTINS
  ASSERT_LISTED("exit");
  ASSERT_LISTED("help");
#else
  ASSERT_NOT_LISTED("exit");
  ASSERT_NOT_LISTED("help");
#endif
  out_clear();
  type("led on\r");
  ASSERT_OUT("% Unknown command: led");
  type("exit\r");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);
  out_clear();
  type("help\r");
  ASSERT_LISTED("exit");
  ASSERT_LISTED("quit");
  ASSERT_LISTED("logout");
  ASSERT_LISTED("led");
  TEST_END();
}

static void test_inline_help_errors(void) {
  TEST_START("inline_help_errors");
  session_new();
  session_start();

  type("zz?");
  ASSERT_OUT("% Unknown command.");
  ASSERT_STR_EQ(s_cli.input, "zz"); /* the line stays for editing */
  out_clear();
  type("\x15" "zz ?");
  ASSERT_OUT("% Unknown command.");
  out_clear();
  type("\x15" "al ?");
  ASSERT_OUT("% Ambiguous command.");

  /* Inside quotes '?' is text, also after an escaped quote. */
  type("\x15" "echo \"a\\\"?");
  ASSERT_STR_EQ(s_cli.input, "echo \"a\\\"?");

#if CLI_ENABLE_TAB_COMPLETION
  /* Tab inside a word with an escaped quote moves to the end of that whole word. */
  type("\x15" "echo \"a\\\"b\" x\x01\x06\x06\x06\x06\x06\t"); /* from before the quote */
  ASSERT_EQ(s_cli.cursor, 11);                                   /* after "a\"b" */
  type("\x05");
#endif

  /* More words than CLI_MAX_ARGS: only testable when such a line fits the editor. */
#if 2 * CLI_MAX_ARGS < CLI_MAX_INPUT_LEN
  type("\x15");
  for (int i = 0; i < CLI_MAX_ARGS; i++) {
    type("a ");
  }
  out_clear();
  type("?");
  ASSERT_OUT("% Too many arguments.");
#endif

#if CLI_ENABLE_PIPE_FILTER
  out_clear();
  type("\x15" "echo x | zz?");
  ASSERT_OUT("% Invalid filter (use grep, include, exclude, begin or count).");
  out_clear();
  type("\x15" "echo x | count y?");
  ASSERT_OUT("% The count filter takes no pattern.");
  out_clear();
  type("\x15" "echo x | count ?");
  ASSERT_OUT("  <cr>");
  out_clear();
  type("\x15" "echo x | include x ?"); /* the pattern is complete */
  ASSERT_OUT("  <cr>");
#if CLI_ENABLE_TAB_COMPLETION
  out_clear();
  type("\x15" "echo x | zz\t");
  ASSERT_OUT("\a");
  ASSERT_STR_EQ(s_cli.input, "echo x | zz");
#endif
#endif
  TEST_END();
}

static int8_t cmd_flush_part(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                             const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_print(cli, "part");
  cli_print_flush(cli); /* "part" is a line of its own now */
  cli_print(cli, "rest\n");
  return CLI_OK;
}

static void test_flush_and_restart_deliver_partial_lines(void) {
  TEST_START("flush_and_restart_deliver_partial_lines");
  session_new();
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "flushpart", cmd_flush_part, CLI_PRIV_USER,
                        CLI_MODE_ANY, "");
  (void)cli_add_command(&s_cli, CLI_CMD_ROOT, "bye", cmd_bye, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

#if CLI_ENABLE_PIPE_FILTER
  type("flushpart | include part\r");
  ASSERT_OUT("part\r\n");
  ASSERT_NOT_OUT("rest");
  out_clear();
  type("bye | include Good\r"); /* restarted with "Goodbye" still buffered */
  ASSERT_OUT("Goodbye");
  ASSERT_NOT_OUT("line one");
#else
  type("flushpart\r");
  ASSERT_OUT("partrest");
#endif

#if CLI_ENABLE_PRINT_TRANSPORT_CB
  /* Printed outside any command (e.g. by a periodic callback), then restarted there: the
   * buffered partial line still reaches the per-line consumer. */
  s_transport_lines = 0;
  s_last_line[0] = '\0';
  cli_set_print_transport_cb(&s_cli, capture_line);
  (void)cli_print(&s_cli, "async");
  cli_restart_session(&s_cli);
  ASSERT_STR_EQ(s_last_line, "async");
  cli_set_print_transport_cb(&s_cli, NULL);
#endif
  TEST_END();
}

static int8_t cmd_menu_item(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                            const char *argv[]) {
  (void)cli;
  (void)cmd;
  (void)argc;
  (void)argv;
  return CLI_OK;
}

static void fill_navigation_stack(void) {
  cli_mode_t m = (cli_mode_t)(CLI_MODE_USER_BASE + 10);

  while (cli_set_mode(&s_cli, m) == CLI_OK) {
    m++;
  }
}

static void test_navigation_depth_limit_messages(void) {
  cli_cmd_handle_t menu;

  TEST_START("navigation_depth_limit_messages");
  session_new();
  menu = cli_add_command(&s_cli, CLI_CMD_ROOT, "menu", cmd_menu_item, CLI_PRIV_USER, CLI_MODE_ANY,
                         "Submenu");
  (void)cli_add_command(&s_cli, menu, "item", cmd_menu_item, CLI_PRIV_USER, CLI_MODE_ANY, "");
  session_start();

  fill_navigation_stack();
  ASSERT_EQ(s_cli.nav_depth, CLI_MAX_CONTEXT_DEPTH);
  out_clear();
  ASSERT_EQ(cli_cmd_builtin_enable(&s_cli, "enable", 1, NULL), CLI_ERR_NOMEM);
  ASSERT_OUT("% Navigation depth limit reached.");
  out_clear();
  ASSERT_EQ(cli_cmd_builtin_configure(&s_cli, "configure", 1, NULL), CLI_ERR_NOMEM);
  ASSERT_OUT("% Navigation depth limit reached.");
  out_clear();
  ASSERT_EQ(cli_exec(&s_cli, "menu"), CLI_ERR_NOMEM); /* the submenu cannot be entered */
  ASSERT_OUT("% Navigation depth limit reached.");
  ASSERT_EQ(s_cli.context, CLI_CMD_ROOT);

#if CLI_ENABLE_AUTH
  /* The enable password is right, but there is no level left to enter. */
  session_new();
  cli_set_enable_secret(&s_cli, "s3cret");
  session_start();
  fill_navigation_stack();
  (void)cli_cmd_builtin_enable(&s_cli, "enable", 1, NULL);
  out_clear();
  type("s3cret\r");
  ASSERT_OUT("% Navigation depth limit reached.");
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_USER);
#endif
  TEST_END();
}

static void test_tables_full(void) {
  char name[16];

  TEST_START("tables_full");
  session_new();

#if CLI_ENABLE_AUTH
  for (int i = 0; i < CLI_MAX_USERS; i++) {
    (void)snprintf(name, sizeof(name), "u%d", i);
    ASSERT_EQ(cli_add_user(&s_cli, name, "pw", CLI_PRIV_USER), CLI_OK);
  }
  ASSERT_EQ(cli_add_user(&s_cli, "extra", "pw", CLI_PRIV_USER), CLI_ERR_NOMEM);
#endif
#if CLI_ENABLE_MODE_NAMES
  {
    int8_t rc = CLI_OK;
    for (int i = 0; i < CLI_MAX_MODES + 1 && rc == CLI_OK; i++) {
      (void)snprintf(name, sizeof(name), "m%d", i);
      rc = cli_set_mode_name(&s_cli, (cli_mode_t)(CLI_MODE_USER_BASE + 20 + i), name);
    }
    ASSERT_EQ(rc, CLI_ERR_NOMEM);
  }
#endif
#if CLI_ENABLE_ALIASES
  {
    cli_cmd_handle_t h = cli_add_command(&s_cli, CLI_CMD_ROOT, "target", cmd_name, CLI_PRIV_USER,
                                         CLI_MODE_ANY, "");
    for (int i = 0; i < CLI_MAX_ALIASES; i++) {
      (void)snprintf(name, sizeof(name), "tg%d", i);
      ASSERT_EQ(cli_cmd_add_alias(&s_cli, h, name), CLI_OK);
    }
    ASSERT_EQ(cli_cmd_add_alias(&s_cli, h, "tgx"), CLI_ERR_NOMEM);
  }
#endif
  {
    /* An argv line longer than the input buffer is not run cut short. */
    static char big[CLI_MAX_INPUT_LEN + 8];
    const char *argv[2] = {"echo", big};

    memset(big, 'b', sizeof(big) - 1U);
    big[sizeof(big) - 1U] = '\0';
    session_start();
    out_clear();
    ASSERT_EQ(cli_exec_argv(&s_cli, argv, 2), CLI_ERR_NOMEM);
    ASSERT_NOT_OUT("ARGS");
  }
  TEST_END();
}

#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
static int8_t periodic_quits(cli_struct_t *cli) {
  return (cli_exec(cli, "quit") == CLI_ERR_QUIT) ? CLI_OK : CLI_ERR;
}
#endif

static void test_misc_api(void) {
  int v = 0;
  cli_transport_struct_t tp;

  TEST_START("misc_api");
  cli_lib_init();
  ASSERT_EQ(cli_sscanf("42", "%d", &v), 1);
  ASSERT_EQ(v, 42);
  ASSERT_EQ(cli_sscanf("x", "%d", &v), 0); /* no match */
  ASSERT_EQ(cli_sscanf("", "%d", &v), 0);  /* empty: a failure too, not EOF */
  ASSERT_EQ(cli_sscanf(NULL, "%d", &v), 0);
  ASSERT_EQ(v, 42);

  /* No pool: no command can be registered. */
  memset(&tp, 0, sizeof(tp));
  tp.available = t_available;
  tp.read = t_read;
  tp.write = t_write;
  cli_init(&s_cli, "x", &tp, NULL, NULL, 8);
  ASSERT_EQ(s_cli.cmd_pool_size, 0);
  ASSERT_EQ(cli_add_command(&s_cli, CLI_CMD_ROOT, "a", cmd_name, CLI_PRIV_USER, CLI_MODE_ANY, ""),
            CLI_CMD_INVALID);
#if CLI_ENABLE_TIME_SOURCE && ENV_IS_OS_ENVIRONMENT
  /* No platform clock on a host: the OS clock is used. */
  ASSERT_TRUE(s_cli.time_source != NULL);
  ASSERT_TRUE(s_cli.time_source(s_cli.time_source_ctx) > 0U);
#endif
#if CLI_ENABLE_TIMMING_STATS
  {
    cli_platform_struct_t pf;
    memset(&pf, 0, sizeof(pf));
    pf.micros = t_micros;
    cli_init(&s_cli, "x", &tp, &pf, s_pool, TEST_POOL_SIZE);
    ASSERT_TRUE(s_cli.micros_source == t_micros);
  }
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
  /* cli_touch_activity() restarts the idle period. */
  session_new();
  cli_set_idle_timeout(&s_cli, 10U);
  session_start();
  s_now += 8U;
  cli_touch_activity(&s_cli);
  s_now += 8U;
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_OK);
  ASSERT_EQ(cli_get_session_state(&s_cli), CLI_SESSION_RUN);
#endif

#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
  /* A periodic callback that stops the session through a command ends the tick. */
  session_new();
  cli_set_periodic_cb(&s_cli, periodic_quits);
  cli_set_periodic_interval(&s_cli, 5U);
  session_start();
  s_now += 5U;
  ASSERT_EQ(cli_session_engine(&s_cli), CLI_ERR_QUIT);
#endif
  TEST_END();
}

#if CLI_ENABLE_AUTH
static void test_login_input_details(void) {
  TEST_START("login_input_details");
  session_new();
  (void)cli_add_user(&s_cli, "admin", "pw", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  session_start();

  /* The field takes one character more than a valid name (so that one never matches); a
   * character after that rings the bell. */
  for (int i = 0; i < CLI_MAX_USERNAME_LEN; i++) {
    type("u");
  }
  ASSERT_NOT_OUT("\a");
  type("u");
  ASSERT_OUT("\a");
  ASSERT_EQ(s_cli.input_len, CLI_MAX_USERNAME_LEN);
  type("\x15");
  type("admin\r\npw\r\n"); /* CR LF endings: no empty line in between */
  ASSERT_EQ(cli_get_privilege(&s_cli), CLI_PRIV_PRIVILEGED);
  out_clear();
  type("\x1bO\x1b[D\x1b[Z"); /* SS3 interrupted by a CSI; an unknown key (Shift-Tab) */
  ASSERT_STR_EQ(s_cli.input, "");
  ASSERT_STR_EQ(s_out, "");
  TEST_END();
}
#endif

/*=======================================================================================
 * Main
 *=======================================================================================*/

int main(void) {
  printf("=== cli engine tests ===\n\n");

  printf("--- dispatch ---\n");
  RUN_SUITE(test_help_shows_text);
  RUN_SUITE(test_subcommand_runs_once);
  RUN_SUITE(test_exact_match_ignores_case);
  RUN_SUITE(test_hidden_command_exact_only);
  RUN_SUITE(test_print_partial_line);

  printf("\n--- navigation ---\n");
  RUN_SUITE(test_exit_unwinds_modes);
  RUN_SUITE(test_end_and_disable);
  RUN_SUITE(test_user_mode_submenus);
  RUN_SUITE(test_submenu_privilege_ends_on_exit);
  RUN_SUITE(test_submenu_privilege_after_return);
  RUN_SUITE(test_submenu_privilege_nested_removal);
  RUN_SUITE(test_lowered_privilege_kept_on_exit);
  RUN_SUITE(test_detached_command_not_entered);
  RUN_SUITE(test_submenu_lists_reachable_commands);
  RUN_SUITE(test_navigation_depth_limit);
#if CLI_ENABLE_MODE_NAMES
  RUN_SUITE(test_mode_name_for_user_mode);
#endif
  RUN_SUITE(test_ctrl_d_follows_quit_policy);

  printf("\n--- command pool ---\n");
  RUN_SUITE(test_negative_handles_rejected);
  RUN_SUITE(test_add_command_validation);
  RUN_SUITE(test_reinit_clears_pool);
  RUN_SUITE(test_remove_detaches_children);
  RUN_SUITE(test_remove_subtree);
  RUN_SUITE(test_command_removes_enclosing_subtree);

  printf("\n--- line editor ---\n");
  RUN_SUITE(test_csi_with_parameters);
#if CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_completes_at_cursor);
#endif
#if CLI_ENABLE_TAB_COMPLETION && CLI_ENABLE_ALIASES
  RUN_SUITE(test_tab_common_prefix_of_aliases);
#endif
  RUN_SUITE(test_question_mark);

  printf("\n--- tokenizer / exec / filters ---\n");
  RUN_SUITE(test_quoted_arguments);
  RUN_SUITE(test_exec_api);
#if CLI_ENABLE_PIPE_FILTER && CLI_ENABLE_COMMAND_HELP
  RUN_SUITE(test_pipe_filters);
#endif
  RUN_SUITE(test_print_cb_v_kind);

  printf("\n--- history ---\n");
#if CLI_ENABLE_HISTORY
  RUN_SUITE(test_history_ring_evicts_oldest);
#endif
#if CLI_ENABLE_HISTORY
  RUN_SUITE(test_history_cleared_on_restart);
#endif

  printf("\n--- authentication ---\n");
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_enable_prompt_waits_for_password);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_password_keys_not_echoed);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_login_prompt_hides_history);
  RUN_SUITE(test_login_empty_username_reprompts);
  RUN_SUITE(test_login_secret_never_shown);
#if CLI_ENABLE_TIME_SOURCE
  RUN_SUITE(test_lockout_survives_new_session);
#endif
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_enable_attempt_limit);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_auth_callback_sets_privilege);
  RUN_SUITE(test_login_floor_after_callback_mode);
#endif

  printf("\n--- idle timeout ---\n");
#if CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_idle_callback_always_fires);
  RUN_SUITE(test_idle_callback_end_handled_once);
#endif
#if CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_idle_reset_fires_once);
  RUN_SUITE(test_idle_check_only_while_running);
#endif

  printf("\n--- round 2 ---\n");
  RUN_SUITE(test_nested_exec);
  RUN_SUITE(test_exec_preserves_editor);
  RUN_SUITE(test_line_ending_pairs);
  RUN_SUITE(test_output_line_handling);
  RUN_SUITE(test_short_writes);
  RUN_SUITE(test_registration_rules);
  RUN_SUITE(test_help_and_completion_ui);
  RUN_SUITE(test_help_offers_cr_only_when_runnable);
  RUN_SUITE(test_shadowed_root_keyword);
  RUN_SUITE(test_hidden_command_shadows_only_exactly);
  RUN_SUITE(test_remove_relocates_descendants);
  RUN_SUITE(test_engine_rejects_bad_transport);

  printf("\n--- round 3 ---\n");
  RUN_SUITE(test_restart_keeps_line_ending);
  RUN_SUITE(test_help_after_arguments);
  RUN_SUITE(test_submenu_offers_only_its_commands);
  RUN_SUITE(test_start_begins_fresh_session);
  RUN_SUITE(test_set_mode_restores_privilege);
  RUN_SUITE(test_rx_budget_per_tick);
  RUN_SUITE(test_no_commands_after_write_error);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_auth_prompt_keeps_running_args);
#endif
#if CLI_ENABLE_IDLE_TIMEOUT && CLI_ENABLE_AUTH
  RUN_SUITE(test_idle_untouched_session_not_reset);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_overlong_credentials_rejected);
#endif
#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_lockout_survives_idle_timeout);
#endif
  RUN_SUITE(test_empty_word_is_no_command);
#if CLI_ENABLE_AUTH && CLI_ENABLE_HISTORY
  RUN_SUITE(test_relogin_not_in_new_history);
#endif
  RUN_SUITE(test_restart_holds_pending_input);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_enable_state_handling);
#endif
#if CLI_ENABLE_HISTORY
  RUN_SUITE(test_history_browse_ends_on_submit);
#endif
  RUN_SUITE(test_ctrl_d_output_like_quit);
  RUN_SUITE(test_exec_from_outside_redraws);
  RUN_SUITE(test_escape_parameter_saturates);
  RUN_SUITE(test_hostname_that_does_not_fit);
  RUN_SUITE(test_banner_that_does_not_fit);
  RUN_SUITE(test_registration_reports_failures);
#if CLI_ENABLE_AUTH && CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_relogin_requested_during_restart);
#endif
  RUN_SUITE(test_unreachable_children_ignored);
  RUN_SUITE(test_engine_reports_stop_at_once);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_credential_prompt_placement);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_partial_secret_erased);
#endif
  RUN_SUITE(test_submenu_entered_after_mode_switch);
  RUN_SUITE(test_new_mode_starts_at_root);
  RUN_SUITE(test_unusable_container_hidden);
  RUN_SUITE(test_container_reached_through_privileged_level);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_enable_callback_relogin);
#endif
  RUN_SUITE(test_output_flushed_every_tick);
  RUN_SUITE(test_restart_keeps_command_output);
  RUN_SUITE(test_exec_quit_ends_session);
  RUN_SUITE(test_enable_keeps_higher_privilege);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_credential_callback_restart);
  RUN_SUITE(test_callback_replaces_session);
#endif
#if CLI_ENABLE_PIPE_FILTER
  RUN_SUITE(test_filter_long_line_pieces);
  RUN_SUITE(test_filter_pattern_at_piece_boundary);
#endif
  RUN_SUITE(test_command_removed_while_running);
  RUN_SUITE(test_nested_error_placement);
  RUN_SUITE(test_keyword_printable_ascii);
#if CLI_ENABLE_LINE_WRAP
  RUN_SUITE(test_editor_follows_line_wrap);
  RUN_SUITE(test_edit_keys_follow_line_wrap);
  RUN_SUITE(test_terminal_width_query);
  RUN_SUITE(test_width_reply_handling);
  RUN_SUITE(test_wrap_prompt_edges);
#endif
  RUN_SUITE(test_async_partial_line_kept_apart);
#if CLI_ENABLE_HISTORY
  RUN_SUITE(test_history_lists_whole_entries);
#endif
  RUN_SUITE(test_print_contracts);
#if CLI_ENABLE_ALIASES
  RUN_SUITE(test_duplicate_of_submenu_rejected);
#endif
#if CLI_ENABLE_PERIODIC_CALLBACK
  RUN_SUITE(test_time_source_change_keeps_periodic);
#endif
#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
  RUN_SUITE(test_time_source_change_keeps_lockout);
#endif
#if CLI_ENABLE_LINE_WRAP && CLI_ENABLE_TIME_SOURCE
  RUN_SUITE(test_time_source_change_keeps_width_query);
#endif
#if CLI_ENABLE_ALIASES
  RUN_SUITE(test_duplicate_sees_all_children);
#endif
#if CLI_ENABLE_COMMAND_CONTEXT
  RUN_SUITE(test_ctx_command_gets_its_context);
  RUN_SUITE(test_ctx_command_is_runnable);
  RUN_SUITE(test_ctx_command_removes_itself);
#if CLI_ENABLE_ALIASES
  RUN_SUITE(test_ctx_duplicate_keeps_context);
#endif
#endif
  RUN_SUITE(test_error_after_callback_output);
  RUN_SUITE(test_error_line_endings);
#if CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_idle_reset_message_placement);
#endif
#if CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_inside_word_completes_word);
#endif
#if CLI_ENABLE_PIPE_FILTER
  RUN_SUITE(test_help_after_pipe);
#endif
#if CLI_ENABLE_PIPE_FILTER && CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_after_pipe);
#endif
#if CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_word_boundaries);
#endif
  RUN_SUITE(test_help_mid_line_echo);
#if CLI_ENABLE_AUTH && CLI_ENABLE_TIME_SOURCE
  RUN_SUITE(test_lockout_clock_removed);
#endif
#if CLI_ENABLE_IDLE_TIMEOUT
  RUN_SUITE(test_time_source_change_keeps_idle);
#endif
#if CLI_ENABLE_ALIASES && CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_keeps_exact_alias);
#endif
  RUN_SUITE(test_exit_after_current_submenu_removed);

  printf("\n--- line editing ---\n");
  RUN_SUITE(test_line_editing_keys);
  RUN_SUITE(test_line_editing_mid_line);
  RUN_SUITE(test_line_editing_word_keys);
  RUN_SUITE(test_line_editing_swap_quote_keys);
#if CLI_ENABLE_HISTORY
  RUN_SUITE(test_history_keys);
#endif
  RUN_SUITE(test_escape_sequences);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_login_line_editing);
#endif

  printf("\n--- session hooks ---\n");
  RUN_SUITE(test_exit_root_policies);
  RUN_SUITE(test_exit_hook);
  RUN_SUITE(test_mode_change_callback);
  RUN_SUITE(test_session_accessors);
  RUN_SUITE(test_transport_read_errors);
#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
  RUN_SUITE(test_periodic_callback_ends_session);
#endif
  RUN_SUITE(test_print_callback);
  RUN_SUITE(test_clear_command);
#if CLI_ENABLE_PIPE_FILTER
  RUN_SUITE(test_begin_and_count_filters);
#endif
#if CLI_ENABLE_TIMMING_STATS
  RUN_SUITE(test_tick_stats);
#endif

  printf("\n--- abbreviations and limits ---\n");
  RUN_SUITE(test_abbreviated_commands);
#if CLI_ENABLE_TAB_COMPLETION
  RUN_SUITE(test_tab_lists_candidates);
#endif
  RUN_SUITE(test_handler_result_one_keeps_prompt);
#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
  RUN_SUITE(test_history_index_recall);
#endif
  RUN_SUITE(test_submenu_hides_shadowed_root_command);
  RUN_SUITE(test_builtin_registration);
  RUN_SUITE(test_top_level_unchanged);
  RUN_SUITE(test_submenu_takes_builtin_keywords);
  RUN_SUITE(test_enable_submenu_hides_top_level);
  RUN_SUITE(test_exec_commands_in_privileged_exec);
  RUN_SUITE(test_end_in_config_submode);
  RUN_SUITE(test_ctrl_z_ends_config);
  RUN_SUITE(test_logout_is_quit);
#if CLI_ENABLE_COMMAND_LOG
  RUN_SUITE(test_command_log);
#endif
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_username);
#endif
  RUN_SUITE(test_builtin_submenu_navigation);
  RUN_SUITE(test_exec_runs_at_current_level);
  RUN_SUITE(test_embedded_demo_registration);
  RUN_SUITE(test_inline_help_errors);
  RUN_SUITE(test_flush_and_restart_deliver_partial_lines);
  RUN_SUITE(test_navigation_depth_limit_messages);
  RUN_SUITE(test_tables_full);
  RUN_SUITE(test_misc_api);
#if CLI_ENABLE_AUTH
  RUN_SUITE(test_login_input_details);
#endif

  printf("\n--- robustness ---\n");
  RUN_SUITE(test_write_error_ends_session);
  RUN_SUITE(test_null_safety);

  printf("\n=== Results: %d tests, %d asserts, %d failures ===\n", s_tests_run, s_asserts,
         s_tests_fail);

  return s_tests_fail > 0 ? 1 : 0;
}
