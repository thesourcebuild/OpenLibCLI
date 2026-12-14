#include <string.h>
#include <inttypes.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "cli.h"
#include "cli_version.h"
#include "cli_args_parse.h"
#include "cli_transport_serial.h"
#include "cli_demo_setup.h"

/*---------------------------------------------------------------------
 * LED selection is compile-time only.
 *
 *  CMake sets CLI_HAS_CYW43 for Pico W / Pico 2 W.
 *  Otherwise we fall back to PICO_DEFAULT_LED_PIN when available.
 *  On other boards the 'led' command reports that there is no LED.
 *--------------------------------------------------------------------*/
#if defined(CLI_HAS_CYW43)
#include "pico/cyw43_arch.h"
#elif defined(PICO_DEFAULT_LED_PIN)
#include "hardware/gpio.h"
#endif

#ifndef CLI_MAX_COMMANDS
#define CLI_MAX_COMMANDS 20
#endif

#define CLI_PARSE_BACKEND_HANDROLLED 1
#define CLI_PARSE_BACKEND_STRTOL 2
#define CLI_PARSE_BACKEND_SSCANF 3

#define CLI_PARSE_BACKEND CLI_PARSE_BACKEND_HANDROLLED

#define CLI_DEMO_BANNER_SERIAL                                       \
  "************************************************************\r\n" \
  "*         OpenLibCLI  --  Serial (USB CDC) on Pico         *\r\n" \
  "*      Pure-C, 100% Static Allocation CLI Engine           *\r\n" \
  "************************************************************"

#define APP_MODE_CALCULATOR (CLI_MODE_USER_BASE)
#define APP_MODE_ARITHMETIC (CLI_MODE_USER_BASE + 1)

typedef struct
{
  uint32_t session_id;
  uint32_t rx_packets;
  uint32_t tx_packets;
} cli_serial_app_data_t;

static cli_serial_app_data_t s_app;
static cli_struct_t s_cli;
static cli_cmd_struct_t s_cmd_pool[CLI_MAX_COMMANDS];
static uint32_t s_session_id = 0;
static bool s_reset_requested = false; /* set by 'reboot': cli_demo_poll() resets the chip */

static bool s_led_ready = false; /* the LED could be set up: 'led' drives it */

static bool cli_led_init(void);
static void cli_led_deinit(void);
static void cli_led_set(bool on);

static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_led(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_calculator(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_add(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_sub(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);

static void cli_register_commands(cli_struct_t *cli);

static uint32_t pico_now_sec(void *ctx);

void cli_demo_setup(void)
{
  cli_platform_struct_t platform;
  cli_transport_struct_t transport;

  cli_demo_shutdown();

  s_led_ready = cli_led_init();

  memset(&platform, 0, sizeof(platform));
  platform.now_sec = pico_now_sec;
  platform.now_sec_ctx = NULL;

  cli_transport_serial_init(&transport);

  cli_init(&s_cli, "Pico", &transport, &platform, s_cmd_pool, sizeof(s_cmd_pool) / sizeof(s_cmd_pool[0]));
  cli_register_commands(&s_cli);

  //>! set to false for non ANSI/VT100 terminal
  //  cli_set_ansi_supported(&s_cli, false);

  //>! Normally for RTOS/Baremetal MCUs environment
  cli_set_exit_root_policy(&s_cli, CLI_EXIT_ROOT_POLICY_RESET_SESSION);
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_RESET_SESSION);
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);

  s_session_id++;
  memset(&s_app, 0, sizeof(s_app));
  s_app.session_id = s_session_id;
  s_app.rx_packets = 12345U;
  s_app.tx_packets = 11000U;
  cli_set_userdata(&s_cli, &s_app);

#if CLI_ENABLE_BANNER
  cli_set_banner(&s_cli, CLI_DEMO_BANNER_SERIAL);
#endif

#if CLI_ENABLE_AUTH
  cli_set_enable_secret(&s_cli, "cisco");
  cli_add_user(&s_cli, "admin", "admin", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
  cli_set_idle_timeout(&s_cli, 60);
#endif

#if CLI_ENABLE_MODE_NAMES
  cli_set_mode_name(&s_cli, CLI_MODE_CONFIG, "config");
#endif

  cli_start(&s_cli);
}

void cli_demo_poll(void)
{
  if (cli_session_engine(&s_cli) != CLI_OK)
  {
    if (s_reset_requested)
    {
      /* 'reboot' ended the session: reset once its reply has left the USB port. The
       * watchdog resets the chip right away; the loop waits for it. */
      sleep_ms(100);
      watchdog_reboot(0, 0, 0);
      while (true)
      {
      }
    }
    else
    {
      /* A serial line cannot reconnect: a session that ended (e.g. after failed logins)
       * starts again with the banner and login. */
      cli_start(&s_cli);
    }
  }
}

void cli_demo_shutdown(void)
{
  cli_done(&s_cli);
  cli_led_deinit();
}

uint8_t cli_demo_is_running(void)
{
  return (s_cli.hostname[0] != '\0') ? 1U : 0U;
}

static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;

  cli_println(cli, "OpenLibCLI Library version: %s", CLI_VERSION_STRING);
  cli_println(cli, "Platform   : Raspberry Pi Pico");
  cli_println(cli, "Transports : Serial (USB CDC via stdio)");
  return CLI_OK;
}

static int8_t cmd_led(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  int8_t rc = CLI_OK;

  if (argc < 2)
  {
    cli_error(cli, "Usage: led <on|off>");
    rc = CLI_ERR;
  }
  else if (strcmp(argv[1], "on") != 0 && strcmp(argv[1], "off") != 0)
  {
    cli_error(cli, "Invalid state. Use 'on' or 'off'");
    rc = CLI_ERR;
  }
  else if (!s_led_ready)
  {
    cli_error(cli, "LED not available");
    rc = CLI_ERR;
  }
  else
  {
    cli_led_set(strcmp(argv[1], "on") == 0);
    cli_println(cli, "LED turned %s", argv[1]);
  }

  return rc;
}

/* Set up the LED, switched off; false when this board has none that can be driven. */
static bool cli_led_init(void)
{
  bool ready = false;

#if defined(CLI_HAS_CYW43)
  /* The LED hangs off the WiFi chip, which cyw43_arch_init() does not start: its first use
   * does, and fails where the chip is missing (a plain Pico running a pico_w build). That
   * first use is made here, with the result cyw43_arch_gpio_put() would discard; on failure
   * the LED is left alone. */
  if (cyw43_arch_init() == 0)
  {
    int led_rc;

    cyw43_thread_enter();
    led_rc = cyw43_gpio_set(&cyw43_state, CYW43_WL_GPIO_LED_PIN, false);
    cyw43_thread_exit();
    if (led_rc == 0)
    {
      ready = true;
    }
    else
    {
      /* No chip answered. cyw43_arch_deinit() does not undo a start that failed: the bus
       * it set up is released here, its PIO program and DMA channels (cyw43_ll_deinit())
       * and its pins. On a plain Pico those are the LED (GP25), the SMPS mode pin (GP23)
       * and the VSYS sense input (GP29), which the bus left driven or taken over. Their
       * pads go back to the reset state too: the bus pulled GP23 up (a plain Pico's
       * regulator then leaves its power-saving mode) and made the clock pad strong and
       * fast. */
      cyw43_thread_enter();
      cyw43_ll_deinit(&cyw43_state.cyw43_ll);
      cyw43_thread_exit();
      gpio_deinit(CYW43_PIN_WL_REG_ON);
      gpio_deinit(CYW43_PIN_WL_DATA_OUT); /* also DATA_IN and HOST_WAKE on these boards */
      gpio_deinit(CYW43_PIN_WL_CS);
      gpio_deinit(CYW43_PIN_WL_CLOCK);
      gpio_set_pulls(CYW43_PIN_WL_REG_ON, false, true); /* reset state: pull-down */
      gpio_set_drive_strength(CYW43_PIN_WL_CLOCK, GPIO_DRIVE_STRENGTH_4MA);
      gpio_set_slew_rate(CYW43_PIN_WL_CLOCK, GPIO_SLEW_RATE_SLOW);
      cyw43_arch_deinit();
    }
  }
#elif defined(PICO_DEFAULT_LED_PIN)
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
  gpio_put(PICO_DEFAULT_LED_PIN, 0);
  ready = true;
#endif

  return ready;
}

/* Release what cli_led_init() set up. */
static void cli_led_deinit(void)
{
#if defined(CLI_HAS_CYW43)
  if (s_led_ready)
  {
    cyw43_arch_deinit();
  }
#endif
  s_led_ready = false;
}

/* Switch the LED on or off (only once cli_led_init() succeeded). */
static void cli_led_set(bool on)
{
#if defined(CLI_HAS_CYW43)
  cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on);
#elif defined(PICO_DEFAULT_LED_PIN)
  gpio_put(PICO_DEFAULT_LED_PIN, on);
#else
  (void)on;
#endif
}

static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;

  cli_println(cli, "Resetting the system...");
  s_reset_requested = true;

  return CLI_ERR_QUIT; /* ends the session (no prompt): cli_demo_poll() then resets */
}

static int8_t cmd_calculator(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;
#if CLI_ENABLE_MODE_NAMES
  cli_set_mode_name(cli, APP_MODE_CALCULATOR, "");
  cli_set_mode_name(cli, APP_MODE_ARITHMETIC, "");
#endif
  cli_set_mode(cli, APP_MODE_CALCULATOR);
  return CLI_OK;
}

static int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_mode(cli, APP_MODE_ARITHMETIC);
  return CLI_OK;
}

#if CLI_PARSE_BACKEND == CLI_PARSE_BACKEND_SSCANF
/* sscanf() neither rejects trailing text nor reports a value out of range (C leaves that
 * conversion undefined): the operand is checked first. True for an optional sign and
 * 1 to 10 digits whose value fits in int32_t. */
static bool operand_fits_int32(const char *s)
{
  const char *digits = (*s == '+' || *s == '-') ? s + 1 : s;
  size_t count;
  bool ok;

  while (digits[0] == '0' && digits[1] != '\0')
  {
    digits++; /* leading zeros do not count */
  }
  count = strspn(digits, "0123456789");
  ok = (count > 0U && digits[count] == '\0');
  if (ok && count == 10U)
  {
    ok = (strcmp(digits, (*s == '-') ? "2147483648" : "2147483647") <= 0);
  }
  else if (count > 10U)
  {
    ok = false;
  }
  return ok;
}
#endif

/* Parse one operand with the selected backend: false when it is not a whole number in
 * the int32_t range (nothing is stored then). */
static bool parse_operand(const char *s, int32_t *out)
{
  bool ok;

#if CLI_PARSE_BACKEND == CLI_PARSE_BACKEND_HANDROLLED
  ok = parse_i32(s, out);
#elif CLI_PARSE_BACKEND == CLI_PARSE_BACKEND_STRTOL
  ok = strtol_parse_i32(s, out);
#else
  ok = operand_fits_int32(s) && (cli_sscanf(s, "%" SCNd32, out) == 1);
#endif

  return ok;
}

static int8_t cmd_add(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  int8_t rc = CLI_ERR;

  if (argc < 3 || argc > 4)
  {
    cli_error(cli, "Usage: add <a> <b>  or  add <a> + <b>");
  }
  else if (argc == 4 && strcmp(argv[2], "+") != 0)
  {
    cli_error(cli, "Usage: add <a> + <b>");
  }
  else
  {
    int32_t a = 0;
    int32_t b = 0;
    const char *rhs = (argc == 4) ? argv[3] : argv[2];

    if (!parse_operand(argv[1], &a) || !parse_operand(rhs, &b))
    {
      cli_error(cli, "Invalid number");
    }
    else if ((b > 0 && a > INT32_MAX - b) || (b < 0 && a < INT32_MIN - b))
    {
      cli_error(cli, "Result out of range");
    }
    else
    {
      cli_println(cli, "%" PRId32, a + b);
      rc = CLI_OK;
    }
  }

  return rc;
}

static int8_t cmd_sub(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  int8_t rc = CLI_ERR;

  if (argc < 3 || argc > 4)
  {
    cli_error(cli, "Usage: sub <a> <b>");
  }
  else if (argc == 4 && strcmp(argv[2], "-") != 0)
  {
    cli_error(cli, "Usage: sub <a> - <b>");
  }
  else
  {
    int32_t a = 0;
    int32_t b = 0;
    const char *rhs = (argc == 4) ? argv[3] : argv[2];

    if (!parse_operand(argv[1], &a) || !parse_operand(rhs, &b))
    {
      cli_error(cli, "Invalid number");
    }
    else if ((b < 0 && a > INT32_MAX + b) || (b > 0 && a < INT32_MIN + b))
    {
      cli_error(cli, "Result out of range");
    }
    else
    {
      cli_println(cli, "%" PRId32, a - b);
      rc = CLI_OK;
    }
  }

  return rc;
}

static void cli_register_commands(cli_struct_t *cli)
{
  cli_cmd_handle_t h_clear;
  cli_cmd_handle_t h_show;
  cli_cmd_handle_t h_calc;
  cli_cmd_handle_t h_arith;

  cli_register_command(cli, CLI_CMD_BUILTIN, "exit", cli_cmd_builtin_exit, CLI_PRIV_USER,
                       CLI_MODE_ANY, "Exit Context");
  cli_register_command(cli, CLI_CMD_ROOT, "quit", cli_cmd_builtin_quit, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Quit Session");
  cli_register_command(cli, CLI_CMD_ROOT, "logout", cli_cmd_builtin_quit, CLI_PRIV_USER,
                       CLI_MODE_ANY, "Log out");

  cli_register_command(cli, CLI_CMD_BUILTIN, "help", cli_cmd_builtin_help, CLI_PRIV_USER,
                       CLI_MODE_ANY, "Show commands");
#if CLI_ENABLE_HISTORY
  cli_register_command(cli, CLI_CMD_BUILTIN, "history", cli_cmd_builtin_history, CLI_PRIV_USER,
                       CLI_MODE_ANY, "Command history");
#endif

  h_clear = cli_register_command(cli, CLI_CMD_BUILTIN, "clear", cli_cmd_builtin_clear_screen,
                                 CLI_PRIV_USER, CLI_MODE_ANY, "Clear screen");
  (void)h_clear;

#if CLI_ENABLE_ALIASES
  cli_cmd_add_alias(cli, h_clear, "cls");
#endif

  h_show = cli_register_command(cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER, CLI_MODE_ANY,
                                "Show info");

  cli_register_command(cli, h_show, "version", cmd_show_version, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Version");

  cli_register_command(cli, CLI_CMD_ROOT, "led", cmd_led, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Set LED state (on/off)");

  cli_register_command(cli, CLI_CMD_ROOT, "reboot", cmd_reboot, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Reset the system");

  h_calc = cli_register_command(cli, CLI_CMD_ROOT, "calc", cmd_calculator, CLI_PRIV_USER,
                                CLI_MODE_ANY, "Enter calc menu");
  h_arith = cli_register_command(cli, h_calc, "arith", cmd_arithmetic, CLI_PRIV_USER,
                                 CLI_MODE_ANY, "Enter arithmetic submenu");
  cli_register_command(cli, h_arith, "add", cmd_add, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Add two numbers (add <a> <b>)");
  cli_register_command(cli, h_arith, "sub", cmd_sub, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Subtract two numbers (sub <a> <b>)");
}

static uint32_t pico_now_sec(void *ctx)
{
  (void)ctx;
  return (uint32_t)(time_us_64() / 1000000ULL);
}
