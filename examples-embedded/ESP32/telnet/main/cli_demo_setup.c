#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#if CONFIG_CLI_LED_TYPE_WS2812
#include "led_strip.h"
#else
#include "driver/gpio.h"
#endif
#include "cli.h"
#include "cli_version.h"
#include "cli_args_parse.h"
#include "cli_transport_telnet.h"
#include "cli_demo_setup.h"
#include "wifi_conn_mgr_cli.h"

/* Built-in LED: menuconfig "OpenLibCLI Telnet Demo Configuration" (type and GPIO). The
 * defaults follow the target's common dev board:
 *   ESP32 DevKitC           → plain LED on GPIO2
 *   ESP32-C3/C6 DevKitM     → WS2812 RGB LED on GPIO8
 *   ESP32-S3 DevKitC-1      → WS2812 RGB LED on GPIO48 (GPIO38 on v1.1 boards)
 */
#define CLI_LED_GPIO CONFIG_CLI_LED_GPIO

#if CONFIG_CLI_LED_TYPE_WS2812
/* Level (0-255) of each colour of the RGB LED when on: a dim white, as full level glares
 * at close range. */
#define CLI_LED_RGB_LEVEL 32U
#endif

#ifndef CLI_MAX_COMMANDS
#define CLI_MAX_COMMANDS 20
#endif

#define CLI_PARSE_BACKEND_HANDROLLED 1
#define CLI_PARSE_BACKEND_STRTOL 2
#define CLI_PARSE_BACKEND_SSCANF 3

#define CLI_PARSE_BACKEND CLI_PARSE_BACKEND_HANDROLLED

#define CLI_DEMO_BANNER_TELNET                                       \
  "************************************************************\r\n" \
  "*         OpenLibCLI  --  Telnet (WiFi) on ESP32          *\r\n"  \
  "*      Pure-C, 100% Static Allocation CLI Engine           *\r\n" \
  "************************************************************"

#define APP_MODE_CALCULATOR (CLI_MODE_USER_BASE)
#define APP_MODE_ARITHMETIC (CLI_MODE_USER_BASE + 1)

typedef struct
{
  uint32_t session_id;
  uint32_t rx_packets;
  uint32_t tx_packets;
} demo_app_data_t;

static demo_app_data_t s_app;
static cli_struct_t s_cli;
static cli_cmd_struct_t s_cmd_pool[CLI_MAX_COMMANDS];
static uint32_t s_session_id = 0;

/* The session's Telnet connection: OpenTelnet's (libs/opentelnet) on its socket port, made
 * the engine's transport by libs/cli_transport_telnet. */
static cli_transport_telnet_t s_telnet;
static cli_transport_struct_t s_transport;
static otelnet_socket_conn_t *s_conn = NULL;

static bool s_initialised = false;
static bool s_reset_requested = false; /* set by 'reboot': cli_demo_poll() restarts the chip */

static bool s_led_initialised = false;
static bool s_led_ready = false; /* the LED could be set up: 'led' drives it */
#if CONFIG_CLI_LED_TYPE_WS2812
static led_strip_handle_t s_led_strip = NULL;
#endif

static bool cli_led_init(void);
static bool cli_led_set(bool on);

static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd,
                               cli_argc_t argc, const char *argv[]);
static int8_t cmd_led(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[]);
static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd,
                         cli_argc_t argc, const char *argv[]);
static int8_t cmd_calculator(cli_struct_t *cli, const char *cmd,
                             cli_argc_t argc, const char *argv[]);
static int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd,
                             cli_argc_t argc, const char *argv[]);
static int8_t cmd_add(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[]);
static int8_t cmd_sub(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[]);
static void cli_register_commands(cli_struct_t *cli, wifi_conn_mgr_t *wifi);

static uint32_t esp_now_sec(void *ctx);

void cli_demo_setup(otelnet_socket_conn_t *conn, wifi_conn_mgr_t *wifi)
{
  cli_platform_struct_t platform;
  otelnet_io_t io;

  cli_demo_shutdown();

  /* Prepared once, with the first session: the LED keeps the state a previous user left
   * it in. */
  if (!s_led_initialised)
  {
    s_led_ready = cli_led_init();
    s_led_initialised = true;
  }

  memset(&platform, 0, sizeof(platform));
  platform.now_sec = esp_now_sec;
  platform.now_sec_ctx = NULL;

  s_conn = conn;
  otelnet_socket_attach(conn, &s_telnet.srv.t, &io);
  (void)cli_transport_telnet_init(&s_telnet, &s_transport, &io);
  (void)otelnet_server_negotiate(&s_telnet.srv);

  cli_init(&s_cli, "ESP32", &s_transport, &platform,
           s_cmd_pool, sizeof(s_cmd_pool) / sizeof(s_cmd_pool[0]));
  /* The client's window width (NAWS) goes to the line editor, also after a resize. */
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  cli_register_commands(&s_cli, wifi);

  cli_set_ansi_supported(&s_cli, true);
  /* 'exit' / 'quit' and the idle timeout restart the banner and login on the same
   * connection. */
  cli_set_exit_root_policy(&s_cli, CLI_EXIT_ROOT_POLICY_RESET_SESSION);
  cli_set_quit_policy(&s_cli, CLI_QUIT_POLICY_RESET_SESSION);
  cli_set_idle_timeout(&s_cli, 60);
  cli_set_idle_timeout_mode(&s_cli, CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION);
  /* Too many failed logins lock input for a while instead of closing the connection. */
  cli_set_auth_failure_mode(&s_cli, CLI_AUTH_FAILURE_MODE_LOCKOUT);

  s_session_id++;
  memset(&s_app, 0, sizeof(s_app));
  s_app.session_id = s_session_id;
  s_app.rx_packets = 12345U;
  s_app.tx_packets = 11000U;
  cli_set_userdata(&s_cli, &s_app);

#if CLI_ENABLE_BANNER
  cli_set_banner(&s_cli, CLI_DEMO_BANNER_TELNET);
#endif

#if CLI_ENABLE_AUTH
  cli_set_enable_secret(&s_cli, "cisco");
  cli_add_user(&s_cli, "admin", "admin", CLI_PRIV_PRIVILEGED);
  cli_require_authorization(&s_cli, true);
#endif

#if CLI_ENABLE_MODE_NAMES
  cli_set_mode_name(&s_cli, CLI_MODE_CONFIG, "config");
#endif

  s_initialised = true;
  cli_start(&s_cli);
}

void cli_demo_poll(void)
{
  if (s_initialised)
  {
    /* Process CLI engine (it takes the client's input through the transport) */
    if (cli_session_engine(&s_cli) != CLI_OK)
    {
      cli_demo_shutdown();
      if (s_reset_requested)
      {
        /* 'reboot' ended the session: restart once its reply and the close have left. */
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
      }
    }
  }
}

void cli_demo_shutdown(void)
{
  if (s_initialised)
  {
    cli_done(&s_cli);
    if (s_conn != NULL)
    {
      otelnet_socket_close(s_conn);
      s_conn = NULL;
    }
    s_initialised = false;
  }
}

uint8_t cli_demo_is_running(void)
{
  return s_initialised ? 1U : 0U;
}

/* ---- Command handlers ---- */

static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd,
                               cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_println(cli, "OpenLibCLI Library version: %s", CLI_VERSION_STRING);
  cli_println(cli, "Platform   : ESP32 (ESP-IDF, Telnet over WiFi)");
  cli_println(cli, "Transports : Telnet (TCP :2323 via BSD sockets)");
  return CLI_OK;
}

static int8_t cmd_led(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[])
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
  else if (!s_led_ready || !cli_led_set(strcmp(argv[1], "on") == 0))
  {
    cli_error(cli, "LED not available");
    rc = CLI_ERR;
  }
  else
  {
    cli_println(cli, "LED turned %s", argv[1]);
  }
  return rc;
}

/* Set up the built-in LED, switched off; false when it cannot be driven. */
static bool cli_led_init(void)
{
#if CONFIG_CLI_LED_TYPE_WS2812
  const led_strip_config_t strip_config = {
      .strip_gpio_num = CLI_LED_GPIO,
      .max_leds = 1,
      .led_model = LED_MODEL_WS2812,
      .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
  };
  const led_strip_rmt_config_t rmt_config = {
      .clk_src = RMT_CLK_SRC_DEFAULT,
      .resolution_hz = 10U * 1000U * 1000U, /* 0.1 us steps for the WS2812 bit timing */
  };
  bool ready = (led_strip_new_rmt_device(&strip_config, &rmt_config, &s_led_strip) == ESP_OK);

  if (ready)
  {
    ready = (led_strip_clear(s_led_strip) == ESP_OK);
  }
#else
  bool ready = (gpio_reset_pin(CLI_LED_GPIO) == ESP_OK) &&
               (gpio_set_direction(CLI_LED_GPIO, GPIO_MODE_OUTPUT) == ESP_OK) &&
               (gpio_set_level(CLI_LED_GPIO, 0) == ESP_OK);
#endif

  return ready;
}

/* Switch the built-in LED on or off; false when that failed. */
static bool cli_led_set(bool on)
{
#if CONFIG_CLI_LED_TYPE_WS2812
  esp_err_t err;

  if (on)
  {
    err = led_strip_set_pixel(s_led_strip, 0, CLI_LED_RGB_LEVEL, CLI_LED_RGB_LEVEL, CLI_LED_RGB_LEVEL);
    if (err == ESP_OK)
    {
      err = led_strip_refresh(s_led_strip);
    }
  }
  else
  {
    err = led_strip_clear(s_led_strip);
  }
#else
  esp_err_t err = gpio_set_level(CLI_LED_GPIO, on ? 1U : 0U);
#endif

  return (err == ESP_OK);
}

static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd,
                         cli_argc_t argc, const char *argv[])
{
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_println(cli, "Resetting the system...");
  s_reset_requested = true;
  return CLI_ERR_QUIT; /* ends the session (no prompt): cli_demo_poll() then restarts */
}

static int8_t cmd_calculator(cli_struct_t *cli, const char *cmd,
                             cli_argc_t argc, const char *argv[])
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

static int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd,
                             cli_argc_t argc, const char *argv[])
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

static int8_t cmd_add(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[])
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

static int8_t cmd_sub(cli_struct_t *cli, const char *cmd,
                      cli_argc_t argc, const char *argv[])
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

static void cli_register_commands(cli_struct_t *cli, wifi_conn_mgr_t *wifi)
{
  cli_cmd_handle_t h_clear;
  cli_cmd_handle_t h_show;
  cli_cmd_handle_t h_calc;
  cli_cmd_handle_t h_arith;

  cli_register_command(cli, CLI_CMD_BUILTIN, "exit",
                       cli_cmd_builtin_exit, CLI_PRIV_USER, CLI_MODE_ANY, "Exit Context");
  cli_register_command(cli, CLI_CMD_ROOT, "quit",
                       cli_cmd_builtin_quit, CLI_PRIV_USER, CLI_MODE_ANY, "Quit Session");
  cli_register_command(cli, CLI_CMD_ROOT, "logout",
                       cli_cmd_builtin_quit, CLI_PRIV_USER, CLI_MODE_ANY, "Log out");
  cli_register_command(cli, CLI_CMD_BUILTIN, "help",
                       cli_cmd_builtin_help, CLI_PRIV_USER, CLI_MODE_ANY, "Show commands");
#if CLI_ENABLE_HISTORY
  cli_register_command(cli, CLI_CMD_BUILTIN, "history",
                       cli_cmd_builtin_history, CLI_PRIV_USER, CLI_MODE_ANY, "Command history");
#endif
  h_clear = cli_register_command(cli, CLI_CMD_BUILTIN, "clear", cli_cmd_builtin_clear_screen,
                                 CLI_PRIV_USER, CLI_MODE_ANY, "Clear screen");
  (void)h_clear;

  h_show = cli_register_command(cli, CLI_CMD_ROOT, "show",
                                NULL, CLI_PRIV_USER, CLI_MODE_ANY, "Show info");
  cli_register_command(cli, h_show, "version",
                       cmd_show_version, CLI_PRIV_USER, CLI_MODE_ANY, "Version");
  (void)wifi_conn_mgr_cli_register(cli, h_show, wifi);

  cli_register_command(cli, CLI_CMD_ROOT, "led",
                       cmd_led, CLI_PRIV_USER, CLI_MODE_ANY, "Set LED state (on/off)");
  cli_register_command(cli, CLI_CMD_ROOT, "reboot",
                       cmd_reboot, CLI_PRIV_USER, CLI_MODE_ANY, "Reset the system");

  h_calc = cli_register_command(cli, CLI_CMD_ROOT, "calc",
                                cmd_calculator, CLI_PRIV_USER, CLI_MODE_ANY, "Enter calc menu");
  h_arith = cli_register_command(cli, h_calc, "arith",
                                 cmd_arithmetic, CLI_PRIV_USER, CLI_MODE_ANY, "Enter arithmetic submenu");
  cli_register_command(cli, h_arith, "add",
                       cmd_add, CLI_PRIV_USER, CLI_MODE_ANY, "Add two numbers (add <a> <b>)");
  cli_register_command(cli, h_arith, "sub",
                       cmd_sub, CLI_PRIV_USER, CLI_MODE_ANY, "Subtract two numbers (sub <a> <b>)");
}

static uint32_t esp_now_sec(void *ctx)
{
  (void)ctx;
  return (uint32_t)(esp_timer_get_time() / 1000000ULL);
}