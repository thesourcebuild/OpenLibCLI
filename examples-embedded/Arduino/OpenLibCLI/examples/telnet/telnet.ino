/**
 * @file telnet.ino
 * @brief Arduino Telnet server sketch for OpenLibCLI.
 *
 * This sketch is self-contained: it starts WiFi station mode, accepts one
 * Telnet client at a time, wires client I/O into the CLI transport, and runs
 * the CLI session lifecycle directly.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#if defined(ARDUINO)

/* The boards with a wifi_conn_mgr port: the Arduino ESP32 core 3.0 or later, arduino-pico on
 * the Pico W / Pico 2 W, and the UNO R4 WiFi. */
#if !(defined(ARDUINO_ARCH_ESP32) || (defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)) || \
      defined(ARDUINO_UNOWIFIR4))
#error "The Telnet sketch runs on an ESP32 (Arduino ESP32 core 3.0 or later), a Pico W / Pico 2 W (arduino-pico) or an UNO R4 WiFi."
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <Arduino.h>
#include <string.h>
#include <inttypes.h>
#if defined(USE_TINYUSB)
/* Adafruit TinyUSB stack (RP2040 "USB Stack: Adafruit TinyUSB"): Serial comes from its
 * library, which is linked only when the sketch includes it. */
#include <Adafruit_TinyUSB.h>
#endif

#if defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h> /* UNO R4 WiFi: WiFi through the board's ESP32-S3 module */
#else
#include <WiFi.h>
#endif

//>! UNCOMMENT:: If you want to use your own configuration 'cli_config' present in your sketch dir.
// Note: The use of "" instead of <> 
// #include "cli_config.h"

#include <cli_version.h>
#include <cli.h>
#include <utils/cli_args_parse.h>

/* OpenTelnet (a copy of libs/opentelnet's src/, made by
 * scripts/package-helpers/sync_arduino_lib.ps1): the Telnet protocol and its Arduino port,
 * with one session at a time; and the Telnet transport over it (libs/cli_transport_telnet). */
#include "src/opentelnet/otelnet_arduino.h"
#include "src/opentelnet/cli_transport_telnet.h"

/* The WiFi connection manager (a copy of libs/wifi_conn_mgr, made by
 * scripts/package-helpers/sync_arduino_lib.ps1). */
#include "src/wifi_conn_mgr/wifi_conn_mgr.h"
#include "src/wifi_conn_mgr/wifi_conn_mgr_cli.h"
#include "src/wifi_conn_mgr/wifi_conn_mgr_arduino.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/
#ifndef CLI_MAX_COMMANDS
#define CLI_MAX_COMMANDS 15 /* every command below, 'clear' and 'show wifi' included */
#endif

/** Uncomment exactly one: */
#define CLI_PARSE_BACKEND_HANDROLLED  1
#define CLI_PARSE_BACKEND_STRTOL      2
#define CLI_PARSE_BACKEND_SSCANF      3

/** Select active backend here: */
#define CLI_PARSE_BACKEND  CLI_PARSE_BACKEND_HANDROLLED

/* 'add <a> + <b>' is four words: it needs CLI_MAX_ARGS >= 5 (the AVR profile allows 3). */
#if CLI_MAX_ARGS >= 5
#define CLI_DEMO_ADD_USAGE "Usage: add <a> <b>  or  add <a> + <b>"
#define CLI_DEMO_SUB_USAGE "Usage: sub <a> <b>  or  sub <a> - <b>"
#else
#define CLI_DEMO_ADD_USAGE "Usage: add <a> <b>"
#define CLI_DEMO_SUB_USAGE "Usage: sub <a> <b>"
#endif

/** @brief LED the led command drives: the board's LED_BUILTIN, or a fallback pin. */
#if defined(ARDUINO_ARCH_STM32)
  /* STM32duino defines LED_BUILTIN for every board: an unconnected pin (PNUM_NOT_DEFINED)
   * on a generic one, which then gets PA5 (the Nucleo-64 LED). */
  #define LED_PIN ((LED_BUILTIN != PNUM_NOT_DEFINED) ? LED_BUILTIN : PA5)
#elif defined(STM32) || defined(STM32F1)
  #define LED_PIN PA5   // STM32 Nucleo F103RB: LED on GPIOA pin 5
#elif (defined(ESP32) || defined(ARDUINO_ARCH_ESP32)) && defined(LED_BUILTIN)
  #define LED_PIN LED_BUILTIN // the board's LED; digitalWrite() also drives an RGB one (S3/C3/C6 DevKits)
#elif defined(ESP32) || defined(ARDUINO_ARCH_ESP32) || defined(ESP8266) || defined(ARDUINO_ARCH_ESP8266)
  #define LED_PIN 2    // ESP32/ESP8266 Dev Module: LED on GPIO2
#else
  #ifndef LED_BUILTIN
  #define LED_BUILTIN 13
  #endif
  #define LED_PIN LED_BUILTIN
#endif

/** @brief Pin levels that light and clear the LED. The Blue Pill and Black Pill boards and the
 * ESP8266 modules (GPIO2) wire it from 3.3 V to the pin: a low pin lights it. */
#if defined(ARDUINO_ARCH_ESP8266) ||                                                          \
    defined(ARDUINO_BLUEPILL_F103C6) || defined(ARDUINO_BLUEPILL_F103C8) ||                   \
    defined(ARDUINO_BLUEPILL_F103CB) || defined(ARDUINO_BLACKPILL_F103C8) ||                   \
    defined(ARDUINO_BLACKPILL_F103CB) || defined(ARDUINO_BLACKPILL_F303CC) ||                  \
    defined(ARDUINO_BLACKPILL_F401CC) || defined(ARDUINO_BLACKPILL_F401CE) ||                  \
    defined(ARDUINO_BLACKPILL_F411CE) || defined(ARDUINO_BLACKPILL_F411CE_8M)
  #define LED_LEVEL_ON  LOW
  #define LED_LEVEL_OFF HIGH
#else
  #define LED_LEVEL_ON  HIGH
  #define LED_LEVEL_OFF LOW
#endif

#ifndef CLI_WIFI_SSID
#define CLI_WIFI_SSID "YOUR_WIFI_SSID"
#endif

#ifndef CLI_WIFI_PASSWORD
#define CLI_WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#endif

#ifndef CLI_TELNET_PORT
#define CLI_TELNET_PORT 2323U
#endif

/* The server and its connections are OpenTelnet's Arduino port (src/opentelnet/otelnet_arduino.h):
 * it begins listening once WiFi is connected (again every OTELNET_ARDUINO_SERVER_RETRY_MS
 * while begin() doesn't take, as on an UNO R4 whose module didn't answer), and gives each
 * client no Nagle delay and TCP keepalive (60 s idle, 3 probes 10 s apart, on the ESP32 and
 * the Pico W), so a client that vanished is dropped and the server is free for the next. */

#define CLI_STATS_PERIOD_MS 1000UL

/** @brief Serial line speed used by the Arduino demo. */
#define CLI_BAUD_RATE (115200UL)

/** @brief Maximum time to wait for USB CDC serial to attach. */
#define USB_WAIT_MS (3000UL)

/** @brief 1 where the board's core offers a reset for 'reboot' (see board_reset()). */
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266) || defined(ARDUINO_ARCH_MBED) ||  \
    defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_RP2350) || defined(ARDUINO_ARCH_STM32) || \
    defined(__arm__)
  #define DEMO_HAS_BOARD_RESET 1
#else
  #define DEMO_HAS_BOARD_RESET 0
#endif

/** @brief MOTD banner displayed by the Arduino telnet demo session. */
#define CLI_DEMO_BANNER_TELNET                                                                     \
  "************************************************************\r\n"                               \
  "*             OpenLibCLI  --  Telnet Transport             *\r\n"                                \
  "*         Pure-C, 100% Static Allocation CLI Engine        *\r\n"                               \
  "************************************************************"

/** @brief Calculator mode. */
#define APP_MODE_CALCULATOR (CLI_MODE_USER_BASE)

/** @brief Arithmetic sub-menu mode. It will be sub-menu(child) of APP_MODE_CALCULATOR */
#define APP_MODE_ARITHMETIC (CLI_MODE_USER_BASE + 1)

/*=======================================================================================
 * Private Types
 *=======================================================================================*/

typedef struct {
  uint32_t session_id;
  uint32_t rx_packets;
  uint32_t tx_packets;
} demo_app_data_t;

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

static WiFiServer s_telnet_server((uint16_t)CLI_TELNET_PORT);
static otelnet_arduino_server_t s_server; /* one session at a time, around s_telnet_server */
static otelnet_arduino_conn_t s_conn;     /* the session's connection */
static bool s_client_active = false;

/* The WiFi connection, owned by the manager: joins, backoff, recovery and radio restarts. */
static wifi_conn_mgr_t s_wifi;
static uint32_t s_session_restarts = 0; /* the radio-restart count when the session began */
static bool s_led_on = false;           /* the state the led command left the LED in */

static demo_app_data_t s_app;
static cli_struct_t s_cli;
static cli_cmd_struct_t s_cmd_pool[CLI_MAX_COMMANDS];
static cli_transport_telnet_t s_telnet; /* the connection as the engine's transport */
static cli_transport_struct_t s_transport;
static uint32_t s_session_id = 0;
#if DEMO_HAS_BOARD_RESET
static bool s_reset_requested = false; /* set by 'reboot': telnet_demo_poll() resets the board */
#endif

#if CLI_ENABLE_TIMMING_STATS
static uint32_t s_last_stats_ms = 0;
#endif

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/
static uint32_t wifi_radio_restarts(void);
static void wifi_event(void *user, const wifi_conn_mgr_event_t *event);
static void telnet_server_poll(void);

static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_led(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_calculator(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_add(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static int8_t cmd_sub(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]);
static void cli_register_commands(cli_struct_t *cli);

static void telnet_demo_setup(void);
static void telnet_demo_poll(void);
static void telnet_demo_shutdown(void);
#if DEMO_HAS_BOARD_RESET
static void board_reset(void);
#endif

static uint32_t arduino_now_sec(void *ctx);
#if CLI_ENABLE_TIMMING_STATS
static uint32_t arduino_micros(void *ctx);
#endif


static bool parse_operand(const char *s, int32_t *out);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void setup(void) {
  Serial.begin(CLI_BAUD_RATE);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LED_LEVEL_OFF);

  uint32_t t0 = (uint32_t)millis();
  while (!Serial && (millis() - t0) < USB_WAIT_MS) {
    ;
  }

  Serial.println();
  Serial.println("OpenLibCLI Arduino Telnet demo");

  otelnet_arduino_init(&s_conn);
  otelnet_arduino_server_init(&s_server, &s_telnet_server);

  wifi_conn_mgr_port_t port;
  wifi_conn_mgr_config_t config;

  wifi_conn_mgr_config_defaults(&config);
#if defined(ARDUINO_UNOWIFIR4)
  /* Every status read is a serial round trip to the WiFi module. */
  config.poll_period_ms = 250U;
#endif
  /* The port first: it sets the core up (and, on ESP32, sees the first STA_START). */
  if (!wifi_conn_mgr_arduino_port(&port) ||
      !wifi_conn_mgr_init(&s_wifi, &port, &config, CLI_WIFI_SSID, CLI_WIFI_PASSWORD)) {
    Serial.println("WiFi manager could not start.");
  } else {
    wifi_conn_mgr_set_event_cb(&s_wifi, wifi_event, NULL);
#if !defined(ARDUINO_UNOWIFIR4)
    /* The boot bring-up (WiFiS3 has no mode(): its begin() selects station mode). */
    WiFi.mode(WIFI_STA);
#endif
    Serial.print("Connecting to ");
    Serial.print(CLI_WIFI_SSID);
    Serial.println(" ...");
    wifi_conn_mgr_start(&s_wifi); /* the server starts once it is connected */
  }
}

void loop(void) {
  /* Limits its own rate: on most passes it only reads the clock. */
  (void)wifi_conn_mgr_poll(&s_wifi);

  /* Until WiFi connects the server is not started: there is nothing to accept. */
  telnet_server_poll();

  if (s_client_active && (wifi_radio_restarts() != s_session_restarts)) {
    /* A radio restart since the session began: its connection is gone, so the session ends
     * as for a client that disconnects. */
    Serial.println("WiFi radio restarted: ending the session.");
    telnet_demo_shutdown();
  }

  if (s_client_active) {
    /* Ends the session (and the connection) when the client went away or the session
     * stopped itself (e.g. a write to the client failed). */
    telnet_demo_poll();

#if CLI_ENABLE_TIMMING_STATS
    if (s_client_active) {
      uint32_t now_ms = (uint32_t)millis();
      if ((now_ms - s_last_stats_ms) >= CLI_STATS_PERIOD_MS) {
        cli_tick_stats_struct_t stats;
        cli_tick_stats_get(&s_cli, &stats);
        Serial.print("poll us  min=");
        Serial.print(stats.min_us);
        Serial.print("  max=");
        Serial.print(stats.max_us);
        Serial.print("  avg=");
        Serial.print(stats.avg_us);
        Serial.print("  n=");
        Serial.println(stats.count);
        s_last_stats_ms = now_ms;
      }
    }
#endif
  }
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* The manager's radio-restart count. */
static uint32_t wifi_radio_restarts(void) {
  wifi_conn_mgr_status_t status;

  wifi_conn_mgr_get_status(&s_wifi, &status);

  return status.counters.radio_restarts;
}

/* The Telnet server (OpenTelnet's): it listens while WiFi is connected, bound to any address,
 * so it keeps listening across reconnections. A client that comes while the session's client
 * is still connected is turned away; one that comes after it has gone takes the session over
 * (the port has then closed the old connection, and the new client is on s_conn). */
static void telnet_server_poll(void) {
  switch (otelnet_arduino_server_poll(&s_server, wifi_conn_mgr_is_connected(&s_wifi), &s_conn)) {
    case OTELNET_ARDUINO_LISTENING:
      Serial.print("Telnet server listening on port ");
      Serial.println((uint16_t)CLI_TELNET_PORT);
      break;
    case OTELNET_ARDUINO_NOT_LISTENING:
      Serial.println("Telnet server did not start: trying again shortly.");
      break;
    case OTELNET_ARDUINO_CONNECTED:
      if (s_client_active) {
        cli_done(&s_cli); /* the old session; its connection is already closed */
      }
      telnet_demo_setup();
      s_client_active = true;
      s_session_restarts = wifi_radio_restarts();
      Serial.println("Telnet client connected.");
      break;
    case OTELNET_ARDUINO_REFUSED:
      Serial.println("Rejected second Telnet client.");
      break;
    default:
      /* Nothing new. */
      break;
  }
}

/* The manager's events: the log line, the address once connected, and what a radio restart
 * undoes. Runs inside wifi_conn_mgr_poll(), in loop(). */
static void wifi_event(void *user, const wifi_conn_mgr_event_t *event) {
  (void)user;
  Serial.print("WIFI ");
  Serial.print(wifi_conn_mgr_event_name(event->id));
  if (event->reason != WIFI_CONN_MGR_REASON_NONE) {
    Serial.print(" reason=");
    Serial.print(wifi_conn_mgr_reason_name(event->reason));
  }
  if (event->id == WIFI_CONN_MGR_EVENT_FAILED) {
    Serial.print(" code=");
    Serial.print((long)event->raw);
    Serial.print(" retry_ms=");
    Serial.print((unsigned long)event->retry_ms);
  }
  Serial.println();

  switch (event->id) {
    case WIFI_CONN_MGR_EVENT_CONNECTED:
      Serial.print("WiFi connected. IP: ");
      Serial.println(WiFi.localIP());
      break;
    case WIFI_CONN_MGR_EVENT_RADIO_RESTARTED:
#if defined(ARDUINO_UNOWIFIR4)
      /* +SOFTRESETWIFI deleted the server on the module, and begin() does nothing while the
       * library still holds its old socket: end() lets it go, so loop() begins the server
       * again once connected. */
      s_telnet_server.end();
#endif
      /* On the Pico W the LED is a pin of the WiFi chip, which the restart powered off. */
      digitalWrite(LED_PIN, s_led_on ? LED_LEVEL_ON : LED_LEVEL_OFF);
      break;
    default:
      /* Logged only. */
      break;
  }
}


static int8_t cmd_show_version(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;

  cli_println(cli, "OpenLibCLI Library version: %s", CLI_VERSION_STRING);
  cli_println(cli, "Platforms   : Linux / macOS / Windows / Embedded");
  cli_println(cli, "Transports  : Telnet, TCP, UDP, Serial (UART, stdin/stdout), pipe");
  return CLI_OK;
}

static int8_t cmd_led(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  int8_t rc = CLI_OK;

  if (argc < 2) {
    cli_println(cli, "Usage: led <on|off>");
    rc = CLI_ERR;
  } else if (strcmp(argv[1], "on") == 0) {
    s_led_on = true;
    digitalWrite(LED_PIN, LED_LEVEL_ON);
    cli_println(cli, "LED turned on");
  } else if (strcmp(argv[1], "off") == 0) {
    s_led_on = false;
    digitalWrite(LED_PIN, LED_LEVEL_OFF);
    cli_println(cli, "LED turned off");
  } else {
    cli_println(cli, "Invalid state. Use 'on' or 'off'");
    rc = CLI_ERR;
  }

  return rc;
}

static int8_t cmd_reboot(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  int8_t rc = CLI_ERR_QUIT; /* ends the session (no prompt): telnet_demo_poll() then resets */

#if DEMO_HAS_BOARD_RESET
  cli_println(cli, "Resetting the system...");
  s_reset_requested = true;
#else
  cli_println(cli, "Reset not supported on this platform");
  rc = CLI_ERR;
#endif

  return rc;
}

int8_t cmd_calculator(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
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

int8_t cmd_arithmetic(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  (void)argc;
  (void)argv;
  cli_set_mode(cli, APP_MODE_ARITHMETIC);
  return CLI_OK;
}

int8_t cmd_add(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  int8_t rc = CLI_ERR;

  if (argc < 3 || argc > 4) {
    cli_println(cli, CLI_DEMO_ADD_USAGE);
  } else if (argc == 4 && strcmp(argv[2], "+") != 0) {
    cli_println(cli, "Usage: add <a> + <b>");
  } else {
    int32_t a = 0;
    int32_t b = 0;
    const char *rhs = (argc == 4) ? argv[3] : argv[2];

    if (!parse_operand(argv[1], &a) || !parse_operand(rhs, &b)) {
      cli_error(cli, "Invalid number");
    } else if ((b > 0 && a > INT32_MAX - b) || (b < 0 && a < INT32_MIN - b)) {
      cli_error(cli, "Result out of range");
    } else {
      cli_println(cli, "%" PRId32, a + b);
      rc = CLI_OK;
    }
  }

  return rc;
}

int8_t cmd_sub(cli_struct_t *cli, const char *cmd, cli_argc_t argc, const char *argv[]) {
  (void)cmd;
  int8_t rc = CLI_ERR;

  if (argc < 3 || argc > 4) {
    cli_println(cli, CLI_DEMO_SUB_USAGE);
  } else if (argc == 4 && strcmp(argv[2], "-") != 0) {
    cli_println(cli, "Usage: sub <a> - <b>");
  } else {
    int32_t a = 0;
    int32_t b = 0;
    const char *rhs = (argc == 4) ? argv[3] : argv[2];

    if (!parse_operand(argv[1], &a) || !parse_operand(rhs, &b)) {
      cli_error(cli, "Invalid number");
    } else if ((b < 0 && a > INT32_MAX + b) || (b > 0 && a < INT32_MIN + b)) {
      cli_error(cli, "Result out of range");
    } else {
      cli_println(cli, "%" PRId32, a - b);
      rc = CLI_OK;
    }
  }

  return rc;
}

static void cli_register_commands(cli_struct_t *cli) {
  cli_cmd_handle_t h_clear;
  cli_cmd_handle_t h_show;
  cli_cmd_handle_t h_calc;
  cli_cmd_handle_t h_arith;

  cli_register_command(cli, CLI_CMD_BUILTIN, "exit", cli_cmd_builtin_exit, CLI_PRIV_USER,
                  CLI_MODE_ANY, "Exit");
  cli_register_command(cli, CLI_CMD_ROOT, "quit", cli_cmd_builtin_quit, CLI_PRIV_USER, CLI_MODE_ANY,
                  "Quit");
  cli_register_command(cli, CLI_CMD_ROOT, "logout", cli_cmd_builtin_quit, CLI_PRIV_USER,
                  CLI_MODE_ANY, "Log out");

  cli_register_command(cli, CLI_CMD_BUILTIN, "help", cli_cmd_builtin_help, CLI_PRIV_USER,
                  CLI_MODE_ANY, "Help");
#if CLI_ENABLE_HISTORY
  cli_register_command(cli, CLI_CMD_BUILTIN, "history", cli_cmd_builtin_history, CLI_PRIV_USER,
                  CLI_MODE_ANY, "History");
#endif

//>! Uncomment on ANSI/VT100 compatabile terminal like PuTTY
  if (cli->ansi_supported == true) {
    h_clear = cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("clear"), cli_cmd_builtin_clear_screen,
                              CLI_PRIV_USER, CLI_MODE_ANY, CLI_STR("Clear screen"));
    (void)h_clear; /* used only for the alias */

#if CLI_ENABLE_ALIASES
    cli_cmd_add_alias(cli, h_clear, "cls");
#endif
  }

  h_show = cli_register_command(cli, CLI_CMD_ROOT, "show", NULL, CLI_PRIV_USER,
                                                  CLI_MODE_ANY, "Show info");
  cli_register_command(cli, h_show, "version", cmd_show_version, CLI_PRIV_USER, CLI_MODE_ANY,
                       "Version");
  (void)wifi_conn_mgr_cli_register(cli, h_show, &s_wifi);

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

static void telnet_demo_setup(void) {
  cli_platform_struct_t platform;
  otelnet_io_t io;

  otelnet_arduino_attach(&s_conn, &s_telnet.srv.t, &io);
  (void)cli_transport_telnet_init(&s_telnet, &s_transport, &io);
  (void)otelnet_server_negotiate(&s_telnet.srv);

  memset(&platform, 0, sizeof(platform));
  platform.now_sec = arduino_now_sec;
  platform.now_sec_ctx = NULL;
#if CLI_ENABLE_TIMMING_STATS
  platform.micros = arduino_micros;
  platform.micros_ctx = NULL;
#endif

  cli_init(&s_cli, "router", &s_transport, &platform, s_cmd_pool, (sizeof(s_cmd_pool) / sizeof(s_cmd_pool[0])));
  /* The client's window width (NAWS) goes to the line editor, also after a resize. */
  cli_transport_telnet_set_session(&s_telnet, &s_cli);

  /* Telnet clients (PuTTY, telnet) are ANSI/VT100 terminals: cursor-key editing, 'clear'. */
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
  s_app.rx_packets = 12345;
  s_app.tx_packets = 11000;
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

  cli_register_commands(&s_cli);

  cli_start(&s_cli);
}

static void telnet_demo_poll(void) {
  if (otelnet_arduino_connected(&s_conn)) {
    if (cli_session_engine(&s_cli) != CLI_OK) {
      telnet_demo_shutdown();
#if DEMO_HAS_BOARD_RESET
      if (s_reset_requested) {
        /* 'reboot' ended the session: reset once its reply and the close have left. */
        delay(100);
        board_reset(); /* does not return */
      }
#endif
    }
  } else {
    telnet_demo_shutdown();
  }
}

#if DEMO_HAS_BOARD_RESET
/**
 * @brief Reset the board, with the reset its core offers.
 */
static void board_reset(void) {
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_ESP8266)
  ESP.restart();
#elif defined(ARDUINO_ARCH_MBED)
  NVIC_SystemReset(); /* mbed cores (also the mbed RP2040 one, which defines ARDUINO_ARCH_RP2040) */
#elif defined(ARDUINO_ARCH_RP2040)
  rp2040.reboot(); /* Arduino-Pico core */
#else
  NVIC_SystemReset(); /* RP2350, STM32 and the other Arm cores */
#endif
}
#endif

static void telnet_demo_shutdown(void) {
  /* The session is over: drop the connection too, so the client is not left hanging and
   * the next client is accepted. */
  cli_done(&s_cli);
  otelnet_arduino_close(&s_conn);
  s_client_active = false;
  Serial.println("Telnet session ended.");
}

static uint32_t arduino_now_sec(void *ctx) {
  (void)ctx;
  return (uint32_t)(millis() / 1000UL);
}

#if CLI_ENABLE_TIMMING_STATS
static uint32_t arduino_micros(void *ctx) {
  (void)ctx;
  return (uint32_t)micros();
}
#endif

#if CLI_PARSE_BACKEND == CLI_PARSE_BACKEND_SSCANF
/* sscanf() neither rejects trailing text nor reports a value out of range (C leaves that
 * conversion undefined): the operand is checked first. True for an optional sign and
 * 1 to 10 digits whose value fits in int32_t. */
static bool operand_fits_int32(const char *s) {
  const char *digits = (*s == '+' || *s == '-') ? s + 1 : s;
  size_t count;
  bool ok;

  while (digits[0] == '0' && digits[1] != '\0') {
    digits++; /* leading zeros do not count */
  }
  count = strspn(digits, "0123456789");
  ok = (count > 0U && digits[count] == '\0');
  if (ok && count == 10U) {
    ok = (strcmp(digits, (*s == '-') ? "2147483648" : "2147483647") <= 0);
  } else if (count > 10U) {
    ok = false;
  }
  return ok;
}
#endif

/* Parse one operand with the selected backend: false when it is not a whole number in
 * the int32_t range (nothing is stored then). */
static bool parse_operand(const char *s, int32_t *out) {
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

#endif

/*################################### END OF FILE ######################################*/
