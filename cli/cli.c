/**
 * @file cli.c
 * @brief Core OpenLibCLI engine implementation.
 *
 * 100% static allocation: No malloc, no free, no global mutable state between sessions.
 *
 * This translation unit implements:
 *  - Static command and session pools
 *  - Raw I/O primitives and prompt rendering
 *  - Line editing, history, tokenisation, and tab-completion
 *  - Pipe-filter processing
 *  - Built-in command handlers (exit, quit, enable, disable, help, …)
 *  - Authentication state machine
 *  - VT100 / ANSI escape-sequence parser
 *  - Session lifecycle (cli_session_engine, cli_feed)
 *  - All public configuration setters and command-registration functions
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
/* clock_gettime() / CLOCK_MONOTONIC also under -std=c99 (glibc, musl), whatever the build
 * passes; must precede every system header. */
#define _DEFAULT_SOURCE
#endif

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli_env_detect.h"

/* The default time source's clock (cli_default_time_source()). */
#if ENV_IS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif ENV_IS_OS_ENVIRONMENT
#include <time.h>
#endif

#include "cli.h"
#include "utils/cli_args_parse.h"

/*=======================================================================================
 * Compile-time Configuration Checks
 *=======================================================================================*/
#if CLI_ENABLE_HISTORY
#if (CLI_MAX_HISTORY < 1) || (CLI_MAX_HISTORY > 255)
#error "CLI_MAX_HISTORY must be in the range 1..255"
#endif
#if CLI_HISTORY_BUF_SIZE < CLI_MAX_INPUT_LEN
#error "CLI_HISTORY_BUF_SIZE must be >= CLI_MAX_INPUT_LEN so every input line fits"
#endif
#if CLI_HISTORY_BUF_SIZE > 32767
#error "CLI_HISTORY_BUF_SIZE must fit in cli_history_idx_t (int16_t)"
#endif
#endif /* CLI_ENABLE_HISTORY */

#if (CLI_MAX_CONTEXT_DEPTH < 1) || (CLI_MAX_CONTEXT_DEPTH > 255)
#error "CLI_MAX_CONTEXT_DEPTH must be in the range 1..255"
#endif

#if (CLI_MAX_EXEC_DEPTH < 1) || (CLI_MAX_EXEC_DEPTH > 255)
#error "CLI_MAX_EXEC_DEPTH must be in the range 1..255"
#endif

#if CLI_ENABLE_AUTH &&                                                                             \
    ((CLI_MAX_USERNAME_LEN >= CLI_MAX_INPUT_LEN) || (CLI_MAX_PASSWORD_LEN >= CLI_MAX_INPUT_LEN) || \
     (CLI_MAX_ENABLE_SECRET_LEN >= CLI_MAX_INPUT_LEN))
#error                                                                                             \
    "CLI_MAX_USERNAME_LEN, CLI_MAX_PASSWORD_LEN and CLI_MAX_ENABLE_SECRET_LEN must be smaller than CLI_MAX_INPUT_LEN"
#endif

#if CLI_MAX_ARGS < 2
#error "CLI_MAX_ARGS must be at least 2: it holds up to CLI_MAX_ARGS - 1 tokens and the end marker"
#endif

#if CLI_MAX_RX_BYTES_PER_TICK < 1
#error "CLI_MAX_RX_BYTES_PER_TICK must be at least 1"
#endif

#if CLI_MAX_OUTPUT_BUF < 3
#error "CLI_MAX_OUTPUT_BUF must be at least 3: an error line holds the \"% \" prefix and a NUL"
#endif

#if (CLI_ENABLE_IDLE_TIMEOUT || CLI_ENABLE_PERIODIC_CALLBACK) && !CLI_ENABLE_TIME_SOURCE
#error                                                                                             \
    "CLI_ENABLE_IDLE_TIMEOUT and CLI_ENABLE_PERIODIC_CALLBACK need a clock: leave CLI_ENABLE_TIME_SOURCE at its default (derived from them) or disable both features"
#endif

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/
/* VT100 / ANSI Escape Parser States ----------------------------------------------------*/
#define ESC_STATE_NORMAL     (uint8_t)0 /**< No active escape sequence. */
#define ESC_STATE_ESC        (uint8_t)1 /**< Received ESC (0x1B); awaiting '[', 'O' or a key. */
#define ESC_STATE_CSI        (uint8_t)2 /**< ESC '[': no parameter byte received yet. */
#define ESC_STATE_CSI_REST   (uint8_t)3 /**< CSI after the first parameter (e.g. ";5" modifier). */
#define ESC_STATE_CSI_IGNORE (uint8_t)4 /**< CSI with private / intermediate bytes; dropped. */
#define ESC_STATE_SS3        (uint8_t)5 /**< ESC 'O' (SS3): modifier digits, then the key code. */
#define ESC_STATE_CSI_PARAM  (uint8_t)6 /**< CSI: accumulating the first numeric parameter. */
#define ESC_STATE_CSI_FKEY   (uint8_t)7 /**< ESC '[' '[': Linux console F1-F5; key code next. */
#define ESC_STATE_QUOTE      (uint8_t)8 /**< After Ctrl-V / Esc Q: a printable key is typed as is. */

#define ESC_PARAM_MAX 9999 /**< Saturation limit for the accumulated CSI parameter. */

/** Seconds a terminal is given to answer a width query (it answers at once, or never). */
#define CLI_TERM_WIDTH_QUERY_TIMEOUT_SEC 2U

#define CLI_USERNAME_PROMPT "Username: " /**< Login prompt; the typed name follows it. */
#define CLI_PASSWORD_PROMPT "Password: " /**< Password / enable secret prompt. */

/* Misc Limits --------------------------------------------------------------------------*/
#define CLI_AUTH_MAX_ATTEMPTS 3   /**< Failed login / enable attempts before the failure mode. */
#define CLI_HELP_NAME_COL     22U /**< Column at which help text starts in command listings. */
#define CLI_HELP_LINE_SIZE                                                                         \
  (CLI_HELP_NAME_COL + (unsigned)CLI_MAX_NAME_LEN + (unsigned)CLI_MAX_HELP_LEN)
#define CLI_TAB_STOP          8   /**< Columns between the terminal's tab stops. */

/* ASCII Control Codes ------------------------------------------------------------------*/
#define ASCII_NUL       0x00        /**< Null character. */
#define ASCII_BELL      0x07        /**< BEL — terminal bell / alert. */
#define ASCII_BS        0x08        /**< Backspace. */
#define ASCII_TAB       0x09        /**< Horizontal tab. */
#define ASCII_LF        0x0A        /**< Line feed. */
#define ASCII_CR        0x0D        /**< Carriage return. */
#define ASCII_ESC       0x1B        /**< Escape. */
#define ASCII_DEL       0x7F        /**< Delete / rubout. */
#define ASCII_CTRL(c)   ((c) - '@') /**< Compute ASCII value of a control character. */
#define ASCII_QUESTION  0x3F        /**< '?' question mark. */
#define ASCII_PIPE      0x7C        /**< '|' vertical bar / pipe. */
#define ASCII_LSBRACKET 0x5B        /**< '[' left square bracket. */
#define ASCII_COLON     0x3A        /**< ':' colon. */
#define ASCII_SEMICOLON 0x3B        /**< ';' semicolon. */
#define ASCII_LESS      0x3C        /**< '<' less-than sign. */
#define ASCII_CAP_O     0x4F        /**< 'O' capital letter. */
#define ASCII_CAP_R     0x52        /**< 'R' capital letter. */
#define ASCII_DIGIT_0   0x30        /**< '0' digit zero. */
#define ASCII_DIGIT_9   0x39        /**< '9' digit nine. */

#define CLI_CRLF     "\r\n"
#define CLI_ANSI_CLS "\x1b[2J\x1b[H"

/*=======================================================================================
 * Private Macros
 *=======================================================================================*/
/* ======================================================================
 *  Arduino PROGMEM string support
 *
 *  On AVR (Uno, Mega, …) every C string literal is copied from flash
 *  to SRAM at boot unless explicitly placed in PROGMEM.  The helpers
 *  below keep all internal string constants in flash on Arduino builds;
 *  on other platforms the macros are transparent no-ops.
 *
 *  CLI_WSTR(cli, "lit")         — write a literal string from PROGMEM
 *  CMD_STR("lit")               — PSTR wrapper for register_command args
 *  CLI_TEXT_PROGMEM             — whether caller registration strings are in flash
 *  cli_println(cli, fmt, …)     — println with PROGMEM format string
 * ====================================================================== */
/*
 * PROGMEM string helpers — AVR only.
 *
 * On AVR (Uno, Mega, …) every C string literal is copied from flash to SRAM
 * at boot unless placed in PROGMEM.  The macros below keep all internal
 * string constants in flash on AVR builds.
 *
 * On non-AVR Arduino targets (STM32, ESP32, RP2040, …) PROGMEM is already
 * a no-op and pgm_read_byte() is a plain dereference, so we fall through to
 * the simple #else branch which uses normal RAM strings — no avr/pgmspace.h
 * needed and no behavioural difference.
 */
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
#define CMD_STR(s)          PSTR(s)
#define CLI_WSTR(cli, s)    cli_write_str_P((cli), PSTR(s))
#define CLI_OUT_STR(cli, s) cli_print_str_P((cli), PSTR(s))
#define CLI_TEXT_PROGMEM    True /**< Registration strings passed by callers are in flash. */
#else
/* Non-AVR (STM32, ESP32, RP2040, …) or non-Arduino: plain RAM strings */
#define CMD_STR(s)          (s)
#define CLI_WSTR(cli, s)    cli_write_str((cli), (s))
#define CLI_OUT_STR(cli, s) cli_print_str((cli), (s))
#define CLI_TEXT_PROGMEM    False /**< Registration strings passed by callers are in RAM. */
#endif

/**
 * @brief Print a plain string literal followed by a newline as command output,
 *        avoiding vsnprintf overhead and (on AVR) keeping the string in flash.
 *
 * The text goes through the same output path as @c cli_println(), so it is
 * subject to the active pipe filter.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] s    String literal to write.
 */
#define CLI_PRINTLN_STR(cli, s)                                                                    \
  do {                                                                                             \
    CLI_OUT_STR((cli), (s));                                                                       \
    cli_print_process_stream((cli), "\n", 1);                                                      \
  } while (0)

/**
 * @brief Print an engine error line for the command line being run (see @c cli_diag()).
 *
 * @param[in] cli  Active CLI session.
 * @param[in] s    String literal with its "% " prefix, without a line ending.
 */
#define CLI_DIAG(cli, s) cli_diag((cli), CMD_STR(s), NULL, NULL)

#define CLI_CMD_IS_IN_USE(cmd_)   ((((cmd_)->flags) & CLI_CMD_FLAG_IN_USE) != 0U)
#define CLI_CMD_IS_HIDDEN(cmd_)   ((((cmd_)->flags) & CLI_CMD_FLAG_HIDDEN) != 0U)
#define CLI_CMD_IS_REMOVING(cmd_) ((((cmd_)->flags) & CLI_CMD_FLAG_REMOVING) != 0U)
#define CLI_CMD_SET_IN_USE(cmd_)  ((cmd_)->flags = (uint8_t)((cmd_)->flags | CLI_CMD_FLAG_IN_USE))
#define CLI_CMD_SET_HIDDEN(cmd_)  ((cmd_)->flags = (uint8_t)((cmd_)->flags | CLI_CMD_FLAG_HIDDEN))
#define CLI_CMD_SET_REMOVING(cmd_)                                                               \
  ((cmd_)->flags = (uint8_t)((cmd_)->flags | CLI_CMD_FLAG_REMOVING))

/*=======================================================================================
 * Private Types
 *=======================================================================================*/
typedef enum {
  CLI_HISTORY_NAV_PREV = -1,
  CLI_HISTORY_NAV_NEXT = 1,
} cli_history_nav_dir_enum_t;

/** @brief Result of splitting an input line into tokens. */
typedef enum {
  CLI_TOKENIZE_OK = 0,      /**< All tokens stored. */
  CLI_TOKENIZE_TOO_MANY,    /**< More than @c max_args - 1 tokens; extra tokens not stored. */
  CLI_TOKENIZE_UNTERMINATED /**< A double-quoted string is not closed. */
} cli_tokenize_status_enum_t;

/** @brief What a received byte is to the escape-sequence state machine. */
typedef enum {
  CLI_ESC_NONE = 0, /**< Not part of a sequence: the caller handles the byte. */
  CLI_ESC_PART,     /**< Part of a sequence, or of the terminal's reply to a width query. */
  CLI_ESC_KEY       /**< Completes a key's sequence (acted on, or consumed as credentials). */
} cli_esc_result_enum_t;

/** @brief State shared with @c cli_print_help_cb while listing commands. */
typedef struct {
  bool any;       /**< Set once at least one command was listed. */
  bool as_output; /**< true: command output (pipe filter applies); false: editor UI. */
} cli_help_ctx_struct_t;

#if CLI_ENABLE_TAB_COMPLETION
/** @brief State shared with @c cli_complete_cb while collecting Tab-completion candidates. */
typedef struct {
  cli_len_t count;        /**< Number of matching keywords. */
  const char *first_text; /**< First matching keyword. */
  cli_len_t common;       /**< Length of the prefix shared by all matching keywords. */
} cli_complete_ctx_struct_t;
#endif

/** @brief State a @c cli_foreach_match() callback works on: the command list's or Tab
 *         completion's. */
typedef struct {
  cli_help_ctx_struct_t help; /**< @c cli_print_help_cb's. */
#if CLI_ENABLE_TAB_COMPLETION
  cli_complete_ctx_struct_t complete; /**< @c cli_complete_cb's. */
#endif
} cli_match_ctx_struct_t;

/** @brief What a callback can replace while it runs: the session (@c cli_restart_session(),
 *         @c cli_stop()) and the login (@c cli_request_auth(), a pending password). */
typedef struct {
  cli_session_state_enum_t session_state; /**< Session state before the callback. */
#if CLI_ENABLE_AUTH
  cli_auth_state_enum_t auth_state; /**< Login state before the callback. */
#endif
} cli_session_mark_struct_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

/* Raw I/O Primitives -------------------------------------------------------------------*/

static void cli_raw_write(cli_struct_t *cli, const uint8_t *buf, cli_transport_buflen_t len);
static void cli_write_str(cli_struct_t *cli, const char *s);
static void cli_write_char(cli_struct_t *cli, char c);
static void cli_write_text(cli_struct_t *cli, const char *data, int len);
static void cli_flush(cli_struct_t *cli);

/* Session Timing Helpers ---------------------------------------------------------------*/

static void cli_touch_activity_internal(cli_struct_t *cli);
static void cli_idle_period_restart(cli_struct_t *cli);
#if CLI_ENABLE_IDLE_TIMEOUT
static bool cli_session_at_start(const cli_struct_t *cli);
#endif
#if CLI_ENABLE_TIME_SOURCE && (CLI_ENABLE_IDLE_TIMEOUT || CLI_ENABLE_PERIODIC_CALLBACK ||          \
                               CLI_ENABLE_AUTH || CLI_ENABLE_LINE_WRAP)
static uint32_t cli_rebase_ts(uint32_t ts, bool had_clock, uint32_t old_now, uint32_t new_now);
#endif
#if CLI_ENABLE_TIME_SOURCE && ENV_IS_OS_ENVIRONMENT
static uint32_t cli_default_time_source(void *ctx);
#endif
#if CLI_ENABLE_IDLE_TIMEOUT
static int8_t cli_handle_idle_timeout(cli_struct_t *cli);
#endif

/* Output Line Processing ---------------------------------------------------------------*/

#if CLI_HAS_LINE_BUFFER
static void cli_print_emit(cli_struct_t *cli, const char *line, bool emit, bool line_continues);
#if CLI_ENABLE_PIPE_FILTER
static cli_len_t cli_filter_overlap(const cli_struct_t *cli);
#endif
static void cli_line_buffer_emit(cli_struct_t *cli, bool line_continues);
#endif
static void cli_print_process_stream(cli_struct_t *cli, const char *data, int len);
static void cli_output_end_line(cli_struct_t *cli);
static void cli_diag(cli_struct_t *cli, const char *msg, const char *arg, const char *tail);
#if !defined(__AVR__) && !defined(ARDUINO_ARCH_AVR)
static void cli_print_str(cli_struct_t *cli, const char *s);
#endif

/* Line Editing -------------------------------------------------------------------------*/

static void cli_redraw_line(cli_struct_t *cli);
static void cli_move_cursor(cli_struct_t *cli, cli_len_t pos);
static void cli_move_cursor_delta(cli_struct_t *cli, int16_t delta);
static void cli_move_cursor_end(cli_struct_t *cli);
static void cli_insert_char(cli_struct_t *cli, char c);
static void cli_delete_char(cli_struct_t *cli);
static void cli_delete_range(cli_struct_t *cli, cli_len_t from, cli_len_t to);
static void cli_backspace(cli_struct_t *cli);
static void cli_kill_line(cli_struct_t *cli);
static cli_len_t cli_word_start(const cli_struct_t *cli);
static cli_len_t cli_word_end(const cli_struct_t *cli);
static void cli_change_case(cli_struct_t *cli, cli_len_t to, bool upper);
static void cli_transpose_chars(cli_struct_t *cli);
static void cli_rewrite_range(cli_struct_t *cli, cli_len_t from, cli_len_t to);
static void cli_redisplay_input(cli_struct_t *cli);
#if CLI_ENABLE_LINE_WRAP
static bool cli_wrap_aware(const cli_struct_t *cli);
static void cli_cursor_step(cli_struct_t *cli, uint32_t from, uint32_t to, char back, char fwd);
static void cli_cursor_settle(cli_struct_t *cli, cli_len_t pos);
static size_t cli_text_escape_len(const char *s);
static cli_len_t cli_text_columns(const char *s);
static void cli_term_width_query(cli_struct_t *cli);
static bool cli_term_width_reply_open(const cli_struct_t *cli);
#if CLI_ENABLE_TIME_SOURCE
static void cli_term_width_query_expire(cli_struct_t *cli);
#endif
static void cli_term_width_apply(cli_struct_t *cli, uint16_t columns);
#endif
static void cli_cursor_goto(cli_struct_t *cli, cli_len_t from, cli_len_t to);
static void cli_input_newline(cli_struct_t *cli);
#if CLI_ENABLE_AUTH
static bool cli_prompt_change_now(const cli_struct_t *cli);
static void cli_show_username_prompt(cli_struct_t *cli);
#endif

/* AVR PROGMEM Helpers ------------------------------------------------------------------*/

#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
static void cli_write_str_P(cli_struct_t *cli, const char *s_P);
static void cli_print_str_P(cli_struct_t *cli, const char *s_P);
static size_t cli_strlcpy_P(char *dst, const char *src_P, size_t size);
#endif

/* Internal String Helpers ---------------------------------------------------------------*/

static size_t cli_strlcpy(char *dst, const char *src, size_t size);
static size_t cli_text_len(const char *src, bool progmem);
static void cli_text_copy(char *dst, const char *src, size_t size, bool progmem);
#if CLI_ENABLE_PRINT_TRANSPORT_CB
static char cli_text_at(const char *s, size_t i, bool progmem);
#endif
static bool cli_case_prefix_match(const char *str, const char *prefix);
static bool cli_case_equal(const char *a, const char *b);
#if CLI_ENABLE_AUTH
static bool cli_secret_equal(const char *a, const char *b, size_t max_len);
static void cli_wipe_input(cli_struct_t *cli);
#endif
static bool cli_keyword_valid(const char *s);
static bool cli_quote_open(const char *s, cli_len_t len);
static inline char *cli_skip_spaces(char *p);
#if CLI_ENABLE_PIPE_FILTER
static inline char *cli_skip_non_spaces(char *p);
#endif

/* Navigation (mode / submenu context) --------------------------------------------------*/

static bool cli_handle_valid(const cli_struct_t *cli, cli_cmd_handle_t h);
static void cli_notify_mode_change(cli_struct_t *cli);
static int8_t cli_nav_push(cli_struct_t *cli);
static void cli_nav_return(cli_struct_t *cli, uint8_t level);
static uint8_t cli_nav_floors_active(const cli_struct_t *cli);
static void cli_nav_reset(cli_struct_t *cli, cli_mode_t mode);
static void cli_nav_relocate(cli_struct_t *cli, cli_cmd_handle_t removed,
                             cli_cmd_handle_t replacement);
static void cli_nav_leave(cli_struct_t *cli, cli_cmd_handle_t removed);
static bool cli_is_within(const cli_struct_t *cli, cli_cmd_handle_t node,
                          cli_cmd_handle_t ancestor);
#if CLI_ENABLE_MODE_NAMES
static const char *cli_mode_name(const cli_struct_t *cli, cli_mode_t mode);
#endif

/* Prompt Construction and Display ------------------------------------------------------*/

static void cli_show_prompt(cli_struct_t *cli);

/* History ------------------------------------------------------------------------------*/

#if CLI_ENABLE_HISTORY
static void cli_history_add(cli_struct_t *cli, const char *line);
static bool cli_history_overlaps(const cli_struct_t *cli, cli_history_idx_t off,
                                 cli_history_idx_t len);
static cli_history_idx_t cli_history_index(const cli_struct_t *cli, cli_history_idx_t offset);
static void cli_history_clear_displayed_input(cli_struct_t *cli);
static void cli_history_navigate(cli_struct_t *cli, cli_history_nav_dir_enum_t dir);
#endif
static void cli_history_capture_edited_preview(cli_struct_t *cli);

/* Tokeniser ----------------------------------------------------------------------------*/

static cli_tokenize_status_enum_t cli_tokenize(char *buf, const char *argv[], cli_argc_t max_args,
                                               cli_argc_t *argc_out);

/* Command Tree Traversal ----------------------------------------------------------------*/

/** @brief Callback invoked by @c cli_foreach_match for each match; @p text is the matched
 *         keyword (name or alias), @p label the one a list names the command by: its name, or,
 *         for a built-in whose name a submenu command takes, an alias that still reaches it.
 *         Returns @c false to stop the iteration. */
typedef bool (*cli_match_cb_t)(cli_struct_t *cli, cli_cmd_handle_t h, const char *text,
                               const char *label, cli_match_ctx_struct_t *ctx);

static bool cli_print_help_cb(cli_struct_t *cli, cli_cmd_handle_t h, const char *text,
                              const char *label, cli_match_ctx_struct_t *ctx);

static bool cli_cmd_selectable(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                               cli_cmd_handle_t parent);
static bool cli_cmd_usable(const cli_struct_t *cli, const cli_cmd_struct_t *cmd);
static bool cli_mode_includes(cli_mode_t mode, cli_mode_t cmd_mode);
static bool cli_mode_entered(const cli_struct_t *cli, cli_mode_t mode);
static bool cli_cmd_handler_below(const cli_struct_t *cli, cli_cmd_handle_t container);
static const char *cli_cmd_prefix_text(const cli_cmd_struct_t *cmd, const char *word);
static bool cli_cmd_exact(const cli_cmd_struct_t *cmd, const char *word);
static bool cli_name_taken(const cli_struct_t *cli, cli_cmd_handle_t parent, cli_mode_t mode,
                           const char *name, cli_cmd_handle_t ignore);
static bool cli_same_namespace(cli_cmd_handle_t a, cli_cmd_handle_t b);
static cli_cmd_handle_t cli_add_command_impl(cli_struct_t *cli, cli_cmd_handle_t parent,
                                             const char *name, bool name_progmem,
                                             cli_cmd_handler_fn callback, cli_priv_t privilege,
                                             cli_mode_t mode, const char *help, bool help_progmem);
static bool cli_cmd_runnable(const cli_cmd_struct_t *cmd);
static int8_t cli_cmd_run(cli_struct_t *cli, const cli_cmd_struct_t *cmd, const char *name,
                          cli_argc_t argc, const char *argv[]);
static void cli_foreach_match(cli_struct_t *cli, const char *prefix, cli_cmd_handle_t parent,
                              bool first_word, cli_match_cb_t cb, cli_match_ctx_struct_t *ctx);
static int8_t cli_resolve_one(cli_struct_t *cli, const char *word, cli_cmd_handle_t parent,
                              cli_cmd_handle_t *out);
static int8_t cli_match_result(cli_cmd_handle_t exact, cli_len_t count, cli_cmd_handle_t first,
                               cli_cmd_handle_t *out);
static bool cli_cmd_has_children(const cli_struct_t *cli, cli_cmd_handle_t parent);
#if CLI_ENABLE_ALIASES
static bool cli_cmd_has_registered_children(const cli_struct_t *cli, cli_cmd_handle_t parent);
#endif
static int8_t cli_resolve_first(cli_struct_t *cli, const char *word, cli_cmd_handle_t *out);
static bool cli_builtins_listed(cli_cmd_handle_t level);
static bool cli_builtin_offered(const cli_struct_t *cli, cli_cmd_handle_t h);
static bool cli_level_has_keyword(const cli_struct_t *cli, cli_cmd_handle_t level,
                                  const char *keyword);
static const char *cli_builtin_keyword(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                                       const char *word, cli_cmd_handle_t level,
                                       const char **label);
static const char *cli_cmd_free_alias(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                                      const char *word, cli_cmd_handle_t level);
static bool cli_cmd_attached(const cli_struct_t *cli, cli_cmd_handle_t h);
static int8_t cli_walk_words(cli_struct_t *cli, const char *argv[], int count,
                             cli_cmd_handle_t *parent, bool *args);
static cli_cmd_handle_t cli_context_current(const cli_struct_t *cli);
static int8_t cli_context_enter(cli_struct_t *cli, cli_cmd_handle_t node, uint8_t slot);
static cli_cmd_handle_t cli_menu_context_parent(const cli_struct_t *cli);

/* Tab Completion -----------------------------------------------------------------------*/

#if CLI_ENABLE_TAB_COMPLETION
static void cli_tab_complete(cli_struct_t *cli);
static void cli_tab_complete_words(cli_struct_t *cli, char *scratch);
static bool cli_complete_cb(cli_struct_t *cli, cli_cmd_handle_t h, const char *text,
                            const char *label, cli_match_ctx_struct_t *match);
#endif

/* Inline '?' Help ----------------------------------------------------------------------*/

static void cli_show_help(cli_struct_t *cli);
static void cli_show_help_words(cli_struct_t *cli, char *scratch);
static void cli_help_complete_line(cli_struct_t *cli, cli_cmd_handle_t node, bool listed,
                                   bool as_output);

/* Output Filter (Pipe Processing) ------------------------------------------------------*/

#if CLI_ENABLE_PIPE_FILTER
static void cli_filter_reset(cli_struct_t *cli);
static bool cli_filter_line(cli_struct_t *cli, const char *line);
static void cli_filter_flush(cli_struct_t *cli);
static char *cli_find_pipe(char *line);
static int8_t cli_parse_filter(cli_struct_t *cli, char *line);
static cli_filter_enum_t cli_filter_lookup(const char *kw, bool *ambiguous);
static bool cli_filter_split(char *tail, char **kw, char **pattern);
static void cli_filter_help_line(cli_struct_t *cli, const char *name, cli_filter_enum_t type);
static void cli_filter_show_help(cli_struct_t *cli, char *tail);
#if CLI_ENABLE_TAB_COMPLETION
static void cli_filter_tab_complete(cli_struct_t *cli, char *tail);
#endif
#endif

/* Command Execution --------------------------------------------------------------------*/
static int8_t cli_feed(cli_struct_t *cli, int byte);
static void cli_after_command(cli_struct_t *cli, int8_t exec_rc, int8_t *rc);

static bool cli_eol_pair(cli_struct_t *cli, int byte);

static int8_t cli_execute_command(cli_struct_t *cli, const char *argv[], cli_argc_t argc);
static int8_t cli_execute(cli_struct_t *cli, char *line, bool interactive);
static bool cli_command_begin(cli_struct_t *cli);
static void cli_command_end(cli_struct_t *cli, bool outermost);
static void cli_command_output_end(cli_struct_t *cli);
static int8_t cli_quit_key(cli_struct_t *cli);
static bool cli_end_key_applies(const cli_struct_t *cli);
static int8_t cli_end_key(cli_struct_t *cli);
static int8_t cli_exec_area(cli_struct_t *cli, char **area, size_t *size);
static int8_t cli_exec_area_run(cli_struct_t *cli, char *line, size_t len);
#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
static bool cli_history_replay_load(cli_struct_t *cli);
#endif

/* Authentication -----------------------------------------------------------------------*/

static bool cli_state_is_auth_input(const cli_struct_t *cli);
#if CLI_ENABLE_AUTH
static void cli_auth_reset_work(cli_struct_t *cli);
static void cli_auth_ask_username(cli_struct_t *cli);
static void cli_auth_prompt_username(cli_struct_t *cli);
static bool cli_auth_lockout_expired(const cli_struct_t *cli);
static bool cli_auth_lockout_unending(const cli_struct_t *cli);
static void cli_auth_lockout_end(cli_struct_t *cli);
static int8_t cli_auth_limit_reached(cli_struct_t *cli, cli_auth_state_enum_t resume_state);
static int8_t cli_auth_verify(cli_struct_t *cli);
static bool cli_auth_secret_input(const cli_struct_t *cli);
static cli_len_t cli_auth_input_limit(const cli_struct_t *cli);
static void cli_auth_backspace(cli_struct_t *cli);
static void cli_auth_clear_input(cli_struct_t *cli);
static void cli_auth_insert_char(cli_struct_t *cli, char c);
static int8_t cli_auth_submit_line(cli_struct_t *cli);
static int8_t cli_auth_run_callback(cli_struct_t *cli, cli_auth_fn fn);
static int8_t cli_auth_enable_check(cli_struct_t *cli);
static void cli_auth_enable_result(cli_struct_t *cli, int8_t ok, int8_t *rc);
static int8_t cli_auth_handle(cli_struct_t *cli, int byte);
#endif
static void cli_reset_input(cli_struct_t *cli);
static void cli_session_reset(cli_struct_t *cli);
static cli_session_mark_struct_t cli_session_mark(const cli_struct_t *cli);
static bool cli_session_kept(const cli_struct_t *cli, const cli_session_mark_struct_t *mark);
static int8_t cli_enable_enter(cli_struct_t *cli);
static int8_t cli_submit_line(cli_struct_t *cli);

/* Escape-Sequence State Machine --------------------------------------------------------*/
static cli_esc_result_enum_t cli_process_escape(cli_struct_t *cli, int b, bool dispatch);
static void cli_escape_reset(cli_struct_t *cli);
static void handle_csi(cli_struct_t *cli, char final);
static bool handle_esc_key(cli_struct_t *cli, int key, bool dispatch);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

/* Built-in Command Handlers ------------------------------------------------------------*/
OPENLIBCLI_API int8_t cli_add_builtin_cmds(cli_struct_t *cli) {
  cli_cmd_handle_t h_usage;
  cli_cmd_handle_t h_clear;
  bool ok = (cli != NULL);

  /* Every registration is attempted; any failure (pool full, a name that does not fit in
   * CLI_MAX_NAME_LEN) is reported, so a missing built-in does not go unnoticed.
   * quit, logout, enable, disable and configure are top-level only. */
  ok = (cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("exit"), cli_cmd_builtin_exit,
                        CLI_PRIV_USER, CLI_MODE_ANY, CLI_STR("Exit session")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_ROOT, CLI_STR("quit"), cli_cmd_builtin_quit, CLI_PRIV_USER,
                        CLI_MODE_ANY, CLI_STR("Quit session")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_ROOT, CLI_STR("logout"), cli_cmd_builtin_quit, CLI_PRIV_USER,
                        CLI_MODE_ANY, CLI_STR("Log out")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_ROOT, CLI_STR("enable"), cli_cmd_builtin_enable, CLI_PRIV_USER,
                        CLI_MODE_EXEC, CLI_STR("Activate Privileged mode")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_ROOT, CLI_STR("disable"), cli_cmd_builtin_disable,
                        CLI_PRIV_PRIVILEGED, CLI_MODE_ENABLE,
                        CLI_STR("Leave Privileged mode")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("end"), cli_cmd_builtin_end,
                        CLI_PRIV_PRIVILEGED, CLI_MODE_CONFIG,
                        CLI_STR("Return to exec")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_ROOT, CLI_STR("configure"), cli_cmd_builtin_configure,
                        CLI_PRIV_PRIVILEGED, CLI_MODE_ENABLE,
                        CLI_STR("Config mode")) != CLI_CMD_INVALID) &&
       ok;

  ok = (cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("help"), cli_cmd_builtin_help,
                        CLI_PRIV_USER, CLI_MODE_ANY,
                        CLI_STR("Show commands")) != CLI_CMD_INVALID) &&
       ok;

#if CLI_ENABLE_HISTORY
  ok = (cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("history"), cli_cmd_builtin_history,
                        CLI_PRIV_USER, CLI_MODE_ANY,
                        CLI_STR("Command history")) != CLI_CMD_INVALID) &&
       ok;
#endif

  if (cli != NULL && cli->ansi_supported) {
    h_clear = cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("clear"), cli_cmd_builtin_clear_screen,
                              CLI_PRIV_USER, CLI_MODE_ANY, CLI_STR("Clear screen"));
    ok = (h_clear != CLI_CMD_INVALID) && ok;
#if CLI_ENABLE_ALIASES
    ok = (cli_cmd_add_alias(cli, h_clear, CLI_STR("cls")) == CLI_OK) && ok;
#endif
  }

  h_usage = cli_add_command(cli, CLI_CMD_BUILTIN, CLI_STR("usage"), cli_cmd_builtin_usage,
                            CLI_PRIV_USER, CLI_MODE_ANY, CLI_STR("Usage information"));
  ok = (h_usage != CLI_CMD_INVALID) && ok;

  ok = (cli_add_command(cli, h_usage, CLI_STR("commands"), cli_cmd_builtin_usage_commands,
                        CLI_PRIV_USER, CLI_MODE_ANY,
                        CLI_STR("Usage Commands")) != CLI_CMD_INVALID) &&
       ok;
  ok = (cli_add_command(cli, h_usage, CLI_STR("keys"), cli_cmd_builtin_usage_keys, CLI_PRIV_USER,
                        CLI_MODE_ANY, CLI_STR("Usage Keys")) != CLI_CMD_INVALID) &&
       ok;

  return ok ? CLI_OK : CLI_ERR;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_exit(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                           const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    rc = CLI_OK;
    if (cli->on_exit_cmd != NULL) {
      int8_t hook_rc = cli->on_exit_cmd(cli);
      if (hook_rc != CLI_OK) {
        rc = hook_rc;
      }
    }

    if (rc != CLI_OK) {
      /* Hook result takes precedence. */
    } else if (cli->nav_depth > 0U) {
      /* Leave one navigation level (submenu and/or mode, and the privilege it granted). */
      cli_nav_return(cli, (uint8_t)(cli->nav_depth - 1U));
    } else {
      /* Login floor: nothing left to leave. */
      switch (cli->exit_root_policy) {
      case CLI_EXIT_ROOT_POLICY_RESET_SESSION:
        cli_restart_session(cli); /* rc stays CLI_OK */
        break;

      case CLI_EXIT_ROOT_POLICY_IGNORE:
        /* rc stays CLI_OK */
        break;

      case CLI_EXIT_ROOT_POLICY_CLOSE_SESSION:
      default:
        cli->session_state = CLI_SESSION_STOP;
        rc = CLI_ERR_QUIT;
        break;
      }
    }
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_quit(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                           const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    rc = CLI_OK;
    if (cli->on_quit_cmd != NULL) {
      int8_t hook_rc = cli->on_quit_cmd(cli);
      if (hook_rc != CLI_OK) {
        rc = hook_rc;
      }
    }

    if (rc != CLI_OK) {
      /* Hook result takes precedence. */
    } else {
      switch (cli->quit_policy) {
      case CLI_QUIT_POLICY_RESET_SESSION:
        cli_restart_session(cli); /* rc stays CLI_OK */
        break;

      case CLI_QUIT_POLICY_IGNORE:
        /* rc stays CLI_OK */
        break;

      case CLI_QUIT_POLICY_CLOSE_SESSION:
      default:
        cli->session_state = CLI_SESSION_STOP;
        rc = CLI_ERR_QUIT;
        break;
      }
    }
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_enable(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                             const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    /* Already privileged or no secret/callback configured: switch mode immediately. */
#if CLI_ENABLE_AUTH
    bool needs_secret =
        (cli->enable_privilege_secret[0] != '\0' || cli->enable_privilege_cb != NULL);
#else
    bool needs_secret = False;
#endif

    rc = CLI_OK;
    if (cli_state_is_auth_input(cli)) {
      /* Run programmatically while credentials are being asked for (login, a pending enable
       * password, a lockout): the user is not at the command prompt, nothing to enable. */
      rc = CLI_ERR;
    } else if (cli->privilege >= CLI_PRIV_PRIVILEGED || !needs_secret) {
      rc = cli_enable_enter(cli);
    }
#if CLI_ENABLE_AUTH
    /* Secret required — the session engine routes the next line to the password handler */
    else {
      bool show_now = cli_prompt_change_now(cli);

      if (show_now) {
        cli_input_newline(cli); /* below the line on screen */
      }
      cli->auth_resume_state = cli->auth_state;
      cli_reset_input(cli);
      cli->auth_state = CLI_AUTH_ENABLE_MODE_PASSWORD;
      if (show_now) {
        cli_redisplay_input(cli);
      }
    }
#endif
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_disable(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                              const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    /* User exec becomes the new floor: a following 'exit' ends the session. */
    cli_nav_reset(cli, CLI_MODE_EXEC);
    cli_set_privilege(cli, CLI_PRIV_USER);
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_end(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                          const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    /* Return to privileged exec from any config mode / submenu entered from it */
    rc = cli_set_mode(cli, CLI_MODE_ENABLE);
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_configure(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                                const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    rc = cli_set_mode(cli, CLI_MODE_CONFIG);
    if (rc != CLI_OK) {
      CLI_DIAG(cli, "% Navigation depth limit reached.");
    }
  }

  return rc;
}

#if CLI_ENABLE_HISTORY
OPENLIBCLI_API int8_t cli_cmd_builtin_history(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                              const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
#if !CLI_HISTORY_INDEX_SELECTION
  (void)argv;
  (void)argc;
#endif

  if (cli == NULL) {
    /* Nothing to list. */
  } else if (cli->history_count == 0) {
    CLI_PRINTLN_STR(cli, "History is empty.");
    rc = CLI_OK;
  } else {
    rc = CLI_OK;
#if CLI_HISTORY_INDEX_SELECTION
    uint32_t n_val = 0U;

    if (argc > 1) {
      if (argc > 2 || !parse_u32(argv[1], &n_val) || n_val == 0U ||
          n_val > (uint32_t)cli->history_count) {
        CLI_DIAG(cli, "% Invalid history index.");
        rc = CLI_ERR;
      } else {
        /* Only record the request: when this command was typed (or run by cli_exec() from
         * outside any command), the entry is loaded into the free line editor once it has
         * finished; a 'history N' run from inside another command is discarded. */
        cli->history_replay =
            cli_history_index(cli, (cli_history_idx_t)((uint32_t)cli->history_count - n_val + 1U));
        rc = CLI_EXEC_REPLAY_INPUT;
      }
    } else
#endif
    {
      for (cli_history_idx_t i = cli->history_count; i > 0; i--) {
        cli_history_idx_t idx = cli_history_index(cli, i);
        char line[16 + CLI_MAX_INPUT_LEN];
        int len = cli_snprintf(line, sizeof(line), "  %3d  %s", cli->history_count - i + 1,
                               &cli->history_buf[cli->history_off[idx]]);
        /* Sent as text, not through cli_println(): its format buffer (CLI_MAX_OUTPUT_BUF) may
         * be shorter than an entry. */
        if (len > 0) {
          int shown = (len < (int)sizeof(line)) ? len : (int)sizeof(line) - 1;
          cli_print_process_stream(cli, line, shown);
          cli_print_process_stream(cli, "\n", 1);
        }
      }
    }
  }

  return rc;
}
#endif /* CLI_ENABLE_HISTORY */

OPENLIBCLI_API int8_t cli_cmd_builtin_help(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                           const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;

  if (cli != NULL) {
    cli_cmd_handle_t parent = cli_menu_context_parent(cli);
    bool first_word = (argc <= 1); /* lists this level's commands */

    rc = CLI_OK;
    if (argc > 1) {
      cli_cmd_handle_t h;
      for (cli_argc_t i = 1; i < argc && rc == CLI_OK; i++) {
        int8_t r;

        if (i == 1) {
          r = cli_resolve_first(cli, argv[1], &h); /* same lookup as execution */
        } else {
          r = cli_resolve_one(cli, argv[i], parent, &h);
        }
        if (r == CLI_OK) {
          parent = h;
        } else if (r == CLI_ERR) {
          CLI_DIAG(cli, "% Unknown command.");
          rc = CLI_ERR;
        } else {
          CLI_DIAG(cli, "% Ambiguous command.");
          rc = CLI_ERR_AMBIG;
        }
      }
    }

    if (rc == CLI_OK) {
      cli_match_ctx_struct_t match = {.help = {False, True}};
      cli_foreach_match(cli, "", parent, first_word, cli_print_help_cb, &match);
      if (argc > 1) {
        cli_help_complete_line(cli, parent, match.help.any, True);
      } else if (!match.help.any) {
        CLI_PRINTLN_STR(cli, "  <cr>");
      } else {
        /* The commands were listed. */
      }
    }
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_clear_screen(cli_struct_t *cli, const char *cmd,
                                                   cli_argc_t argc, const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    /* ANSI clear screen + cursor home */
    if (cli->ansi_supported) {
      CLI_WSTR(cli, "\x1b"
                    "[2J\x1b"
                    "[3J\x1b"
                    "[H");
    } else {
      CLI_PRINTLN_STR(cli, "Clear not supported on Non-ANSI/VT100 Terminals");
    }
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_usage(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                            const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    CLI_PRINTLN_STR(cli, "Usage information. Type 'commands' or 'keys' for details.");
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_usage_commands(cli_struct_t *cli, const char *cmd,
                                                     cli_argc_t argc, const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */
  cli_cmd_handle_t h_clear = CLI_CMD_INVALID;
  cli_cmd_handle_t h_cls = CLI_CMD_INVALID;

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    /* Advertise only the keywords that reach the built-in 'clear' here. */
    bool by_clear = (cli_resolve_first(cli, "clear", &h_clear) == CLI_OK &&
                     cli->cmd_pool[h_clear].parent == CLI_CMD_BUILTIN &&
                     cli_case_equal(cli->cmd_pool[h_clear].name, "clear"));
    bool by_cls = (cli_resolve_first(cli, "cls", &h_cls) == CLI_OK &&
                   cli->cmd_pool[h_cls].parent == CLI_CMD_BUILTIN &&
                   cli_case_equal(cli->cmd_pool[h_cls].name, "clear") &&
                   cli_cmd_exact(&cli->cmd_pool[h_cls], "cls"));

    CLI_PRINTLN_STR(cli, "Common usage:");
    CLI_PRINTLN_STR(cli, "  ?                 List commands available here");
    CLI_PRINTLN_STR(cli, "  <cmd> ?           List what can follow <cmd>");
    CLI_PRINTLN_STR(cli, "  <prefix>?         List commands starting with <prefix>");
    CLI_PRINTLN_STR(cli, "  help [<cmd> ...]  List commands (or the subcommands of <cmd>)");
#if CLI_ENABLE_HISTORY
    CLI_PRINTLN_STR(cli, "  history           Command history");
#endif
    if (by_clear && by_cls) {
      CLI_PRINTLN_STR(cli, "  clear / cls       Clear screen");
    } else if (by_clear) {
      CLI_PRINTLN_STR(cli, "  clear             Clear screen");
    } else if (by_cls) {
      CLI_PRINTLN_STR(cli, "  cls               Clear screen");
    } else {
      /* The screen cannot be cleared by a keyword here. */
    }
    CLI_PRINTLN_STR(cli, "  usage keys        Key shortcuts");
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_builtin_usage_keys(cli_struct_t *cli, const char *cmd,
                                                 cli_argc_t argc, const char *argv[]) {
  int8_t rc = CLI_ERR; /* no session to act on */

  (void)cmd;
  (void)argc;
  (void)argv;

  if (cli != NULL) {
    CLI_PRINTLN_STR(cli, "Line editing shortcuts:");
    CLI_PRINTLN_STR(cli, "  Tab      autocomplete");
    CLI_PRINTLN_STR(cli, "  Ctrl-P/N history prev/next");
    CLI_PRINTLN_STR(cli, "  Ctrl-A/E line start/end");
    CLI_PRINTLN_STR(cli, "  Ctrl-B/F cursor left/right");
    CLI_PRINTLN_STR(cli, "  Esc B/F  word left/right");
    CLI_PRINTLN_STR(cli, "  Ctrl-U/X delete to line start");
    CLI_PRINTLN_STR(cli, "  Ctrl-W   delete prev word");
    CLI_PRINTLN_STR(cli, "  Esc D    delete to word end");
    CLI_PRINTLN_STR(cli, "  Ctrl-K   delete to EOL");
    CLI_PRINTLN_STR(cli, "  Ctrl-T   swap characters");
    CLI_PRINTLN_STR(cli, "  Esc C    capitalize letter");
    CLI_PRINTLN_STR(cli, "  Esc L/U  lower/upper case to word end");
    CLI_PRINTLN_STR(cli, "  Ctrl-V   type next key as is (or Esc Q)");
    CLI_PRINTLN_STR(cli, "  Ctrl-R   redraw line");
    CLI_PRINTLN_STR(cli, "  Ctrl-Z   end (config modes)");
    rc = CLI_OK;
  }

  return rc;
}

/* Session State Machine ----------------------------------------------------------------*/

OPENLIBCLI_API void cli_start(cli_struct_t *cli) {
  if (cli != NULL) {
    /* A new session on (possibly) a new connection: nothing of a previous run carries over,
     * including a half-received line ending and a write failure of the old peer. */
    cli_session_reset(cli);
    cli->eol_prev = 0U;
    cli->tx_error = False;
#if CLI_ENABLE_AUTH
    cli->auth_requested = False; /* a login requested for the previous connection */
#endif
    cli_idle_period_restart(cli);
#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
    if (cli->time_source != NULL) {
      cli->last_periodic_ts = cli->time_source(cli->time_source_ctx);
    }
#endif
    cli->session_state = CLI_SESSION_INIT;

    cli_flush(cli);
  }
}

OPENLIBCLI_API int8_t cli_session_engine(cli_struct_t *cli) {
  int8_t result = CLI_ERR; /* no session to act on */

  if (cli == NULL) {
    /* Nothing to serve. */
  } else if (cli->transport.available == NULL || cli->transport.read == NULL ||
             cli->transport.write == NULL) {
    /* Incomplete transport vtable (e.g. a failed transport init): nothing can be served. */
    cli->session_state = CLI_SESSION_STOP;
  } else {
#if CLI_ENABLE_TIMMING_STATS
    /* The tick is timed with the clock it starts with: a clock installed, replaced or removed
     * during the tick (by a command or callback) has no start reading to subtract from. */
    cli_micros_fn tick_clock = cli->micros_source;
    void *tick_clock_ctx = cli->micros_source_ctx;
    uint32_t t0 = (tick_clock != NULL) ? tick_clock(tick_clock_ctx) : 0U;
#endif
    result = CLI_OK;
    bool active = True;

    if (cli->session_state == CLI_SESSION_STOP) {
      result = CLI_ERR_QUIT;
      active = False;
    } else if (cli->session_state == CLI_SESSION_INIT) {
      cli->session_state = CLI_SESSION_SHOW_BANNER;
    } else if (cli->session_state == CLI_SESSION_SHOW_BANNER) {
#if CLI_ENABLE_LINE_WRAP
      /* A new session may be another terminal (a reconnect, a reopened port): its width is
       * asked for (the reply arrives as input). */
      cli_term_width_query(cli);
#endif
#if CLI_ENABLE_BANNER
      if (cli->banner[0] != '\0') {
        CLI_WSTR(cli, CLI_CRLF);
        cli_write_str(cli, cli->banner);
        CLI_WSTR(cli, CLI_CRLF);
      }
#endif

#if CLI_ENABLE_AUTH
      if (cli->auth_state == CLI_AUTH_LOCKOUT) {
        /* A lockout carried over from the previous session (cli_session_reset()): this
         * session starts once it is over, at its own login (or prompt). */
        cli->auth_resume_state =
            (cli->require_auth || cli->auth_requested) ? CLI_AUTH_USERNAME : CLI_AUTH_NONE;
        cli->auth_requested = False;
        CLI_WSTR(cli, "% Too many failed attempts. Lock-Out Session.\r\n");
        cli->session_state = CLI_SESSION_RUN;
      } else if (cli->require_auth || cli->auth_requested) {
        cli->auth_requested = False;
        cli->auth_attempts = 0;
        cli->auth_lockout_started_ts = 0UL;
        cli_auth_prompt_username(cli);
        cli->session_state = CLI_SESSION_RUN;
      } else {
        cli->auth_state = CLI_AUTH_NONE;
        cli->session_state = CLI_SESSION_RUN;
        cli_show_prompt(cli);
      }
#else
      cli->session_state = CLI_SESSION_RUN;
      cli_show_prompt(cli);
#endif
    } else if (cli->session_state == CLI_SESSION_RUN && active) {
#if CLI_ENABLE_PERIODIC_CALLBACK
      if (cli->periodic_cb != NULL && cli->periodic_interval > 0UL && cli->time_source != NULL) {
        uint32_t now = cli->time_source(cli->time_source_ctx);
        uint32_t elapsed = (now - cli->last_periodic_ts);
        if (elapsed >= cli->periodic_interval) {
          cli->last_periodic_ts = now;
          int8_t rr = cli->periodic_cb(cli);
          if (rr != CLI_OK) {
            cli->session_state = CLI_SESSION_STOP;
            result = rr;
            active = False;
          }
        }
      }
#endif

#if CLI_ENABLE_LINE_WRAP && CLI_ENABLE_TIME_SOURCE
      if (active && cli->term_width_query) {
        cli_term_width_query_expire(cli);
      }
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
      if (active) {
        int8_t timeout_rc = cli_check_idle_timeout(cli);
        if (timeout_rc != CLI_OK) {
          cli->session_state = CLI_SESSION_STOP;
          result = timeout_rc;
          active = False;
        }
      }
#endif

      if (active && cli->session_state != CLI_SESSION_RUN) {
        /* The idle policy or a callback restarted the session: pending input waits until the
         * banner and the login prompt / prompt have been shown. Or a callback stopped it. */
        active = False;
        if (cli->session_state == CLI_SESSION_STOP) {
          result = CLI_ERR_QUIT;
        }
      }

#if CLI_ENABLE_AUTH
      if (active && cli->auth_state == CLI_AUTH_LOCKOUT) {
        if (cli_auth_lockout_unending(cli)) {
          /* The clock was removed during a timed lockout, which can then never end: close the
           * session, as cli_auth_limit_reached() does when a lockout would start without one. */
          CLI_WSTR(cli, "% Too many failed attempts. Closing Session.\r\n");
          cli->session_state = CLI_SESSION_STOP;
          result = CLI_ERR_AUTH;
          active = False;
        } else if (cli_auth_lockout_expired(cli)) {
          cli_auth_lockout_end(cli);
        } else {
          /* Still locked out. */
        }
      }
#endif

      if (active) {
        /* At most CLI_MAX_RX_BYTES_PER_TICK bytes per call: the rest stays in the transport
         * for the next call, so a continuous input stream cannot keep this call running. */
        uint32_t budget = (uint32_t)CLI_MAX_RX_BYTES_PER_TICK;
        bool keep_going = True;

        while (keep_going && budget > 0U) {
          cli_transport_ret_t available_rc = cli->transport.available(cli->transport.ctx);
          cli_transport_ret_t b;
          int8_t rc;

          if (available_rc < 0) {
            cli->session_state = CLI_SESSION_STOP;
            result = CLI_ERR;
            active = False;
            keep_going = False;
          } else if (available_rc == 0) {
            keep_going = False;
          } else {
            budget--;
            b = cli->transport.read(cli->transport.ctx);
            if (b < 0) {
              cli->session_state = CLI_SESSION_STOP;
              result = CLI_ERR;
              active = False;
              keep_going = False;
            } else {
#if CLI_ENABLE_AUTH
              if (cli->auth_state == CLI_AUTH_LOCKOUT) {
                /* Typed during the lockout: discarded, never replayed afterwards. Escape
                 * sequences are still followed, so the terminal's width reply is taken. */
                (void)cli_process_escape(cli, b, False);
                rc = CLI_OK;
              } else if (cli_state_is_auth_input(cli)) {
                rc = cli_auth_handle(cli, b);
              } else
#endif
              {
                rc = cli_feed(cli, b);
              }
              if (rc != CLI_OK) {
                cli->session_state = CLI_SESSION_STOP;
                result = rc;
                active = False;
                keep_going = False;
              } else if (cli->tx_error) {
                /* The peer is gone: do not run further commands nobody will see. */
                keep_going = False;
              } else if (cli->session_state == CLI_SESSION_STOP) {
                /* A command stopped the session (e.g. cli_exec("quit") with its own result
                 * CLI_OK): report it now, like the callback path. */
                result = CLI_ERR_QUIT;
                active = False;
                keep_going = False;
              } else if (cli->session_state != CLI_SESSION_RUN) {
                /* Session restarted (quit/exit policy): leave the remaining input for the
                 * next tick, after the banner / login prompt has been shown. */
                keep_going = False;
              } else {
                /* Keep draining the transport (input during a lockout that just began is
                 * discarded by the same loop). */
              }
            }
          }
        }
      }
    } else {
      /* To silence MISRA */
    }

    if (cli->tx_error && cli->session_state != CLI_SESSION_STOP) {
      cli->session_state = CLI_SESSION_STOP;
      result = CLI_ERR;
    }

    /* Everything this tick wrote (echo, line edits, completions, the message before a close)
     * reaches the peer now, not only with the next prompt. */
    cli_flush(cli);

#if CLI_ENABLE_TIMMING_STATS
    if (tick_clock != NULL && cli->micros_source == tick_clock &&
        cli->micros_source_ctx == tick_clock_ctx) {
      uint32_t elapsed = tick_clock(tick_clock_ctx) - t0;
      cli_tick_stats_struct_t *s = &cli->tick_stats;
      /* Saturate rather than wrap: a wrapped count would divide by zero below. */
      if (s->count < UINT32_MAX) {
        s->count++;
      }
      if (s->count == 1U || elapsed < s->min_us) {
        s->min_us = elapsed;
      }
      if (elapsed > s->max_us) {
        s->max_us = elapsed;
      }
      int64_t avg_delta = ((int64_t)elapsed - (int64_t)s->avg_us) / (int64_t)s->count;
      int64_t avg = (int64_t)s->avg_us + avg_delta; /* between min_us and max_us */
      s->avg_us = (uint32_t)avg;
    }
#endif /* CLI_ENABLE_TIMMING_STATS */
  }

  return result;
}

/* Tick Stats (compiled in only when CLI_ENABLE_TIMMING_STATS is set) -------------------*/

#if CLI_ENABLE_TIMMING_STATS

OPENLIBCLI_API void cli_tick_stats_get(const cli_struct_t *cli, cli_tick_stats_struct_t *out) {
  if (out != NULL) {
    if (cli != NULL) {
      *out = cli->tick_stats;
    } else {
      (void)memset(out, 0, sizeof(*out));
    }
  }
}

OPENLIBCLI_API void cli_tick_stats_reset(cli_struct_t *cli) {
  if (cli != NULL) {
    (void)memset(&cli->tick_stats, 0, sizeof(cli->tick_stats));
  }
}

OPENLIBCLI_API void cli_set_micros_source(cli_struct_t *cli, cli_micros_fn fn, void *ctx) {
  if (cli != NULL) {
    cli->micros_source = fn;
    cli->micros_source_ctx = ctx;
  }
}
#endif /* CLI_ENABLE_TIMMING_STATS */

/* Library / Session Lifecycle ----------------------------------------------------------*/

OPENLIBCLI_API void cli_lib_init(void) {
  /* No-op — built-in commands registered via cli_add_builtin_cmds(). */
}

OPENLIBCLI_API void cli_init(cli_struct_t *cli, const char *hostname,
                             const cli_transport_struct_t *transport,
                             const cli_platform_struct_t *platform, cli_cmd_struct_t *cmd_pool,
                             cli_poolsize_t cmd_pool_size) {
  if (cli != NULL && transport != NULL) {
    (void)memset(cli, 0, sizeof(*cli));
    if (cmd_pool != NULL && cmd_pool_size > 0) {
      /* The session owns the pool: start from an empty command tree so slots left over
       * from a previous session using the same pool are not resurrected. */
      (void)memset(cmd_pool, 0, (size_t)cmd_pool_size * sizeof(*cmd_pool));
    } else {
      cmd_pool_size = 0; /* no pool: no commands */
    }
    cli->context = CLI_CMD_ROOT;
    cli->nav_depth = 0U;
    cli->cmd_pool = cmd_pool;
    cli->cmd_pool_size = cmd_pool_size;
    cli->cmd_pool_count = 0;
    cli->session_state = CLI_SESSION_STOP;
    cli->mode = CLI_MODE_EXEC;
    cli->privilege = CLI_PRIV_USER;
    cli->ansi_supported = True;
    cli->transport = *transport;
#if CLI_ENABLE_TIME_SOURCE
    if (platform && platform->now_sec) {
      cli->time_source = platform->now_sec;
      cli->time_source_ctx = platform->now_sec_ctx;
#if ENV_IS_OS_ENVIRONMENT
    } else {
      cli->time_source = cli_default_time_source;
      cli->time_source_ctx = NULL;
#else
    } else {
      cli->time_source = NULL;
      cli->time_source_ctx = NULL;
#endif
    }
#else
    (void)platform;
#endif
#if CLI_ENABLE_TIMMING_STATS
    if (platform && platform->micros) {
      cli->micros_source = platform->micros;
      cli->micros_source_ctx = platform->micros_ctx;
    }
#endif
#if CLI_ENABLE_IDLE_TIMEOUT
    cli->idle_timeout = (cli_time_t)CLI_DEFAULT_IDLE_TIMEOUT_SEC;
    cli->idle_timeout_policy = CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION;
#endif
    cli->exit_root_policy = CLI_EXIT_ROOT_POLICY_CLOSE_SESSION;
    cli->quit_policy = CLI_QUIT_POLICY_CLOSE_SESSION;
#if CLI_ENABLE_PERIODIC_CALLBACK
    cli->periodic_interval = 1UL;
#endif
#if CLI_ENABLE_AUTH
    cli->auth_attempts = 0;
    cli->auth_failure_mode = CLI_AUTH_FAILURE_MODE_CLOSE;
    cli->auth_lockout_seconds = 30UL;
    cli->auth_lockout_started_ts = 0UL;
    cli->auth_username[0] = '\0';
#endif

    /* "cli" stays when no hostname is given or it does not fit (see cli_set_hostname). */
    (void)cli_strlcpy(cli->hostname, "cli", CLI_MAX_PROMPT_LEN);
    if (hostname != NULL) {
      (void)cli_set_hostname(cli, hostname);
    }
#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
    cli->history_replay = (cli_history_idx_t)-1;
#endif

#if CLI_ENABLE_MODE_NAMES
    (void)cli_set_mode_name(cli, CLI_MODE_CONFIG, "config");
#endif
    cli_idle_period_restart(cli);
#if CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_IDLE_TIMEOUT
    cli->last_periodic_ts = cli->last_action_ts;
#elif CLI_ENABLE_PERIODIC_CALLBACK && CLI_ENABLE_TIME_SOURCE
    if (cli->time_source != NULL) {
      cli->last_periodic_ts = cli->time_source(cli->time_source_ctx);
    }
#endif
  }
}

OPENLIBCLI_API void cli_done(cli_struct_t *cli) {
  if (cli != NULL) {
#if CLI_ENABLE_TIMMING_STATS
    if (cli->tick_stats.count > 0U) {
      (void)cli_println(cli, "\r\n--- Tick Timing Stats ---");
      /* unsigned long: the values are 32-bit, an unsigned int may have only 16 (AVR). */
      (void)cli_println(cli, "  Ticks   : %lu", (unsigned long)cli->tick_stats.count);
      (void)cli_println(cli, "  Min (us): %lu", (unsigned long)cli->tick_stats.min_us);
      (void)cli_println(cli, "  Avg (us): %lu", (unsigned long)cli->tick_stats.avg_us);
      (void)cli_println(cli, "  Max (us): %lu", (unsigned long)cli->tick_stats.max_us);
    }
#endif
    cli_flush(cli);
    (void)memset(cli, 0, sizeof(*cli));
    /* Zeroed state is CLI_SESSION_INIT: a released session must read as stopped. */
    cli->session_state = CLI_SESSION_STOP;
  }
}

OPENLIBCLI_API cli_session_state_enum_t cli_get_session_state(const cli_struct_t *cli) {
  return cli ? cli->session_state : CLI_SESSION_STOP;
}

OPENLIBCLI_API void cli_restart_session(cli_struct_t *cli) {
  if (cli != NULL) {
    if (cli->exec_depth == 0U && cli->session_state == CLI_SESSION_RUN) {
      /* Outside any command the prompt (with what was typed) is on screen: deliver what was
       * printed so far and start the new session below it, as cli_request_auth() does.
       * Inside a command, its output is finished when it returns (cli_command_end()). */
#if CLI_HAS_LINE_BUFFER
      if (cli->filter_line_buf_len > 0) {
        cli_line_buffer_emit(cli, False);
      }
#endif
#if CLI_ENABLE_AUTH
      /* While a login line is handled the cursor is already on a fresh line. */
      if (!cli->auth_line_pending)
#endif
      {
        cli_input_newline(cli);
      }
    }
    /* The line-ending state is kept: when 'quit' arrives with CR LF, the LF still belongs to
     * that line and must not submit an empty line to the restarted session. */
    cli_session_reset(cli);
    cli->session_state = CLI_SESSION_SHOW_BANNER;
  }
}

OPENLIBCLI_API void cli_request_auth(cli_struct_t *cli) {
  if (cli != NULL) {
#if CLI_ENABLE_AUTH
    if (cli->session_state == CLI_SESSION_INIT || cli->session_state == CLI_SESSION_SHOW_BANNER) {
      /* (Re)starting: the fresh session has no identity yet; it begins at the login prompt,
       * after the banner. */
      cli->auth_requested = True;
    } else {
      /* A lockout that is still running is not ended early (as for a new session): the
       * login is asked for once it is over. Nothing is on screen during it. */
      bool locked = (cli->auth_state == CLI_AUTH_LOCKOUT && !cli_auth_lockout_expired(cli));
      bool show_now = !locked && cli_prompt_change_now(cli);

      if (show_now) {
        cli_input_newline(cli); /* below the line on screen */
      }
      /* Nothing from the current identity survives into the next login. */
      cli_nav_reset(cli, CLI_MODE_EXEC);
      cli_set_privilege(cli, CLI_PRIV_USER);
#if CLI_ENABLE_HISTORY
      (void)cli_clear_history(cli);
#endif
      cli->auth_attempts = 0;
      cli->enable_attempts = 0;
      cli_auth_reset_work(cli);
      if (locked) {
        cli->auth_resume_state = CLI_AUTH_USERNAME;
      } else {
        cli->auth_lockout_started_ts = 0UL;
        cli->auth_state = CLI_AUTH_USERNAME;
        if (show_now) {
          cli_redisplay_input(cli);
        }
      }
    }
#else
    (void)cli;
#endif
  }
}

/* Configuration Setters ----------------------------------------------------------------*/

OPENLIBCLI_API void cli_set_ansi_supported(cli_struct_t *cli, bool enabled) {
  if (cli != NULL) {
    cli->ansi_supported = enabled;
  }
}

OPENLIBCLI_API void cli_set_terminal_width(cli_struct_t *cli, uint16_t columns) {
#if CLI_ENABLE_LINE_WRAP
  if (cli != NULL) {
    /* A pending query is left waiting: its reply must still be taken as the terminal's,
     * not as a key (see cli_set_terminal_width() in cli.h). */
    cli_term_width_apply(cli, columns);
  }
#else
  (void)cli;
  (void)columns;
#endif
}

OPENLIBCLI_API uint16_t cli_get_terminal_width(const cli_struct_t *cli) {
  uint16_t columns = 0U;

#if CLI_ENABLE_LINE_WRAP
  if (cli != NULL) {
    columns = cli->term_width;
  }
#else
  (void)cli;
#endif

  return columns;
}

OPENLIBCLI_API int8_t cli_set_hostname(cli_struct_t *cli, const char *hostname) {
  int8_t rc = CLI_ERR;
  const char *value = (hostname != NULL) ? hostname : "";

  /* A name that does not fit is refused, not cut: the prompt would show another name. */
  if (cli != NULL && strlen(value) < (size_t)CLI_MAX_PROMPT_LEN) {
    (void)cli_strlcpy(cli->hostname, value, CLI_MAX_PROMPT_LEN);
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_set_banner(cli_struct_t *cli, const char *banner) {
  int8_t rc = CLI_ERR;

#if CLI_ENABLE_BANNER
  const char *value = (banner != NULL) ? banner : "";

  /* A banner that does not fit is refused, not cut off in the middle of a line. */
  if (cli != NULL && strlen(value) < (size_t)CLI_MAX_BANNER_LEN) {
    (void)cli_strlcpy(cli->banner, value, CLI_MAX_BANNER_LEN);
    rc = CLI_OK;
  }
#else
  (void)cli;
  (void)banner;
#endif

  return rc;
}

OPENLIBCLI_API void cli_set_userdata(cli_struct_t *cli, void *data) {
  if (cli != NULL) {
    cli->user_data = data;
  }
}

OPENLIBCLI_API void *cli_get_userdata(const cli_struct_t *cli) {
  return cli ? cli->user_data : NULL;
}

cli_transport_kind_enum_t cli_get_transport_kind(const cli_struct_t *cli) {
  return cli ? cli->transport.kind : CLI_TRANSPORT_UNKNOWN;
}

OPENLIBCLI_API void cli_set_mode_change_cb(cli_struct_t *cli, cli_mode_fn fn) {
  if (cli != NULL) {
    cli->on_mode_change = fn;
  }
}

#if CLI_ENABLE_COMMAND_LOG
OPENLIBCLI_API void cli_set_command_log_cb(cli_struct_t *cli, cli_command_log_fn fn) {
  if (cli != NULL) {
    cli->command_log_cb = fn;
  }
}
#endif

OPENLIBCLI_API const char *cli_get_username(const cli_struct_t *cli) {
  const char *name = "";

#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    /* Logged in: also while the enable password is asked for, or an enable lockout runs. */
    bool held =
        (cli->auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD || cli->auth_state == CLI_AUTH_LOCKOUT);

    if (cli->auth_state == CLI_AUTH_AUTHENTICATED ||
        (held && cli->auth_resume_state == CLI_AUTH_AUTHENTICATED)) {
      name = cli->auth_username;
    }
  }
#else
  (void)cli;
#endif

  return name;
}

#if CLI_ENABLE_MODE_NAMES
OPENLIBCLI_API int8_t cli_set_mode_name(cli_struct_t *cli, cli_mode_t mode, const char *name) {
  int8_t rc = CLI_ERR;

  if (cli != NULL && mode != CLI_MODE_ANY) {
    int slot = -1;
    int free_slot = -1;

    for (int i = 0; i < (int)CLI_MAX_MODES; i++) {
      if (cli->mode_name_ids[i] == mode) {
        slot = i;
      } else if (free_slot < 0 && cli->mode_name_ids[i] == CLI_MODE_ANY) {
        free_slot = i;
      } else {
        /* Slot owned by another mode. */
      }
    }

    if (name == NULL || name[0] == '\0') {
      /* Empty name: forget the mode's entry. */
      if (slot >= 0) {
        cli->mode_name_ids[slot] = CLI_MODE_ANY;
        cli->mode_names[slot][0] = '\0';
      }
      rc = CLI_OK;
    } else {
      if (slot < 0) {
        slot = free_slot;
      }
      if (strlen(name) >= (size_t)CLI_MAX_MODE_NAME_LEN) {
        /* rc stays CLI_ERR: a cut-down name would show a different mode in the prompt. */
      } else if (slot < 0) {
        rc = CLI_ERR_NOMEM;
      } else {
        cli->mode_name_ids[slot] = mode;
        (void)cli_strlcpy(cli->mode_names[slot], name, CLI_MAX_MODE_NAME_LEN);
        rc = CLI_OK;
      }
    }
  }

  return rc;
}
#else
OPENLIBCLI_API int8_t cli_set_mode_name(cli_struct_t *cli, cli_mode_t mode, const char *name) {
  (void)cli;
  (void)mode;
  (void)name;
  return CLI_ERR;
}
#endif

OPENLIBCLI_API void cli_set_time_source(cli_struct_t *cli, cli_time_fn fn, void *ctx) {
#if CLI_ENABLE_TIME_SOURCE
  if (cli != NULL) {
#if CLI_ENABLE_IDLE_TIMEOUT || CLI_ENABLE_PERIODIC_CALLBACK || CLI_ENABLE_AUTH ||                 \
    CLI_ENABLE_LINE_WRAP
    /* Timestamps taken from the old clock mean nothing on the new one. A running period
     * (idle time, periodic interval, login lockout, width query) keeps the time it has
     * already run and continues from now on the new clock; without an old clock it starts
     * now. */
    bool had_clock = (cli->time_source != NULL);
    uint32_t old_now = had_clock ? cli->time_source(cli->time_source_ctx) : 0U;
    uint32_t new_now = (fn != NULL) ? fn(ctx) : 0U;

#if CLI_ENABLE_IDLE_TIMEOUT
    cli->last_action_ts = cli_rebase_ts(cli->last_action_ts, had_clock, old_now, new_now);
#endif
#if CLI_ENABLE_PERIODIC_CALLBACK
    cli->last_periodic_ts = cli_rebase_ts(cli->last_periodic_ts, had_clock, old_now, new_now);
#endif
#if CLI_ENABLE_AUTH
    if (cli->auth_state == CLI_AUTH_LOCKOUT) {
      cli->auth_lockout_started_ts =
          cli_rebase_ts(cli->auth_lockout_started_ts, had_clock, old_now, new_now);
    }
#endif
#if CLI_ENABLE_LINE_WRAP
    cli->term_width_query_ts =
        cli_rebase_ts(cli->term_width_query_ts, had_clock, old_now, new_now);
#endif
#endif
    cli->time_source = fn;
    cli->time_source_ctx = ctx;
  }
#else
  (void)cli;
  (void)fn;
  (void)ctx;
#endif
}

OPENLIBCLI_API void cli_set_idle_timeout(cli_struct_t *cli, uint32_t seconds) {
#if CLI_ENABLE_IDLE_TIMEOUT
  if (cli != NULL) {
    cli->idle_timeout = seconds;
    cli_idle_period_restart(cli);
  }
#else
  (void)cli;
  (void)seconds;
#endif
}

OPENLIBCLI_API void cli_set_idle_timeout_cb(cli_struct_t *cli, uint32_t seconds,
                                            cli_idle_timeout_fn callback) {
#if CLI_ENABLE_IDLE_TIMEOUT
  if (cli != NULL) {
    cli->idle_timeout_cb = callback;
    cli_set_idle_timeout(cli, seconds);
  }
#else
  (void)cli;
  (void)seconds;
  (void)callback;
#endif
}

OPENLIBCLI_API void cli_set_idle_timeout_mode(cli_struct_t *cli,
                                              cli_idle_timeout_mode_enum_t mode) {
#if CLI_ENABLE_IDLE_TIMEOUT
  if (cli != NULL) {
    cli->idle_timeout_policy = mode;
  }
#else
  (void)cli;
  (void)mode;
#endif
}

OPENLIBCLI_API void cli_set_periodic_cb(cli_struct_t *cli, cli_periodic_fn callback) {
#if CLI_ENABLE_PERIODIC_CALLBACK
  if (cli != NULL) {
    cli->periodic_cb = callback;
    if (cli->time_source != NULL) {
      cli->last_periodic_ts = cli->time_source(cli->time_source_ctx);
    }
  }
#else
  (void)cli;
  (void)callback;
#endif
}

OPENLIBCLI_API void cli_set_periodic_interval(cli_struct_t *cli, uint32_t seconds) {
#if CLI_ENABLE_PERIODIC_CALLBACK
  if (cli != NULL) {
    cli->periodic_interval = seconds;
    if (cli->time_source != NULL) {
      cli->last_periodic_ts = cli->time_source(cli->time_source_ctx);
    }
  }
#else
  (void)cli;
  (void)seconds;
#endif
}

OPENLIBCLI_API void cli_touch_activity(cli_struct_t *cli) {
  cli_touch_activity_internal(cli);
}

#if CLI_ENABLE_HISTORY

OPENLIBCLI_API int8_t cli_clear_history(cli_struct_t *cli) {
  int8_t rc = CLI_ERR;

  if (cli != NULL) {
    cli->history_head = (cli_history_idx_t)0;
    cli->history_count = (cli_history_idx_t)0;
    cli->history_nav = (cli_history_idx_t)0;
    cli->history_buf[0] = '\0';
#if CLI_HISTORY_RESTORE_PREBROWSE_LINE
    cli->history_saved[0] = '\0';
#endif
#if CLI_HISTORY_INDEX_SELECTION
    cli->history_cleared = True;
#endif

    rc = CLI_OK;
  }

  return rc;
}
#endif /* CLI_ENABLE_HISTORY */

OPENLIBCLI_API int8_t cli_check_idle_timeout(cli_struct_t *cli) {
  int8_t rc = CLI_OK;

#if CLI_ENABLE_IDLE_TIMEOUT
  /* A registered callback always owns the expiry; the policy applies only without one.
   * Closing runs from the start of the session (a connection nobody uses is closed), but a
   * reset only makes sense once the user has typed something that a reset would undo: a
   * session still in the state a reset produces (freshly started or reset, or only Enter
   * pressed at the login prompt) is left as it is. Only a running session times out: one
   * that is stopped, or not started yet, has no user to wait for. */
  if (cli != NULL && cli->idle_timeout != 0UL && cli->time_source != NULL &&
      cli->session_state == CLI_SESSION_RUN) {
    bool check_timeout =
        (cli->idle_timeout_cb != NULL ||
         cli->idle_timeout_policy == CLI_IDLE_TIMEOUT_POLICY_CLOSE ||
         (cli->idle_timeout_policy == CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION && cli->idle_armed &&
          !cli_session_at_start(cli)));
#if CLI_ENABLE_AUTH
    /* A lockout accepts no input and ends by itself; restarting the session would end it
     * early. The idle period starts again when the lockout is over. */
    check_timeout = check_timeout && (cli->auth_state != CLI_AUTH_LOCKOUT);
#endif

    if (check_timeout) {
      uint32_t now = cli->time_source(cli->time_source_ctx);
      uint32_t elapsed = (now - cli->last_action_ts);
      if (elapsed >= cli->idle_timeout) {
        rc = cli_handle_idle_timeout(cli);
        cli_flush(cli); /* also when called from the main loop, outside an engine tick */
      }
    }
  }
#else
  (void)cli;
#endif

  return rc;
}

/* Authentication ----------------------------------------------------------------------*/

OPENLIBCLI_API int8_t cli_add_user(cli_struct_t *cli, const char *username, const char *password,
                                   cli_priv_t privilege) {
  int8_t rc = CLI_OK;

#if CLI_ENABLE_AUTH
  if (cli == NULL || username == NULL || password == NULL || username[0] == '\0' ||
      strlen(username) >= (size_t)CLI_MAX_USERNAME_LEN ||
      strlen(password) >= (size_t)CLI_MAX_PASSWORD_LEN) {
    /* Truncated credentials would silently accept a different username / password. */
    rc = CLI_ERR;
  } else if (cli->num_users >= CLI_MAX_USERS) {
    rc = CLI_ERR_NOMEM;
  } else {
    (void)cli_strlcpy(cli->users[cli->num_users], username, CLI_MAX_USERNAME_LEN);
    (void)cli_strlcpy(cli->passwords[cli->num_users], password, CLI_MAX_PASSWORD_LEN);
    cli->user_privileges[cli->num_users] = privilege;
    cli->num_users++;
  }
#else
  (void)cli;
  (void)username;
  (void)password;
  (void)privilege;
  rc = CLI_ERR;
#endif

  return rc;
}

OPENLIBCLI_API void cli_set_authorization_cb(cli_struct_t *cli, cli_auth_fn fn) {
#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    cli->authorization_cb = fn;
  }
#else
  (void)cli;
  (void)fn;
#endif
}

OPENLIBCLI_API void cli_require_authorization(cli_struct_t *cli, bool require) {
#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    cli->require_auth = require;
  }
#else
  (void)cli;
  (void)require;
#endif
}

OPENLIBCLI_API void cli_set_auth_failure_mode(cli_struct_t *cli,
                                              cli_auth_failure_mode_enum_t mode) {
#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    cli->auth_failure_mode = mode;
  }
#else
  (void)cli;
  (void)mode;
#endif
}

/**
 * @brief Set the lockout duration after too many failed login attempts.
 *
 * @param[in] cli      Active CLI session.
 * @param[in] seconds  Lockout window in seconds; 0 disables lockout.
 */
OPENLIBCLI_API void cli_set_auth_lockout_duration(cli_struct_t *cli, uint32_t seconds) {
#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    cli->auth_lockout_seconds = seconds;
  }
#else
  (void)cli;
  (void)seconds;
#endif
}

/* Command Registration -----------------------------------------------------------------*/

OPENLIBCLI_API cli_cmd_handle_t cli_add_command(cli_struct_t *cli, cli_cmd_handle_t parent,
                                                const char *name, cli_cmd_handler_fn callback,
                                                cli_priv_t privilege, cli_mode_t mode,
                                                const char *help) {
  /* Public names / help live in program memory on AVR (CLI_STR), in RAM elsewhere. */
  return cli_add_command_impl(cli, parent, name, CLI_TEXT_PROGMEM, callback, privilege, mode, help,
                              CLI_TEXT_PROGMEM);
}

#if CLI_ENABLE_COMMAND_CONTEXT
OPENLIBCLI_API cli_cmd_handle_t cli_add_command_ctx(cli_struct_t *cli, cli_cmd_handle_t parent,
                                                    const char *name,
                                                    cli_cmd_ctx_handler_fn callback,
                                                    void *context, cli_priv_t privilege,
                                                    cli_mode_t mode, const char *help) {
  /* Registered like any command; the handler and its context go into the new node. */
  cli_cmd_handle_t handle = cli_add_command_impl(cli, parent, name, CLI_TEXT_PROGMEM, NULL,
                                                 privilege, mode, help, CLI_TEXT_PROGMEM);

  if (handle != CLI_CMD_INVALID) {
    cli->cmd_pool[handle].ctx_callback = callback;
    cli->cmd_pool[handle].context = context;
  }

  return handle;
}
#endif

#if CLI_ENABLE_ALIASES
OPENLIBCLI_API cli_cmd_handle_t cli_add_command_duplicate(cli_struct_t *cli,
                                                          cli_cmd_handle_t original,
                                                          const char *alias_name) {
  cli_cmd_handle_t rc = CLI_CMD_INVALID;

  /* Sub-commands are not shared: a duplicate of a submenu would be reachable without them
   * (an inline alias, cli_cmd_add_alias(), keeps them). */
  if (cli_handle_valid(cli, original) && alias_name != NULL &&
      !cli_cmd_has_registered_children(cli, original)) {
    const cli_cmd_struct_t *orig = &cli->cmd_pool[original];
    /* The new name comes from the caller (program memory on AVR); the copied help text
     * already lives in the original node, i.e. in RAM. */
    rc = cli_add_command_impl(cli, orig->parent, alias_name, CLI_TEXT_PROGMEM, orig->callback,
                              orig->privilege, orig->mode,
#if CLI_ENABLE_COMMAND_HELP
                              orig->help,
#else
                              NULL,
#endif
                              False);
#if CLI_ENABLE_COMMAND_CONTEXT
    if (rc != CLI_CMD_INVALID) {
      /* The duplicate runs the same handler, with the same context. */
      cli->cmd_pool[rc].ctx_callback = orig->ctx_callback;
      cli->cmd_pool[rc].context = orig->context;
    }
#endif
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_cmd_add_alias(cli_struct_t *cli, cli_cmd_handle_t handle,
                                        const char *alias_name) {
  int8_t rc = CLI_ERR;

  if (cli_handle_valid(cli, handle) && alias_name != NULL &&
      cli_text_len(alias_name, CLI_TEXT_PROGMEM) < (size_t)CLI_MAX_NAME_LEN) {
    cli_cmd_struct_t *cmd = &cli->cmd_pool[handle];

    if (cmd->num_aliases >= CLI_MAX_ALIASES) {
      rc = CLI_ERR_NOMEM;
    } else {
      /* Copy into the next alias slot; it only counts once num_aliases is incremented, so
       * the checks below do not see it yet. */
      char *alias = cmd->aliases[cmd->num_aliases];
      cli_text_copy(alias, alias_name, CLI_MAX_NAME_LEN, CLI_TEXT_PROGMEM);
      if (!cli_keyword_valid(alias) || cli_cmd_exact(cmd, alias) ||
          cli_name_taken(cli, cmd->parent, cmd->mode, alias, handle)) {
        alias[0] = '\0'; /* rc stays CLI_ERR */
      } else {
        cmd->num_aliases++;
        rc = CLI_OK;
      }
    }
  }

  return rc;
}
#endif /* CLI_ENABLE_ALIASES */

OPENLIBCLI_API int8_t cli_remove_command(cli_struct_t *cli, cli_cmd_handle_t handle) {
  int8_t rc = CLI_ERR;

  if (cli_handle_valid(cli, handle)) {
    cli_cmd_handle_t parent = cli->cmd_pool[handle].parent;

    /* Leave the removed node before its children are detached (both follow parent links). */
    if (parent == CLI_CMD_BUILTIN) {
      cli_nav_leave(cli, handle);
    } else {
      cli_nav_relocate(cli, handle, cli_handle_valid(cli, parent) ? parent : CLI_CMD_ROOT);
    }

    /* Detach children so a command later registered in this slot does not adopt them. */
    for (cli_poolsize_t i = 0; i < cli->cmd_pool_size; i++) {
      if (CLI_CMD_IS_IN_USE(&cli->cmd_pool[i]) && cli->cmd_pool[i].parent == handle) {
        cli->cmd_pool[i].parent = CLI_CMD_INVALID;
      }
    }
    /* A running command that is removed must not be taken for the one registered next in
     * its slot when it finishes. */
    for (uint8_t k = 0U; k < cli_nav_floors_active(cli); k++) {
      if (cli->exec_cmd[k] == handle) {
        cli->exec_cmd[k] = CLI_CMD_INVALID;
      }
    }

    (void)memset(&cli->cmd_pool[handle], 0, sizeof(cli->cmd_pool[handle]));
    if (cli->cmd_pool_count > 0) {
      cli->cmd_pool_count--;
    }
    rc = CLI_OK;
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_remove_command_recursive(cli_struct_t *cli, cli_cmd_handle_t handle) {
  int8_t rc = CLI_ERR;

  if (cli_handle_valid(cli, handle)) {
    /* Mark the subtree while its parent links are intact: removing a command detaches its
     * children, so no command could be found through them afterwards. */
    for (cli_poolsize_t i = 0; i < cli->cmd_pool_size; i++) {
      cli_cmd_struct_t *cmd = &cli->cmd_pool[i];
      if (CLI_CMD_IS_IN_USE(cmd) && cli_is_within(cli, cmd->parent, handle)) {
        CLI_CMD_SET_REMOVING(cmd);
      }
    }

    /* Then remove it; removing a command clears its slot, the mark included. */
    for (cli_poolsize_t i = 0; i < cli->cmd_pool_size; i++) {
      if (CLI_CMD_IS_REMOVING(&cli->cmd_pool[i])) {
        (void)cli_remove_command(cli, (cli_cmd_handle_t)i);
      }
    }

    rc = cli_remove_command(cli, handle);
  }

  return rc;
}

OPENLIBCLI_API void cli_hide_command(cli_struct_t *cli, cli_cmd_handle_t handle) {
  if (cli_handle_valid(cli, handle)) {
    CLI_CMD_SET_HIDDEN(&cli->cmd_pool[handle]);
  }
}

/* Mode / Privilege ---------------------------------------------------------------------*/

OPENLIBCLI_API int8_t cli_set_mode(cli_struct_t *cli, cli_mode_t mode) {
  int8_t rc = CLI_ERR;

  if (cli != NULL && mode != CLI_MODE_ANY) {
    int ancestor = -1;

    rc = CLI_OK;
    for (int i = (int)cli->nav_depth - 1; i >= 0 && ancestor < 0; i--) {
      if (cli->nav_stack[i].mode == mode) {
        ancestor = i;
      }
    }

    if (mode == cli->mode) {
      /* Already there. */
    } else if (ancestor >= 0) {
      /* Return to an enclosing level, restoring the submenu and privilege it had. */
      cli_nav_return(cli, (uint8_t)ancestor);
    } else {
      rc = cli_nav_push(cli);
      if (rc == CLI_OK) {
        /* A new mode starts at the root: the submenu's commands belong to the mode it was
         * entered in. The saved level keeps the submenu, so 'exit' returns to it. A submenu
         * command that switches mode is entered afterwards (cli_context_enter()). */
        cli->mode = mode;
        cli->context = CLI_CMD_ROOT;
        cli_notify_mode_change(cli);
      }
    }
  }

  return rc;
}

OPENLIBCLI_API void cli_set_privilege(cli_struct_t *cli, cli_priv_t privilege) {
  if (cli != NULL) {
    if (privilege < cli->privilege) {
      /* A privilege given up stays given up: no saved level gives back more when it is
       * returned to ('exit', 'end', cli_set_mode() to an enclosing mode), and neither does
       * a level a running command enters next (cli_context_enter()). A raise is not
       * carried into saved levels: it ends when the level it was made in is left. */
      for (uint8_t i = 0U; i < cli->nav_depth; i++) {
        if (cli->nav_stack[i].privilege > privilege) {
          cli->nav_stack[i].privilege = privilege;
        }
      }
      for (uint8_t k = 0U; k < cli_nav_floors_active(cli); k++) {
        if (cli->nav_floor_priv[k] > privilege) {
          cli->nav_floor_priv[k] = privilege;
        }
      }
    }
    cli->privilege = privilege;
    cli_notify_mode_change(cli);
  }
}

OPENLIBCLI_API cli_mode_t cli_get_mode(const cli_struct_t *cli) {
  return (cli != NULL) ? cli->mode : (cli_mode_t)-1;
}

OPENLIBCLI_API cli_priv_t cli_get_privilege(const cli_struct_t *cli) {
  /* Fail closed: an unknown session has the lowest privilege. */
  return (cli != NULL) ? cli->privilege : CLI_PRIV_USER;
}

OPENLIBCLI_API int8_t cli_set_enable_secret(cli_struct_t *cli, const char *secret) {
  int8_t rc = CLI_ERR;

#if CLI_ENABLE_AUTH
  const char *value = (secret != NULL) ? secret : "";

  if (cli != NULL && strlen(value) < (size_t)CLI_MAX_ENABLE_SECRET_LEN) {
    (void)cli_strlcpy(cli->enable_privilege_secret, value, CLI_MAX_ENABLE_SECRET_LEN);
    rc = CLI_OK;
  }
#else
  (void)cli;
  (void)secret;
#endif

  return rc;
}

OPENLIBCLI_API void cli_set_enable_privilege_cb(cli_struct_t *cli, cli_enable_fn fn) {
#if CLI_ENABLE_AUTH
  if (cli != NULL) {
    cli->enable_privilege_cb = fn;
  }
#else
  (void)cli;
  (void)fn;
#endif
}

OPENLIBCLI_API void cli_set_exit_cb(cli_struct_t *cli, cli_session_cmd_fn fn) {
  if (cli != NULL) {
    cli->on_exit_cmd = fn;
  }
}

OPENLIBCLI_API void cli_set_quit_cb(cli_struct_t *cli, cli_session_cmd_fn fn) {
  if (cli != NULL) {
    cli->on_quit_cmd = fn;
  }
}

OPENLIBCLI_API void cli_set_exit_root_policy(cli_struct_t *cli,
                                             cli_exit_root_policy_enum_t policy) {
  if (cli != NULL) {
    cli->exit_root_policy = policy;
  }
}

OPENLIBCLI_API void cli_set_quit_policy(cli_struct_t *cli, cli_quit_policy_enum_t policy) {
  if (cli != NULL) {
    cli->quit_policy = policy;
  }
}

OPENLIBCLI_API int8_t cli_exec(cli_struct_t *cli, const char *cmd) {
  int8_t rc = CLI_ERR;

  if (cli != NULL && cmd != NULL) {
    char *line = NULL;
    size_t size = 0U;

    rc = cli_exec_area(cli, &line, &size);
    if (rc == CLI_OK) {
      size_t len = strlen(cmd);
      if (len >= size) {
        rc = CLI_ERR_NOMEM; /* never run a truncated command line */
      } else {
        (void)memcpy(line, cmd, len + 1U);
        rc = cli_exec_area_run(cli, line, len);
      }
    }
  }

  return rc;
}

OPENLIBCLI_API int8_t cli_exec_argv(cli_struct_t *cli, const char *const *argv, cli_argc_t argc) {
  size_t pos = 0;
  bool fits = True;
  int8_t rc = CLI_ERR;
  char *buf = NULL;
  size_t size = 0U;

  if (cli != NULL && argv != NULL && argc > 0) {
    rc = cli_exec_area(cli, &buf, &size);

    /* The joined line is built directly in the free part of the input buffer. */
    if (buf != NULL && rc == CLI_OK) {
      for (cli_argc_t i = 0; i < argc && fits; i++) {
        const char *arg = (argv[i] != NULL) ? argv[i] : "";
        bool quote = (arg[0] == '\0');

        for (const char *p = arg; *p != '\0' && !quote; p++) {
          quote = (*p == ' ' || *p == '\t' || *p == '"' || *p == '|' || *p == '?');
        }

        /* Every write keeps one byte free for the terminating NUL. */
        if (i > 0) {
          fits = (pos + 1U < size);
          if (fits) {
            buf[pos++] = ' ';
          }
        }
        if (fits && quote) {
          fits = (pos + 1U < size);
          if (fits) {
            buf[pos++] = '"';
          }
        }
        for (const char *p = arg; *p != '\0' && fits; p++) {
          bool escape = quote && (*p == '"' || *p == '\\');
          fits = (pos + (escape ? 2U : 1U) < size);
          if (fits) {
            if (escape) {
              buf[pos++] = '\\';
            }
            buf[pos++] = *p;
          }
        }
        if (fits && quote) {
          fits = (pos + 1U < size);
          if (fits) {
            buf[pos++] = '"';
          }
        }
      }

      if (fits) {
        buf[pos] = '\0';
        rc = cli_exec_area_run(cli, buf, pos);
      } else {
        rc = CLI_ERR_NOMEM;
      }
    }
  }

  return rc;
}

/**
 * @brief Locate the free tail of @c input[] for the next @c cli_exec() line.
 *
 * @c input[] is used as a small arena. When no command is running, its head
 * holds the line being edited (possibly a password), so the new line goes after
 * it. While commands run, @c exec_used covers the lines they are executing —
 * their @c argv strings point into them — and the new line goes after those.
 *
 * @param[in]  cli   Active CLI session.
 * @param[out] area  Start of the free space.
 * @param[out] size  Bytes available at @p area (including room for the NUL).
 *
 * @return @c CLI_OK, @c CLI_ERR when @c CLI_MAX_EXEC_DEPTH commands are already
 *         executing (reported to the user), or @c CLI_ERR_NOMEM when the buffer is full.
 */
static int8_t cli_exec_area(cli_struct_t *cli, char **area, size_t *size) {
  int8_t rc = CLI_ERR_NOMEM;
  cli_len_t base = (cli->exec_depth > 0U) ? cli->exec_used : (cli->input_len + 1);

  if (cli->exec_depth >= (uint8_t)CLI_MAX_EXEC_DEPTH) {
    /* Also stops a handler that (indirectly) runs itself from recursing without bound. */
    CLI_DIAG(cli, "% Command nesting too deep.");
    rc = CLI_ERR;
  } else if (base < (cli_len_t)CLI_MAX_INPUT_LEN) {
    *area = &cli->input[base];
    *size = (size_t)((cli_len_t)CLI_MAX_INPUT_LEN - base);
    rc = CLI_OK;
  } else {
    /* No free byte left after the lines in use. */
  }

  return rc;
}

/**
 * @brief Execute a programmatic line placed by @c cli_exec_area().
 *
 * The region is reserved for the duration of the call so nested @c cli_exec()
 * calls go after it, and released afterwards. The line is not added to the
 * history.
 *
 * @param[in]     cli   Active CLI session.
 * @param[in,out] line  Line inside @c input[] (tokenized in place).
 * @param[in]     len   Length of @p line.
 *
 * @return Result of the command.
 */
static int8_t cli_exec_area_run(cli_struct_t *cli, char *line, size_t len) {
  bool top_level = (cli->exec_depth == 0U);
  /* Run from outside any command (a callback, the main loop) while a prompt is on screen:
   * the output goes below it, and the prompt with what was typed so far is shown again. */
  bool on_prompt = top_level && (cli->session_state == CLI_SESSION_RUN);
  cli_len_t saved_used = cli->exec_used;
  int8_t rc;

#if CLI_ENABLE_AUTH
  /* While a login line is handled no prompt is on screen: cli_auth_handle() shows one. */
  on_prompt = on_prompt && !cli->auth_line_pending;
#endif

  if (on_prompt) {
    cli_input_newline(cli);
  }

  cli->exec_used = (cli_len_t)(line - cli->input) + (cli_len_t)len + 1;
  rc = cli_execute(cli, line, False);
  cli->exec_used = saved_used;

  if (top_level) {
    /* The command may have emptied the editor (password prompt, session restart) while
     * its bytes were still in use; terminate the editor's line now that nothing runs. */
    cli->input[cli->input_len] = '\0';
    if (rc == CLI_ERR_QUIT || rc == CLI_ERR_AUTH) {
      /* Ends the session exactly as the same command typed at the prompt does. Nested in
       * another command, the result is that command's to act on. */
      cli->session_state = CLI_SESSION_STOP;
    }
  }

#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
  if (rc == CLI_EXEC_REPLAY_INPUT) {
    /* Recall into the editor only when it is free: not nested, no password prompt and no
     * line being typed. */
    if (top_level && !cli_state_is_auth_input(cli) && cli->input_len == 0 &&
        cli_history_replay_load(cli)) {
      on_prompt = False; /* loaded and redrawn for editing: the prompt is on screen */
    } else {
      cli->history_replay = (cli_history_idx_t)-1;
    }
    rc = CLI_OK; /* handled: CLI_EXEC_REPLAY_INPUT is internal, not a cli_exec() result */
  }
#endif

  /* The prompt for what is asked for now: the command line, or a login / password prompt
   * the command requested. Not after a restart or stop (the banner or nothing follows). */
  if (on_prompt && cli->session_state == CLI_SESSION_RUN) {
    cli_redisplay_input(cli);
  }
  if (top_level) {
    /* Possibly called from the main loop, outside any engine tick. */
    cli_flush(cli);
  }

  return rc;
}

/* Output Helpers -----------------------------------------------------------------------*/

OPENLIBCLI_API int cli_print_p(cli_struct_t *cli, const char *fmt, ...) {
  //-V::2604
  va_list ap;
  int rc = -1;
  int n;

  if (cli == NULL || fmt == NULL) {
    /* Nothing to print to. */
  } else if (cli->print_cb_v != NULL) {
    //-V::2604
    (void)va_start(ap, fmt);
    rc = cli->print_cb_v(cli, CLI_PRINT_KIND_PRINT, fmt, ap);
    //-V::2604
    (void)va_end(ap);
  } else {
    char buf[CLI_MAX_OUTPUT_BUF];

    //-V::2604
    (void)va_start(ap, fmt);
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
    //-V:vsnprintf_P:2600
    n = vsnprintf_P(buf, sizeof(buf), fmt, ap);
#else
    n = cli_vsnprintf(buf, sizeof(buf), fmt, ap);
#endif
    //-V::2604
    (void)va_end(ap);

    rc = n;
    if (n < 0) {
      /* Encoding error: buf contents are unspecified, emit nothing. */
    } else if (cli->print_cb != NULL) {
      cli->print_cb(cli, buf, CLI_PRINT_KIND_PRINT);
    } else {
      int written = (n > (int)sizeof(buf) - 1) ? (int)sizeof(buf) - 1 : n;
      cli_print_process_stream(cli, buf, written);
    }
  }

  return rc;
}

OPENLIBCLI_API int cli_println_p(cli_struct_t *cli, const char *fmt, ...) {
  //-V::2604
  va_list ap;
  int rc = -1;
  int n;

  if (cli == NULL || fmt == NULL) {
    /* Nothing to print to. */
  } else if (cli->print_cb_v != NULL) {
    //-V::2604
    (void)va_start(ap, fmt);
    rc = cli->print_cb_v(cli, CLI_PRINT_KIND_PRINTLN, fmt, ap);
    //-V::2604
    (void)va_end(ap);
  } else {
    char buf[CLI_MAX_OUTPUT_BUF];

    //-V::2604
    (void)va_start(ap, fmt);
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
    //-V:vsnprintf_P:2600
    n = vsnprintf_P(buf, sizeof(buf), fmt, ap);
#else
    n = cli_vsnprintf(buf, sizeof(buf), fmt, ap);
#endif
    //-V::2604
    (void)va_end(ap);

    rc = (n < 0) ? n : (n + 2); /* the documented count includes the \r\n */
    if (n < 0) {
      /* Encoding error: buf contents are unspecified, emit nothing. */
    } else if (cli->print_cb != NULL) {
      cli->print_cb(cli, buf, CLI_PRINT_KIND_PRINTLN);
    } else {
      int written = (n > (int)sizeof(buf) - 1) ? (int)sizeof(buf) - 1 : n;
      cli_print_process_stream(cli, buf, written);
      cli_print_process_stream(cli, "\n", 1);
    }
  }

  return rc;
}

OPENLIBCLI_API int cli_error_p(cli_struct_t *cli, const char *fmt, ...) {
  //-V::2604
  va_list ap;
  int rc = -1;
  int n;

  if (cli == NULL || fmt == NULL) {
    /* Nothing to print to. */
  } else if (cli->print_cb_v != NULL) {
    //-V::2604
    (void)va_start(ap, fmt);
    rc = cli->print_cb_v(cli, CLI_PRINT_KIND_ERROR, fmt, ap);
    //-V::2604
    (void)va_end(ap);
  } else {
    /* Room for the message after its "% " prefix: the whole line fits one output line, so
     * print_transport_cb receives it in one piece, like the terminal shows it. */
    char msg[CLI_MAX_OUTPUT_BUF - 2U];

    //-V::2604
    (void)va_start(ap, fmt);
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
    //-V:vsnprintf_P:2600
    n = vsnprintf_P(msg, sizeof(msg), fmt, ap);
#else
    n = cli_vsnprintf(msg, sizeof(msg), fmt, ap);
#endif
    //-V::2604
    (void)va_end(ap);

    /* As for cli_println(): the line as vsnprintf counts it, with its "% " prefix and \r\n. */
    rc = (n < 0) ? n : (n + 4);
    if (n < 0) {
      /* Encoding error: buf contents are unspecified, emit nothing. */
    } else if (cli->print_cb != NULL) {
      cli->print_cb(cli, msg, CLI_PRINT_KIND_ERROR); /* the kind tells it is an error */
    } else {
      /* Errors bypass filters and always appear — after any output already produced, so a
       * buffered partial line (of a command, or of a callback outside any) is delivered
       * first. Outside a command the cursor may sit on the prompt line: the error starts
       * on a new line below it. */
      bool on_prompt = (cli->exec_depth == 0U);
#if CLI_ENABLE_PRINT_TRANSPORT_CB
      on_prompt = on_prompt && (cli->print_transport_cb == NULL);
#endif
      cli_output_end_line(cli);
      if (on_prompt) {
        cli_input_newline(cli);
      }
      cli_diag(cli, CMD_STR("% "), msg, NULL);
    }
  }

  return rc;
}

OPENLIBCLI_API void cli_print_flush(cli_struct_t *cli) {
#if CLI_HAS_LINE_BUFFER
  if (cli != NULL && cli->filter_line_buf_len > 0) {
    cli_line_buffer_emit(cli, False);
  }
#else
  (void)cli;
#endif
}

#if CLI_ENABLE_PRINT_TRANSPORT_CB
OPENLIBCLI_API void cli_set_print_transport_cb(cli_struct_t *cli, cli_print_transport_fn cb) {
  if (cli != NULL) {
    cli->print_transport_cb = cb;
  }
}
#endif

OPENLIBCLI_API void cli_set_print_cb(cli_struct_t *cli, cli_print_fn cb) {
  if (cli != NULL) {
    cli->print_cb = cb;
  }
}

OPENLIBCLI_API void cli_set_print_cb_v(cli_struct_t *cli, cli_print_v_fn cb) {
  if (cli != NULL) {
    cli->print_cb_v = cb;
  }
}

OPENLIBCLI_API int cli_snprintf(char *buf, size_t size, const char *fmt, ...) {
  //-V::2604
  va_list ap;
  int n;

  //-V::2604
  (void)va_start(ap, fmt);
  n = cli_vsnprintf(buf, size, fmt, ap);
  //-V::2604
  (void)va_end(ap);

  return n;
}

//-V::2604
OPENLIBCLI_API int cli_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
  //-V::2600
  return vsnprintf(buf, size, fmt, ap);
}

OPENLIBCLI_API int cli_sscanf(const char *str, const char *fmt, void *out) {
  int result = 0;

  if (str != NULL && fmt != NULL && out != NULL) {
    /* 1 when the value was stored; no match (0) and an empty string (EOF) are failures. */
    //-V::2600
    result = (sscanf(str, fmt, out) == 1) ? 1 : 0;
  }

  return result;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* Internal String Helpers ---------------------------------------------------------------*/

static size_t cli_strlcpy(char *dst, const char *src, size_t size) {
  size_t i = 0;
  if (size > 1U) {
    while (i < size - 1U && src[i] != '\0') {
      dst[i] = src[i];
      i++;
    }
  }
  if (size > 0U) {
    dst[i] = '\0';
  }
  return i;
}

/**
 * @brief Length of a string held in RAM or (on AVR) program memory.
 *
 * @param[in] src      NUL-terminated string.
 * @param[in] progmem  @p src is in program memory (ignored off AVR).
 *
 * @return Length in characters.
 */
static size_t cli_text_len(const char *src, bool progmem) {
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
  return progmem ? strlen_P(src) : strlen(src);
#else
  (void)progmem;
  return strlen(src);
#endif
}

/**
 * @brief Bounded copy of a string held in RAM or (on AVR) program memory.
 *
 * @param[out] dst      Destination RAM buffer (always NUL-terminated).
 * @param[in]  src      NUL-terminated source.
 * @param[in]  size     Size of @p dst.
 * @param[in]  progmem  @p src is in program memory (ignored off AVR).
 */
static void cli_text_copy(char *dst, const char *src, size_t size, bool progmem) {
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
  if (progmem) {
    (void)cli_strlcpy_P(dst, src, size);
  } else {
    (void)cli_strlcpy(dst, src, size);
  }
#else
  (void)progmem;
  (void)cli_strlcpy(dst, src, size);
#endif
}

#if CLI_ENABLE_PRINT_TRANSPORT_CB
/**
 * @brief Read character @p i of a string in RAM or (on AVR, @p progmem) in flash.
 *
 * @param[in] s        String.
 * @param[in] i        Index (at most its length).
 * @param[in] progmem  @c true when @p s is in flash.
 *
 * @return The character.
 */
static char cli_text_at(const char *s, size_t i, bool progmem) {
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
  char c = progmem ? (char)pgm_read_byte(&s[i]) : s[i];
#else
  char c = s[i];

  (void)progmem;
#endif

  return c;
}
#endif

#if CLI_ENABLE_AUTH
/**
 * @brief Compare two secrets in time independent of where they differ.
 *
 * Always inspects @p max_len bytes positions, so the comparison time reveals
 * neither the length of a matching prefix nor the stored secret's length.
 * Characters after a terminating NUL are never read.
 *
 * @param[in] a        First NUL-terminated string.
 * @param[in] b        Second NUL-terminated string.
 * @param[in] max_len  Positions compared. At least one of the strings must be shorter, so
 *                     a longer other string differs at that string's terminator.
 *
 * @return @c true when both strings are identical.
 */
static bool cli_secret_equal(const char *a, const char *b, size_t max_len) {
  unsigned diff = 0U;
  bool a_end = False;
  bool b_end = False;

  for (size_t i = 0; i < max_len; i++) {
    unsigned char ca = 0U;
    unsigned char cb = 0U;

    if (!a_end) {
      ca = (unsigned char)a[i];
    }
    if (!b_end) {
      cb = (unsigned char)b[i];
    }
    diff |= (unsigned)ca ^ (unsigned)cb;
    a_end = a_end || (ca == 0U);
    b_end = b_end || (cb == 0U);
  }

  return (diff == 0U);
}

/**
 * @brief Erase the whole input buffer (not just its first byte) after a
 *        password has been processed, so the secret does not linger in memory.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_wipe_input(cli_struct_t *cli) {
  volatile char *p = cli->input;
  for (size_t i = 0; i < sizeof(cli->input); i++) {
    p[i] = '\0';
  }
  cli_reset_input(cli);
}
#endif

static bool cli_case_prefix_match(const char *str, const char *prefix) {
  bool match = True;

  while (*prefix != '\0' && match) {
    if (tolower((int)(unsigned char)*str) != tolower((int)(unsigned char)*prefix)) {
      match = False;
    } else {
      str++;
      prefix++;
    }
  }

  return match;
}

/**
 * @brief Case-insensitive string equality (ASCII).
 *
 * Used for exact command matching so it follows the same case rules as prefix
 * matching.
 *
 * @param[in] a  First NUL-terminated string.
 * @param[in] b  Second NUL-terminated string.
 *
 * @return @c true when both strings are equal ignoring ASCII case.
 */
static bool cli_case_equal(const char *a, const char *b) {
  while (*a != '\0' && tolower((int)(unsigned char)*a) == tolower((int)(unsigned char)*b)) {
    a++;
    b++;
  }
  return (*a == '\0' && *b == '\0');
}

/**
 * @brief Test whether @p s can be used as a command keyword.
 *
 * A keyword must be non-empty and consist of printable ASCII characters that the
 * line editor and tokenizer do not treat specially (not @c ?, @c | or @c "),
 * otherwise it could never be typed as a single word. The line editor accepts
 * printable ASCII only, so bytes above 0x7E (UTF-8 included) are rejected too.
 *
 * @param[in] s  NUL-terminated candidate keyword (RAM).
 *
 * @return @c true when @p s is a valid keyword.
 */
static bool cli_keyword_valid(const char *s) {
  bool valid = (s[0] != '\0');

  for (const char *p = s; *p != '\0' && valid; p++) {
    unsigned char c = (unsigned char)*p;
    valid = (c > 0x20U && c < (unsigned char)ASCII_DEL && c != (unsigned char)'?' &&
             c != (unsigned char)ASCII_PIPE && c != (unsigned char)'"');
  }

  return valid;
}

/**
 * @brief Report whether the first @p len characters of @p s leave a double-quoted
 *        string open.
 *
 * Follows the tokenizer rules: @c " toggles quoting, and inside quotes a
 * backslash escapes the following @c " or @c \\.
 *
 * @param[in] s    Input text.
 * @param[in] len  Number of characters of @p s to scan.
 *
 * @return @c true if a quote is open after @p len characters.
 */
static bool cli_quote_open(const char *s, cli_len_t len) {
  bool in_quote = False;

  for (cli_len_t i = 0; i < len; i++) {
    if (in_quote && s[i] == '\\' && i + 1 < len && (s[i + 1] == '"' || s[i + 1] == '\\')) {
      i++;
    } else if (s[i] == '"') {
      in_quote = !in_quote;
    } else {
      /* Ordinary character. */
    }
  }

  return in_quote;
}

/**
 * @brief Skip leading whitespace characters (space, tab).
 *
 * Advances @p p past any consecutive @c ' ' and @c '\\t' characters.
 *
 * @param[in] p  Pointer to the start of a string.
 *
 * @return Pointer to the first non-whitespace character (or the NUL
 *         terminator if the string is all whitespace).
 */
static inline char *cli_skip_spaces(char *p) {
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  return p;
}

#if CLI_ENABLE_PIPE_FILTER
/**
 * @brief Skip non-whitespace characters (the inverse of @c cli_skip_spaces).
 *
 * Advances @p p past any characters that are neither @c ' ' nor @c '\\t',
 * stopping at the first whitespace or NUL terminator.
 *
 * @param[in] p  Pointer to the start of a token.
 *
 * @return Pointer to the first whitespace or NUL after the token.
 */
static inline char *cli_skip_non_spaces(char *p) {
  while (*p != '\0' && *p != ' ' && *p != '\t') {
    p++;
  }
  return p;
}
#endif

/* Raw I/O Primitives -------------------------------------------------------------------*/

/**
 * @brief Write a raw byte buffer to the transport.
 * @param[in] cli  Active CLI session.
 * @param[in] buf  Buffer to transmit.
 * @param[in] len  Number of bytes to transmit (no-op if <= 0).
 */
static void cli_raw_write(cli_struct_t *cli, const uint8_t *buf, cli_transport_buflen_t len) {
  if (cli != NULL && cli->transport.write != NULL) {
    cli_transport_buflen_t sent = 0;

    /* Short writes are continued until everything is out. A negative result, or a write
     * that makes no progress, means the peer is gone (or stuck): remember it so the session
     * engine ends the session instead of writing into a dead transport forever. */
    while (sent < len && !cli->tx_error) {
      cli_transport_ret_t n = cli->transport.write(cli->transport.ctx, &buf[sent], len - sent);
      if (n <= 0) {
        cli->tx_error = True;
      } else {
        sent += (cli_transport_buflen_t)n;
        cli->tx_unflushed = True;
      }
    }
  }
}

/**
 * @brief Write a NUL-terminated string to the transport.
 * @param[in] cli  Active CLI session.
 * @param[in] s    String to transmit; no-op if NULL.
 */
static void cli_write_str(cli_struct_t *cli, const char *s) {
  if (s != NULL) {
    cli_raw_write(cli, (const uint8_t *)s, (cli_transport_buflen_t)strlen(s));
  }
}

/**
 * @brief Write a single character to the transport.
 * @param[in] cli  Active CLI session.
 * @param[in] c    Character to transmit.
 */
static void cli_write_char(cli_struct_t *cli, char c) {
  cli_raw_write(cli, (const uint8_t *)&c, 1);
}

/**
 * @brief Write output text to the transport, translating line endings.
 *
 * Each @c \\n becomes @c \\r\\n and bare @c \\r characters are dropped. Runs of
 * ordinary characters are written with a single transport call.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] data  Text to write (need not be NUL-terminated).
 * @param[in] len   Number of bytes in @p data.
 */
static void cli_write_text(cli_struct_t *cli, const char *data, int len) {
  int start = 0;

  for (int i = 0; i < len; i++) {
    if (data[i] == '\n' || data[i] == '\r') {
      cli_raw_write(cli, (const uint8_t *)&data[start], (cli_transport_buflen_t)(i - start));
      if (data[i] == '\n') {
        cli_write_str(cli, CLI_CRLF);
        cli->out_open = False;
      }
      start = i + 1;
    }
  }
  if (len > start) {
    cli_raw_write(cli, (const uint8_t *)&data[start], (cli_transport_buflen_t)(len - start));
    /* Text after the last newline: a command's line is still open. Output printed outside
     * any command (a callback) is not tracked: the next line ending typed ends its line. */
    cli->out_open = (cli->exec_depth > 0U);
  }
}

/**
 * @brief Flush the transport's send buffer if a flush function is registered and
 *        anything was written since the last flush.
 * @param[in] cli  Active CLI session.
 */
static void cli_flush(cli_struct_t *cli) {
  if (cli->tx_unflushed && cli->transport.flush != NULL) {
    (void)cli->transport.flush(cli->transport.ctx);
  }
  cli->tx_unflushed = False;
}

/* Session Timing Helpers ---------------------------------------------------------------*/

/**
 * @brief Record user activity: restart the idle period and arm the reset-session
 *        idle policy.
 * @param[in] cli  Active CLI session.
 */
static void cli_touch_activity_internal(cli_struct_t *cli) {
#if CLI_ENABLE_IDLE_TIMEOUT
  if (cli != NULL) {
    cli->idle_armed = True;
  }
#endif
  cli_idle_period_restart(cli);
}

#if CLI_ENABLE_IDLE_TIMEOUT
/**
 * @brief Test whether the session is in the state a restart would produce.
 *
 * Nothing typed, nobody logged in (waiting for a username, or no login at all), user exec
 * at the root of the command tree, no history: restarting such a session would change
 * nothing and only print the banner again. Keys that leave it there (Enter on an empty
 * line, a redraw) do not make a reset due.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true when a restart would leave the session as it is.
 */
static bool cli_session_at_start(const cli_struct_t *cli) {
  bool at_start = (cli->input_len == 0 && cli->nav_depth == 0U &&
                   cli->context == CLI_CMD_ROOT && cli->mode == CLI_MODE_EXEC &&
                   cli->privilege == CLI_PRIV_USER);

#if CLI_ENABLE_HISTORY
  at_start = at_start && (cli->history_count == (cli_history_idx_t)0);
#endif
#if CLI_ENABLE_AUTH
  /* A session that requires a login starts at the username prompt; one that does not has
   * no login at all (one that has just been required would start at the login prompt). */
  at_start = at_start && (cli->auth_state == CLI_AUTH_USERNAME ||
                          (cli->auth_state == CLI_AUTH_NONE && !cli->require_auth));
#endif

  return at_start;
}
#endif

#if CLI_ENABLE_TIME_SOURCE && (CLI_ENABLE_IDLE_TIMEOUT || CLI_ENABLE_PERIODIC_CALLBACK ||          \
                               CLI_ENABLE_AUTH || CLI_ENABLE_LINE_WRAP)
/**
 * @brief Move a timestamp from one clock to another, keeping the time elapsed since it.
 *
 * @param[in] ts         Timestamp on the old clock.
 * @param[in] had_clock  @c false when there was no old clock (the period starts now).
 * @param[in] old_now    Current reading of the old clock.
 * @param[in] new_now    Current reading of the new clock.
 *
 * @return The timestamp on the new clock.
 */
static uint32_t cli_rebase_ts(uint32_t ts, bool had_clock, uint32_t old_now, uint32_t new_now) {
  return had_clock ? new_now - (old_now - ts) : new_now;
}
#endif

/**
 * @brief Start a new idle period without counting it as user activity.
 * @param[in] cli  Active CLI session.
 */
static void cli_idle_period_restart(cli_struct_t *cli) {
#if CLI_ENABLE_IDLE_TIMEOUT && CLI_ENABLE_TIME_SOURCE
  if (cli != NULL && cli->time_source != NULL) {
    cli->last_action_ts = cli->time_source(cli->time_source_ctx);
  }
#else
  (void)cli;
#endif
}

#if CLI_ENABLE_TIME_SOURCE && ENV_IS_OS_ENVIRONMENT
/**
 * @brief Default monotonic time source installed by @c cli_init().
 *
 * Uses @c GetTickCount64 on Windows and @c clock_gettime(CLOCK_MONOTONIC) on
 * POSIX. Bare-metal targets do not have a library default; supply
 * @c cli_platform_struct_t.now_sec to @c cli_init().
 *
 * @param[in] ctx  Unused; required by the @c cli_time_fn signature.
 *
 * @return Monotonic time in seconds.
 */
static uint32_t cli_default_time_source(void *ctx) {
  (void)ctx;
  uint32_t now_sec = 0;

#if ENV_IS_WINDOWS
  now_sec = (uint32_t)(GetTickCount64() / 1000U);
#elif ENV_IS_OS_ENVIRONMENT
#if defined(CLOCK_MONOTONIC)
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    now_sec = (uint32_t)ts.tv_sec;
  } else {
    now_sec = (uint32_t)time(NULL);
  }
#else
  now_sec = (uint32_t)time(NULL);
#endif
#endif

  return now_sec;
}
#endif

#if CLI_ENABLE_IDLE_TIMEOUT
/**
 * @brief Execute the idle-timeout action for a session.
 *
 * Invokes the registered @c idle_timeout_cb if set; otherwise applies the
 * configured @c idle_timeout_policy (reset or close).
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c CLI_OK if the session continues, otherwise the code it ended with (it is
 *         stopped).
 */
static int8_t cli_handle_idle_timeout(cli_struct_t *cli) {
  int8_t rc = CLI_OK;

  if (cli->idle_timeout_cb != NULL) { //>! user callback
    rc = cli->idle_timeout_cb(cli);
    if (rc == CLI_OK) {
      /* Callback kept the session alive: start a new idle period. */
      cli_idle_period_restart(cli);
    } else {
      /* Any other code ends the session (also when called from the main loop, outside an
       * engine tick): the expiry is handled once, not again on the next check. */
      cli->session_state = CLI_SESSION_STOP;
    }
  } else {
    if (cli->idle_timeout_policy == CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION) {
      /* The restart moves below the prompt line (delivering what was printed so far); the
       * message follows there, before the new session's banner and prompt. The restarted
       * session is disarmed until the user types again, so an unattended session is reset
       * once instead of every timeout period. */
      cli_restart_session(cli);
      CLI_WSTR(cli, "% Idle timeout. Session restarted.\r\n");
    } else if (cli->idle_timeout_policy == CLI_IDLE_TIMEOUT_POLICY_CLOSE) {
      cli_input_newline(cli);
      CLI_WSTR(cli, "% Idle timeout.\r\n");
      cli->session_state = CLI_SESSION_STOP;
      rc = CLI_ERR_QUIT;
    } else {
      /* CLI_IDLE_TIMEOUT_POLICY_IGNORE */
    }
  }

  return rc;
}
#endif

/* Output Line Processing ---------------------------------------------------------------*/

/**
 * @brief Emit one output line, or one piece of a longer line, through the active print path.
 *
 * Unless the pipe filter hides it, it is delivered either to @c print_transport_cb as a
 * NUL-terminated string without a trailing newline, or to the default
 * transport. There the line ends with @c \r\n after its last piece: the pieces of a
 * long line stay one line on the terminal, also when the filter hides its last piece.
 *
 * @param[in] cli             Active CLI session.
 * @param[in] line            NUL-terminated output line or piece.
 * @param[in] emit            @c false when the pipe filter hides it.
 * @param[in] line_continues  @c true when more pieces of this line follow.
 */
#if CLI_HAS_LINE_BUFFER
static void cli_print_emit(cli_struct_t *cli, const char *line, bool emit, bool line_continues) {
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  if (cli->print_transport_cb != NULL) {
    if (emit) {
      cli->print_transport_cb(cli, line);
    }
  } else
#endif
  {
    if (emit) {
      cli_write_str(cli, line);
      cli->out_open = True;
    }
    if (!line_continues && cli->out_open) {
      cli_write_str(cli, CLI_CRLF);
      cli->out_open = False;
    }
  }
}

#if CLI_ENABLE_PIPE_FILTER
/**
 * @brief Number of characters at the end of a full line buffer that stay for the next
 *        piece of the same line.
 *
 * The filter judges a piece together with these characters (@c cli_line_buffer_emit()):
 * a pattern that starts in the piece is seen whole there, and one that starts in the last
 * <tt>strlen(pattern) - 1</tt> characters, which go out with the next piece, is seen whole
 * with that one. A pattern longer than the buffer can never be seen whole: nothing stays.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return Characters to keep (fewer than the buffer holds: each piece has at least one).
 */
static cli_len_t cli_filter_overlap(const cli_struct_t *cli) {
  cli_len_t keep = 0;

  if (cli->filter_type == CLI_FILTER_GREP || cli->filter_type == CLI_FILTER_EXCLUDE ||
      cli->filter_type == CLI_FILTER_BEGIN) {
    size_t pattern_len = strlen(cli->filter_pattern);

    if (pattern_len > 1U && pattern_len <= (size_t)CLI_MAX_OUTPUT_BUF - 1U) {
      keep = (cli_len_t)(pattern_len - 1U);
    }
  }

  return keep;
}
#endif

/**
 * @brief Emit the buffered output text as one line (or one piece of a longer line) and
 *        empty the buffer.
 * @param[in] cli             Active CLI session.
 * @param[in] line_continues  @c true when the buffer is full and the line goes on: the
 *                            text that follows is the rest of this line for the filter.
 */
static void cli_line_buffer_emit(cli_struct_t *cli, bool line_continues) {
  cli_len_t keep = 0;
  cli_len_t piece_len;
  char kept_first;
  bool emit = True;

#if CLI_ENABLE_PIPE_FILTER
  if (line_continues) {
    keep = cli_filter_overlap(cli);
  }
#endif
  cli->filter_line_buf[cli->filter_line_buf_len] = '\0';
#if CLI_ENABLE_PIPE_FILTER
  /* Judged on all the text buffered, the characters that stay for the next piece included
   * (see cli_filter_overlap()). */
  emit = cli_filter_line(cli, cli->filter_line_buf);
#endif
  piece_len = (cli_len_t)(cli->filter_line_buf_len - keep);
  kept_first = cli->filter_line_buf[piece_len];
  cli->filter_line_buf[piece_len] = '\0';
  cli->filter_line_buf_len = 0;
  cli_print_emit(cli, cli->filter_line_buf, emit, line_continues);
  if (keep > 0) {
    cli->filter_line_buf[piece_len] = kept_first;
    (void)memmove(cli->filter_line_buf, &cli->filter_line_buf[piece_len], (size_t)keep);
    cli->filter_line_buf_len = keep;
  }
#if CLI_ENABLE_PIPE_FILTER
  cli->filter_line_cont = line_continues;
#endif
}
#endif

/**
 * @brief Route command output text to the transport.
 *
 * While a pipe filter is active or a @c print_transport_cb is installed, output
 * must be judged / delivered as whole lines: characters are accumulated in
 * @c filter_line_buf until a @c \\n is encountered, at which point the buffered
 * text is emitted as one logical line. A line longer than
 * @c CLI_MAX_OUTPUT_BUF - 1 characters is emitted in pieces of that size, so no
 * output is lost. Otherwise the text is written straight to the transport, so
 * partial lines appear immediately. Carriage returns are ignored in both paths.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] data  Character stream to process.
 * @param[in] len   Number of bytes available in @p data.
 */
static void cli_print_process_stream(cli_struct_t *cli, const char *data, int len) {
#if CLI_HAS_LINE_BUFFER
  bool line_mode = (cli->filter_line_buf_len > 0);
#if CLI_ENABLE_PIPE_FILTER
  line_mode = line_mode || (cli->filter_type != CLI_FILTER_NONE);
#endif
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  line_mode = line_mode || (cli->print_transport_cb != NULL);
#endif

  if (line_mode) {
    for (int i = 0; i < len; i++) {
      char c = data[i];

      if (c == '\n') {
        cli_line_buffer_emit(cli, False);
      } else if (c != '\r') {
        if (cli->filter_line_buf_len >= (int)CLI_MAX_OUTPUT_BUF - 1) {
          cli_line_buffer_emit(cli, True); /* buffer full: deliver this piece, keep going */
        }
        cli->filter_line_buf[cli->filter_line_buf_len++] = c;
      } else {
        /* To silence MISRA */
      }
    }
  } else {
    cli_write_text(cli, data, len);
  }
#else
  cli_write_text(cli, data, len);
#endif
}

/**
 * @brief Finish the current command-output line, if one is open.
 *
 * Delivers a buffered partial line and terminates a partial line already
 * written to the terminal, so whatever follows (the next prompt, an error)
 * starts on a fresh line in every output mode.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_output_end_line(cli_struct_t *cli) {
#if CLI_HAS_LINE_BUFFER
  if (cli->filter_line_buf_len > 0) {
    cli_line_buffer_emit(cli, False);
  }
#endif
  if (cli->out_open) {
    CLI_WSTR(cli, CLI_CRLF);
    cli->out_open = False;
  }
}

/**
 * @brief Print an error line: a @c cli_error() message, or an engine error for the command
 *        line being run (unknown command, too many arguments, ...).
 *
 * Delivered after any output already produced (an open line is ended first, so a nested
 * @c cli_exec() does not break into it), past the pipe filter, and to
 * @c print_transport_cb when one is set (in pieces of at most @c CLI_MAX_OUTPUT_BUF - 1
 * characters, as every line it receives). Line endings in @p arg are handled as in
 * command output: a @c \\n starts a new line, a @c \\r is dropped.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] msg   Message with its "% " prefix (in flash on AVR: @c CMD_STR()).
 * @param[in] arg   Text placed after @p msg (in RAM), or @c NULL.
 * @param[in] tail  Text placed after @p arg (in flash on AVR), or @c NULL.
 */
static void cli_diag(cli_struct_t *cli, const char *msg, const char *arg, const char *tail) {
  cli_output_end_line(cli);
#if CLI_ENABLE_PRINT_TRANSPORT_CB
  if (cli->print_transport_cb != NULL) {
    const char *parts[3] = {msg, arg, tail};
    const bool in_flash[3] = {CLI_TEXT_PROGMEM, False, CLI_TEXT_PROGMEM};
    char line[CLI_MAX_OUTPUT_BUF];
    size_t len = 0U;

    for (size_t p = 0U; p < 3U; p++) {
      for (size_t i = 0U; parts[p] != NULL && cli_text_at(parts[p], i, in_flash[p]) != '\0'; i++) {
        char c = cli_text_at(parts[p], i, in_flash[p]);

        /* A line ending delivers the line; a full buffer delivers a piece of it. */
        if (c == '\n' || len == sizeof(line) - 1U) {
          line[len] = '\0';
          cli->print_transport_cb(cli, line);
          len = 0U;
        }
        if (c != '\n' && c != '\r') {
          line[len] = c;
          len++;
        }
      }
    }
    line[len] = '\0';
    cli->print_transport_cb(cli, line);
  } else
#endif
  {
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
    cli_write_str_P(cli, msg);
#else
    cli_write_str(cli, msg);
#endif
    if (arg != NULL) {
      /* Text from a command or the user (a cli_error() message, a word typed): its line
       * endings are written as in command output. */
      cli_write_text(cli, arg, (int)strlen(arg));
    }
    if (tail != NULL) {
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
      cli_write_str_P(cli, tail);
#else
      cli_write_str(cli, tail);
#endif
    }
    cli_write_text(cli, "\n", 1); /* ends the line, also one cli_write_text() left open */
  }
}

#if !defined(__AVR__) && !defined(ARDUINO_ARCH_AVR)
/**
 * @brief Send a NUL-terminated RAM string through the command output path.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] s    String to print.
 */
static void cli_print_str(cli_struct_t *cli, const char *s) {
  cli_print_process_stream(cli, s, (int)strlen(s));
}
#endif

/**
 * @brief While a recalled history entry is shown, keep the edit just made to it as the
 *        line restored at the tip (@c CLI_HISTORY_RESTORE_PREBROWSE_LINE), so moving on
 *        through the history does not lose it.
 * @param[in] cli  Active CLI session.
 */
static void cli_history_capture_edited_preview(cli_struct_t *cli) {
#if CLI_ENABLE_HISTORY && CLI_HISTORY_RESTORE_PREBROWSE_LINE
  if (cli != NULL && cli->history_nav > 0) {
    (void)cli_strlcpy(cli->history_saved, cli->input, CLI_MAX_INPUT_LEN);
  }
#else
  (void)cli;
#endif
}

/* Line Editing -------------------------------------------------------------------------*/

#if CLI_ENABLE_LINE_WRAP
/**
 * @brief Test whether cursor motion follows the terminal's line wrapping: an ANSI
 *        terminal of known width (@c cli_set_terminal_width()).
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true when a line longer than one row is edited across its rows.
 */
static bool cli_wrap_aware(const cli_struct_t *cli) {
  return cli->ansi_supported && cli->term_width > 0U;
}

/**
 * @brief Move the terminal cursor along one axis with a CSI sequence.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] from  Row or column the cursor is at.
 * @param[in] to    Row or column to move to.
 * @param[in] back  CSI final byte that moves towards smaller values (@c A up, @c D left).
 * @param[in] fwd   CSI final byte that moves towards larger values (@c B down, @c C right).
 */
static void cli_cursor_step(cli_struct_t *cli, uint32_t from, uint32_t to, char back, char fwd) {
  if (from != to) {
    char seq[16]; /* ESC [ <up to 10 digits> <final> NUL */
    size_t pos = sizeof(seq) - 1U;
    uint32_t n = (to > from) ? (to - from) : (from - to);

    static const char digits[] = "0123456789";

    seq[pos] = '\0';
    pos--;
    if (to > from) {
      seq[pos] = fwd;
    } else {
      seq[pos] = back;
    }
    do {
      pos--;
      seq[pos] = digits[n % 10U];
      n /= 10U;
    } while (n > 0U);
    pos--;
    seq[pos] = (char)ASCII_LSBRACKET;
    pos--;
    seq[pos] = (char)ASCII_ESC;
    cli_write_str(cli, &seq[pos]);
  }
}

/**
 * @brief Finish text just written up to input position @p pos (at least one character
 *        must have been written).
 *
 * Text that exactly fills a terminal row leaves the cursor waiting at the row's last
 * column for the next character (deferred wrap), where no position can be addressed: the
 * cursor is moved to the start of the next row, where position @p pos is.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] pos  Input position the text ends at.
 */
static void cli_cursor_settle(cli_struct_t *cli, cli_len_t pos) {
  if (cli_wrap_aware(cli)) {
    uint32_t offset = (uint32_t)cli->prompt_len + (uint32_t)pos;

    if (offset > 0U && (offset % cli->term_width) == 0U) {
      CLI_WSTR(cli, CLI_CRLF);
    }
  }
}

/**
 * @brief Ask an ANSI terminal for its width.
 *
 * The cursor moves as far right as it goes, the terminal is asked for its position and
 * the cursor returns to the start of the row. The reply arrives as input
 * (<tt>ESC [ row ; column R</tt>) and sets the width (@c cli_process_escape()). A terminal
 * that does not answer leaves the width as it was; with a clock the query is then given up
 * after @c CLI_TERM_WIDTH_QUERY_TIMEOUT_SEC (@c cli_term_width_query_expire()).
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_term_width_query(cli_struct_t *cli) {
  if (cli->ansi_supported) {
    CLI_WSTR(cli, "\x1b"
                  "[999C\x1b"
                  "[6n\r");
    cli->term_width_query = True;
#if CLI_ENABLE_TIME_SOURCE
    if (cli->time_source != NULL) {
      cli->term_width_query_ts = cli->time_source(cli->time_source_ctx);
    }
#endif
  }
}

/**
 * @brief Test whether the terminal's width reply is being received: a query is pending and
 *        the escape parser is inside a CSI sequence (its rest may come in a later tick).
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true while the reply may be in progress.
 */
static bool cli_term_width_reply_open(const cli_struct_t *cli) {
  return cli->term_width_query &&
         (cli->esc_state == ESC_STATE_ESC || cli->esc_state == ESC_STATE_CSI ||
          cli->esc_state == ESC_STATE_CSI_PARAM || cli->esc_state == ESC_STATE_CSI_REST);
}

#if CLI_ENABLE_TIME_SOURCE
/**
 * @brief Give up a width query the terminal has not answered in time.
 *
 * A terminal answers at once; one that has not after @c CLI_TERM_WIDTH_QUERY_TIMEOUT_SEC
 * does not support the query. Waiting on would take a key that sends the same bytes as the
 * reply (a modified F3, <tt>ESC [ 1 ; 5 R</tt>) for it. A reply already being received
 * (@c cli_term_width_reply_open()) is let finish: its last bytes are not a key.
 *
 * @param[in] cli  Active CLI session (a query is pending).
 */
static void cli_term_width_query_expire(cli_struct_t *cli) {
  if (cli->time_source != NULL && !cli_term_width_reply_open(cli)) {
    uint32_t now = cli->time_source(cli->time_source_ctx);

    if ((uint32_t)(now - cli->term_width_query_ts) >= (uint32_t)CLI_TERM_WIDTH_QUERY_TIMEOUT_SEC) {
      cli->term_width_query = False;
    }
  }
}
#endif

/**
 * @brief Measure the escape sequence a text starts with, as a terminal reads it
 *        (ECMA-48, ECMA-35).
 *
 * - CSI (<tt>ESC [</tt>, e.g. colours): parameter and intermediate bytes, then a final
 *   byte.
 * - Control strings (<tt>ESC ]</tt> OSC, e.g. a window title; <tt>ESC P</tt> DCS,
 *   <tt>ESC X</tt> SOS, <tt>ESC ^</tt> PM, <tt>ESC _</tt> APC): up to BEL, or up to the
 *   ESC of the closing <tt>ESC \\</tt>, a sequence of its own.
 * - Any other: intermediate bytes, then a final byte (a character set: <tt>ESC ( B</tt>,
 *   <tt>ESC # 8</tt>), or a final byte alone.
 *
 * A byte that cannot continue the sequence (a control character, another ESC, the end of
 * the text) ends it early and is not part of it.
 *
 * @param[in] s  Text starting with ESC.
 *
 * @return Bytes of the sequence, at least 1 (the ESC).
 */
static size_t cli_text_escape_len(const char *s) {
  size_t i = 1U;
  unsigned char c = (unsigned char)s[1];

  if (c == (unsigned char)ASCII_LSBRACKET) {
    i++;
    while ((unsigned char)s[i] >= 0x20U && (unsigned char)s[i] <= 0x3FU) {
      i++;
    }
    if ((unsigned char)s[i] >= 0x40U && (unsigned char)s[i] <= 0x7EU) {
      i++;
    }
  } else if (c == (unsigned char)']' || c == (unsigned char)'P' || c == (unsigned char)'X' ||
             c == (unsigned char)'^' || c == (unsigned char)'_') {
    i++;
    while (s[i] != '\0' && s[i] != (char)ASCII_BELL && s[i] != (char)ASCII_ESC) {
      i++;
    }
    if (s[i] == (char)ASCII_BELL) {
      i++;
    }
  } else {
    while ((unsigned char)s[i] >= 0x20U && (unsigned char)s[i] <= 0x2FU) {
      i++;
    }
    if ((unsigned char)s[i] >= 0x30U && (unsigned char)s[i] <= 0x7EU) {
      i++;
    }
  }

  return i;
}

/**
 * @brief Count the terminal columns a prompt takes, from the start of a row.
 *
 * Escape sequences (@c cli_text_escape_len()) and control characters take none, except
 * a tab, which moves to the next tab stop. A UTF-8 character takes one (its continuation
 * bytes none); characters shown two columns wide (CJK) are counted as one.
 *
 * @param[in] s  NUL-terminated prompt text.
 *
 * @return Number of columns.
 */
static cli_len_t cli_text_columns(const char *s) {
  cli_len_t columns = 0;
  size_t i = 0U;

  while (s[i] != '\0') {
    unsigned char c = (unsigned char)s[i];

    if (c == (unsigned char)ASCII_ESC) {
      i += cli_text_escape_len(&s[i]);
    } else {
      if (c == (unsigned char)ASCII_TAB) {
        columns = (columns / CLI_TAB_STOP + 1) * CLI_TAB_STOP;
      } else if (c >= 0x20U && c != (unsigned char)ASCII_DEL && (c & 0xC0U) != 0x80U) {
        columns++;
      } else {
        /* Another control character, or a UTF-8 continuation byte. */
      }
      i++;
    }
  }

  return columns;
}

/**
 * @brief Use a new terminal width, drawing the line on screen again when its layout changes.
 *
 * The width can change while a line is shown: the terminal's reply to a width query arrives
 * after the prompt was drawn (session start, Ctrl+L), and a Telnet client reports each
 * resize. Where that line now lies on screen depends on what the terminal did with it (a
 * resize may reflow it), so a line that reaches the end of a row at either width is drawn
 * again on a fresh row below. A line within one row at both widths stays as it is.
 *
 * @param[in] cli      Active CLI session.
 * @param[in] columns  New width; 0 = unknown.
 */
static void cli_term_width_apply(cli_struct_t *cli, uint16_t columns) {
  uint16_t old = cli->term_width;
  bool shown = (cli->session_state == CLI_SESSION_RUN && cli->exec_depth == 0U &&
                cli->ansi_supported);

  cli->term_width = columns;
#if CLI_ENABLE_AUTH
  /* While a login line is handled no prompt is on screen; during a lockout none at all. */
  shown = shown && !cli->auth_line_pending && cli->auth_state != CLI_AUTH_LOCKOUT;
#endif
  if (shown && columns != old) {
    uint32_t end = (uint32_t)cli->prompt_len + (uint32_t)cli->input_len;

#if CLI_ENABLE_AUTH
    if (cli_auth_secret_input(cli)) {
      end = (uint32_t)cli->prompt_len; /* a password typed so far is not on screen */
    }
#endif
    if ((old > 0U && end >= old) || (columns > 0U && end >= columns)) {
      CLI_WSTR(cli, CLI_CRLF "\x1b"
                             "[J");
      cli_redisplay_input(cli);
    }
  }
}
#endif

/**
 * @brief Move the terminal cursor from input position @p from (where it is) to @p to.
 *
 * When the terminal's width is known (@c CLI_ENABLE_LINE_WRAP), the rows and columns of
 * both positions follow from the prompt length and the cursor moves by rows and columns,
 * so a line longer than one row is edited across its rows. Otherwise it moves back with
 * backspaces and forward by writing the characters again, on one row.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] from  Input position the cursor is at.
 * @param[in] to    Input position to move to.
 */
static void cli_cursor_goto(cli_struct_t *cli, cli_len_t from, cli_len_t to) {
#if CLI_ENABLE_LINE_WRAP
  if (cli_wrap_aware(cli)) {
    uint32_t width = cli->term_width;
    uint32_t a = (uint32_t)cli->prompt_len + (uint32_t)from;
    uint32_t b = (uint32_t)cli->prompt_len + (uint32_t)to;

    cli_cursor_step(cli, a / width, b / width, 'A', 'B');
    cli_cursor_step(cli, a % width, b % width, 'D', 'C');
  } else
#endif
      if (to < from) {
    for (cli_len_t i = to; i < from; i++) {
      cli_write_char(cli, ASCII_BS);
    }
  } else {
    cli_raw_write(cli, (const uint8_t *)&cli->input[from], (cli_transport_buflen_t)(to - from));
  }
}

/**
 * @brief End the line on screen (prompt and what was typed) before something is printed
 *        below it: a command's output, help, a message, the next prompt.
 *
 * On a terminal of known width (@c CLI_ENABLE_LINE_WRAP) the cursor first moves past the
 * end of the input, which may span several rows below it; a password typed so far is not
 * on screen.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_input_newline(cli_struct_t *cli) {
  bool new_row = True;

#if CLI_ENABLE_LINE_WRAP
  if (cli_wrap_aware(cli)) {
    cli_len_t shown = cli->input_len;
    cli_len_t cursor = cli->cursor;
    uint32_t end;

#if CLI_ENABLE_AUTH
    if (cli_auth_secret_input(cli)) {
      shown = 0;
      cursor = 0;
    }
#endif
    cli_cursor_goto(cli, cursor, shown);
    /* Text that filled its last row already left the cursor at the start of a new one. */
    end = (uint32_t)cli->prompt_len + (uint32_t)shown;
    new_row = (end == 0U || (end % cli->term_width) != 0U);
  }
#endif
  if (new_row) {
    CLI_WSTR(cli, CLI_CRLF);
  }
}

/**
 * @brief Redraw the entire input line from column 0.
 *
 * Moves to the beginning of the line, reprints the prompt and input buffer,
 * then repositions the cursor at @c cli->cursor. The cursor is on a row of its own
 * (callers print what comes before on the rows above).
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_redraw_line(cli_struct_t *cli) {
  CLI_WSTR(cli, "\r");
  cli_show_prompt(cli);

  if (cli->input_len > 0) {
    cli_raw_write(cli, (const uint8_t *)cli->input, (cli_transport_buflen_t)cli->input_len);
#if CLI_ENABLE_LINE_WRAP
    cli_cursor_settle(cli, cli->input_len);
#endif
  }

  /* Clear what an earlier, longer line left behind: on the rows below too when the line
   * may span several. */
#if CLI_ENABLE_LINE_WRAP
  if (cli_wrap_aware(cli)) {
    CLI_WSTR(cli, "\x1b"
                  "[J");
  } else
#endif
      if (cli->ansi_supported) {
    CLI_WSTR(cli, "\x1b"
                  "[K");
  } else {
    /* A dumb terminal cannot clear. */
  }

  cli_cursor_goto(cli, cli->input_len, cli->cursor);
}

/**
 * @brief Move the cursor by a signed relative offset.
 *
 * Applies @p delta to the current cursor position and forwards the result to
 * @c cli_move_cursor, which clamps the final position to valid input bounds.
 *
 * @param[in] cli    Active CLI session.
 * @param[in] delta  Relative movement (+right, -left).
 */
static void cli_move_cursor_delta(cli_struct_t *cli, int16_t delta) {
  if (delta >= 0) {
    cli_move_cursor(cli, cli->cursor + delta);
  } else {
    cli_len_t d = -delta;
    cli_move_cursor(cli, (d > cli->cursor) ? 0 : cli->cursor - d);
  }
}

/**
 * @brief Move the cursor to the end of the current input line.
 *
 * Convenience wrapper around @c cli_move_cursor using @c input_len as the
 * target position.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_move_cursor_end(cli_struct_t *cli) {
  cli_move_cursor(cli, cli->input_len);
}

/**
 * @brief Move the logical and display cursor to an absolute position.
 * @param[in] cli  Active CLI session.
 * @param[in] pos  Target position (clamped to [0, input_len]).
 */
static void cli_move_cursor(cli_struct_t *cli, cli_len_t pos) {
  if (pos > cli->input_len) {
    pos = cli->input_len;
  }

  cli_cursor_goto(cli, cli->cursor, pos);
  cli->cursor = pos;
}

/**
 * @brief Insert a character at the current cursor position, shifting right.
 * @param[in] cli  Active CLI session.
 * @param[in] c    Character to insert.
 */
static void cli_insert_char(cli_struct_t *cli, char c) {
  if (cli->input_len >= (int)CLI_MAX_INPUT_LEN - 1) {
    cli_write_char(cli, '\a');
  } else {
    /* Shift right */
    (void)memmove(&cli->input[cli->cursor + 1], &cli->input[cli->cursor],
                  (size_t)(cli->input_len - cli->cursor));
    cli->input[cli->cursor] = c;
    cli->input_len++;
    cli->input[cli->input_len] = '\0';

    /* Rewrite from cursor to end, then reposition */
    cli_raw_write(cli, (const uint8_t *)&cli->input[cli->cursor], cli->input_len - cli->cursor);
#if CLI_ENABLE_LINE_WRAP
    cli_cursor_settle(cli, cli->input_len);
#endif
    cli_cursor_goto(cli, cli->input_len, cli->cursor + 1);
    cli->cursor++;
    cli_history_capture_edited_preview(cli);
  }
}

/**
 * @brief Delete the character under the cursor (forward delete).
 * @param[in] cli  Active CLI session.
 */
static void cli_delete_char(cli_struct_t *cli) {
  cli_delete_range(cli, cli->cursor, cli->cursor + 1);
}

/**
 * @brief Delete input positions [@p from, @p to); the cursor ends at @p from.
 * @param[in] cli   Active CLI session.
 * @param[in] from  First position deleted.
 * @param[in] to    Position after the last one deleted (at most @c input_len).
 */
static void cli_delete_range(cli_struct_t *cli, cli_len_t from, cli_len_t to) {
  if (from < to && to <= cli->input_len) {
    cli_len_t count = to - from;

    cli_move_cursor(cli, from);
    (void)memmove(&cli->input[from], &cli->input[to], (size_t)(cli->input_len - to));
    cli->input_len -= count;
    cli->input[cli->input_len] = '\0';

    /* Rewrite the tail, erase what it leaves behind, reposition */
    cli_raw_write(cli, (const uint8_t *)&cli->input[from], cli->input_len - from);
#if CLI_ENABLE_LINE_WRAP
    if (cli_wrap_aware(cli)) {
      if (from < cli->input_len) {
        cli_cursor_settle(cli, cli->input_len); /* only after text that was written */
      }
      CLI_WSTR(cli, "\x1b"
                    "[J");
      cli_cursor_goto(cli, cli->input_len, from);
    } else
#endif
    {
      for (cli_len_t i = 0; i < count; i++) {
        cli_write_char(cli, ' ');
      }
      cli_cursor_goto(cli, cli->input_len + count, from);
    }
    cli_history_capture_edited_preview(cli);
  }
}

/**
 * @brief Delete the character before the cursor (backspace).
 * @param[in] cli  Active CLI session.
 */
static void cli_backspace(cli_struct_t *cli) {
  if (cli->cursor > 0) {
    /* Keep terminal cursor in sync with logical cursor before delete. */
    cli_cursor_goto(cli, cli->cursor, cli->cursor - 1);
    cli->cursor--;
    cli_delete_char(cli);
  }
}

/**
 * @brief Erase from the cursor to the end of the input line (Ctrl+K).
 * @param[in] cli  Active CLI session.
 */
static void cli_kill_line(cli_struct_t *cli) {
  /* Erase from cursor to end (on the rows below too when the line spans several) */
#if CLI_ENABLE_LINE_WRAP
  if (cli_wrap_aware(cli)) {
    CLI_WSTR(cli, "\x1b"
                  "[J");
  } else
#endif
  {
    cli_len_t erase = cli->input_len - cli->cursor;
    for (cli_len_t i = 0; i < erase; i++) {
      cli_write_char(cli, ' ');
    }

    for (cli_len_t i = 0; i < erase; i++) {
      cli_write_char(cli, ASCII_BS);
    }
  }

  cli->input_len = cli->cursor;
  cli->input[cli->input_len] = '\0';
  cli_history_capture_edited_preview(cli);
}

/**
 * @brief Start of the word before the cursor, spaces before the cursor included (Ctrl+W,
 *        Esc B). A word is a run of non-spaces.
 * @param[in] cli  Active CLI session.
 * @return Input position.
 */
static cli_len_t cli_word_start(const cli_struct_t *cli) {
  cli_len_t pos = cli->cursor;

  while (pos > 0 && cli->input[pos - 1] == ' ') {
    pos--;
  }
  while (pos > 0 && cli->input[pos - 1] != ' ') {
    pos--;
  }

  return pos;
}

/**
 * @brief End of the word at or after the cursor, spaces before it included (Esc F, D, L, U).
 * @param[in] cli  Active CLI session.
 * @return Input position.
 */
static cli_len_t cli_word_end(const cli_struct_t *cli) {
  cli_len_t pos = cli->cursor;

  while (pos < cli->input_len && cli->input[pos] == ' ') {
    pos++;
  }
  while (pos < cli->input_len && cli->input[pos] != ' ') {
    pos++;
  }

  return pos;
}

/**
 * @brief Change the case of input positions [cursor, @p to); the cursor ends at @p to.
 * @param[in] cli    Active CLI session.
 * @param[in] to     Position after the last one changed (at most @c input_len).
 * @param[in] upper  @c true for upper case, @c false for lower case.
 */
static void cli_change_case(cli_struct_t *cli, cli_len_t to, bool upper) {
  if (cli->cursor < to && to <= cli->input_len) {
    for (cli_len_t i = cli->cursor; i < to; i++) {
      int c = (int)(unsigned char)cli->input[i];
      cli->input[i] = (char)(upper ? toupper(c) : tolower(c));
    }
    cli_rewrite_range(cli, cli->cursor, to);
  }
}

/**
 * @brief Swap the character before the cursor with the one at it, or the last two at the
 *        end of the line (Ctrl+T); the cursor ends after both.
 * @param[in] cli  Active CLI session.
 */
static void cli_transpose_chars(cli_struct_t *cli) {
  if (cli->cursor > 0 && cli->input_len >= 2) {
    cli_len_t at = (cli->cursor < cli->input_len) ? cli->cursor : (cli_len_t)(cli->cursor - 1);
    char c = cli->input[at - 1];

    cli->input[at - 1] = cli->input[at];
    cli->input[at] = c;
    cli_rewrite_range(cli, at - 1, at + 1);
  }
}

/**
 * @brief Show input positions [@p from, @p to) again after they changed in place; the
 *        cursor ends at @p to.
 * @param[in] cli   Active CLI session.
 * @param[in] from  First position changed.
 * @param[in] to    Position after the last one changed (after @p from, at most
 *                  @c input_len).
 */
static void cli_rewrite_range(cli_struct_t *cli, cli_len_t from, cli_len_t to) {
  cli_move_cursor(cli, from);
  cli_raw_write(cli, (const uint8_t *)&cli->input[from], to - from);
#if CLI_ENABLE_LINE_WRAP
  cli_cursor_settle(cli, to);
#endif
  cli->cursor = to;
  cli_history_capture_edited_preview(cli);
}

/**
 * @brief Show the prompt for what is asked for now, with what was typed so far.
 *
 * The command prompt, or a credential prompt (a password is never shown); nothing during
 * a lockout. Used at the start of a line: after a command, and after output that was not
 * caused by the user's own line (a @c cli_exec() from a callback).
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_redisplay_input(cli_struct_t *cli) {
  bool editor = True;

#if CLI_ENABLE_AUTH
  editor = !cli_state_is_auth_input(cli);
  if (cli->auth_state == CLI_AUTH_USERNAME) {
    cli_show_username_prompt(cli);
    cli_raw_write(cli, (const uint8_t *)cli->input, (cli_transport_buflen_t)cli->input_len);
#if CLI_ENABLE_LINE_WRAP
    if (cli->input_len > 0) {
      cli_cursor_settle(cli, cli->input_len); /* only after text that was written */
    }
#endif
  } else if (cli_auth_secret_input(cli)) {
    CLI_WSTR(cli, CLI_PASSWORD_PROMPT); /* nothing typed is shown after it */
#if CLI_ENABLE_LINE_WRAP
    cli->prompt_len = (cli_len_t)(sizeof(CLI_PASSWORD_PROMPT) - 1U);
    cli_cursor_settle(cli, 0);
#endif
  } else {
    /* The command line, or a lockout (no prompt). */
  }
#endif
  if (!editor) {
    /* Credential prompt shown above. */
  } else if (cli->input_len > 0) {
    cli_redraw_line(cli);
  } else {
    cli_show_prompt(cli);
  }
  cli_flush(cli);
}

#if CLI_ENABLE_AUTH
/**
 * @brief Test whether the prompt for what is asked for, when that changes (a login or
 *        password prompt requested by a command or a callback), is shown at once.
 *
 * Inside a command it is shown once the command has finished, after its output
 * (@c cli_after_command(), @c cli_exec()); while a login line is handled, once the line is
 * done (@c cli_auth_handle()); before the session runs, the session start shows it.
 * Outside any command it is shown at once: the caller ends the line on screen
 * (@c cli_input_newline()) before it resets the input, and shows the new prompt
 * (@c cli_redisplay_input()) afterwards.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true when the caller shows the change now.
 */
static bool cli_prompt_change_now(const cli_struct_t *cli) {
  return (cli->exec_depth == 0U && cli->session_state == CLI_SESSION_RUN &&
          !cli->auth_line_pending);
}

/**
 * @brief Show the login prompt; the name typed follows it on screen.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_show_username_prompt(cli_struct_t *cli) {
  CLI_WSTR(cli, CLI_USERNAME_PROMPT);
#if CLI_ENABLE_LINE_WRAP
  cli->prompt_len = (cli_len_t)(sizeof(CLI_USERNAME_PROMPT) - 1U);
  cli_cursor_settle(cli, 0);
#endif
}
#endif

/* AVR PROGMEM Helpers ------------------------------------------------------------------*/

#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
/**
 * @brief Write a PROGMEM string to the active transport.
 *
 * Reads bytes from AVR program memory and emits them one-by-one through
 * @c cli_write_char().
 *
 * @param[in] cli  Active CLI session.
 * @param[in] s_P  NUL-terminated string stored in PROGMEM.
 */
static void cli_write_str_P(cli_struct_t *cli, const char *s_P) {
  char c;
  while ((c = (char)pgm_read_byte(s_P++)) != '\0') {
    cli_write_char(cli, c);
  }
}

/**
 * @brief Send a PROGMEM string through the command output path.
 *
 * Copies the string from program memory in small chunks so the pipe filter
 * and line routing apply exactly as for RAM strings.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] s_P  NUL-terminated string stored in PROGMEM.
 */
static void cli_print_str_P(cli_struct_t *cli, const char *s_P) {
  char chunk[16];
  int n = 0;
  char c;

  while ((c = (char)pgm_read_byte(s_P++)) != '\0') {
    chunk[n++] = c;
    if (n == (int)sizeof(chunk)) {
      cli_print_process_stream(cli, chunk, n);
      n = 0;
    }
  }
  cli_print_process_stream(cli, chunk, n);
}

/**
 * @brief Copy a PROGMEM string into a RAM buffer.
 *
 * Behaves like a bounded @c strlcpy for AVR program-memory sources.
 *
 * @param[out] dst    Destination RAM buffer.
 * @param[in]  src_P  Source NUL-terminated string in PROGMEM.
 * @param[in]  size   Size of @p dst in bytes.
 *
 * @return Number of bytes copied to @p dst, excluding the terminator.
 */
static size_t cli_strlcpy_P(char *dst, const char *src_P, size_t size) {
  size_t i = 0;
  if (size > 1) {
    char c;
    while (i < size - 1 && (c = (char)pgm_read_byte(src_P + i)) != '\0') {
      dst[i++] = c;
    }
  }
  if (size > 0) {
    dst[i] = '\0';
  }
  return i;
}
#endif

/* Prompt Construction and Display ------------------------------------------------------*/

/**
 * @brief Print the current mode/privilege prompt to the transport.
 *
 * Builds a prompt of the form @c "hostname(mode)# " or @c "hostname> ",
 * respecting the active context stack and @c show_prompt flag.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_show_prompt(cli_struct_t *cli) {
  if (cli != NULL) {
    /* Large enough for "hostname(mode)# " and for "<submenu name>> ". */
#if CLI_ENABLE_MODE_NAMES
    char prompt[CLI_MAX_PROMPT_LEN + CLI_MAX_MODE_NAME_LEN + CLI_MAX_NAME_LEN + 8];
#else
    char prompt[CLI_MAX_PROMPT_LEN + CLI_MAX_NAME_LEN + 8];
#endif
    size_t pos = 0;
    bool emitted = False;

    if (cli->context != CLI_CMD_ROOT) {
      cli_cmd_handle_t cur = cli->context;
      if (cli_handle_valid(cli, cur)) {
        pos = cli_strlcpy(&prompt[pos], cli->cmd_pool[cur].name, sizeof(prompt));
        prompt[pos++] = '>';
        prompt[pos++] = ' ';
        prompt[pos] = '\0';
        cli_write_str(cli, prompt);
#if CLI_ENABLE_LINE_WRAP
        cli->prompt_len = cli_text_columns(prompt); /* a name may hold colours, UTF-8 */
        cli_cursor_settle(cli, 0);
#endif
        cli_flush(cli);
        emitted = True;
      }
    }

    if (!emitted) {
      pos = pos + cli_strlcpy(&prompt[pos], cli->hostname, sizeof(prompt) - pos);

#if CLI_ENABLE_MODE_NAMES
      const char *mode_name = cli_mode_name(cli, cli->mode);
      if (mode_name != NULL) {
        prompt[pos++] = '(';
        pos = pos + cli_strlcpy(&prompt[pos], mode_name, sizeof(prompt) - pos);
        prompt[pos++] = ')';
      }
#endif

      if (cli->privilege >= CLI_PRIV_PRIVILEGED) {
        prompt[pos++] = '#';
      } else {
        prompt[pos++] = '>';
      }

      prompt[pos++] = ' ';
      prompt[pos] = '\0';

      cli_write_str(cli, prompt);
#if CLI_ENABLE_LINE_WRAP
      cli->prompt_len = cli_text_columns(prompt); /* a hostname may hold colours, UTF-8 */
      cli_cursor_settle(cli, 0);
#endif
      cli_flush(cli);
    }
  }
}

/* History ------------------------------------------------------------------------------*/

#if CLI_ENABLE_HISTORY
/**
 * @brief Append a line to the session command history ring.
 *
 * Entries are stored contiguously in @c history_buf in insertion order; when the
 * new entry does not fit after the newest one it wraps to offset 0. Only the
 * oldest entries whose bytes would be overwritten are evicted, so the history
 * always keeps the most recent commands that fit. Duplicates of the most-recent
 * entry are silently dropped.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] line  Non-empty command line, shorter than @c CLI_MAX_INPUT_LEN: an input line,
 *                  so it fits (@c CLI_HISTORY_BUF_SIZE >= @c CLI_MAX_INPUT_LEN is checked at
 *                  compile time).
 */
static void cli_history_add(cli_struct_t *cli, const char *line) {
  bool add = True;

  if (cli->history_count > 0) {
    cli_history_idx_t prev =
        (cli_history_idx_t)((cli->history_head + CLI_MAX_HISTORY - 1) % CLI_MAX_HISTORY);
    if (strcmp(line, &cli->history_buf[cli->history_off[prev]]) == 0) {
      add = False;
    }
  }

  if (add) {
    cli_history_idx_t needed = (cli_history_idx_t)(strlen(line) + 1U);
    cli_history_idx_t off = (cli_history_idx_t)0;

    if (cli->history_count > 0) {
      cli_history_idx_t prev =
          (cli_history_idx_t)((cli->history_head + CLI_MAX_HISTORY - 1) % CLI_MAX_HISTORY);
      off = (cli_history_idx_t)(cli->history_off[prev] +
                                (int)strlen(&cli->history_buf[cli->history_off[prev]]) + 1);
    }

    /* Compared as room left (off is at most the buffer size): the sum could overflow a
     * 16-bit int for a buffer near the cli_history_idx_t limit. */
    if (needed > CLI_HISTORY_BUF_SIZE - off) {
      off = (cli_history_idx_t)0; /* Entries are never split across the buffer end. */
    }

    /* The slot at history_head is reused; when the ring is full it holds the oldest entry. */
    if (cli->history_count == (cli_history_idx_t)CLI_MAX_HISTORY) {
      cli->history_count--;
    }

    /* Evict from the oldest end until the new bytes no longer overlap a live entry. */
    while (cli->history_count > 0 && cli_history_overlaps(cli, off, needed)) {
      cli->history_count--;
    }

    (void)memcpy(&cli->history_buf[off], line, (size_t)needed);
    cli->history_off[cli->history_head] = (cli_history_idx_t)off;

    cli->history_head = (cli_history_idx_t)((cli->history_head + 1) % CLI_MAX_HISTORY);
    //-V::1051
    if (cli->history_count < CLI_MAX_HISTORY) {
      cli->history_count++;
    }
  }
}

/**
 * @brief Test whether the byte range [@p off, @p off + @p len) overlaps any live
 *        history entry.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] off  Start offset in @c history_buf.
 * @param[in] len  Length of the range in bytes.
 *
 * @return @c true if at least one stored entry would be overwritten.
 */
static bool cli_history_overlaps(const cli_struct_t *cli, cli_history_idx_t off,
                                 cli_history_idx_t len) {
  bool overlap = False;

  for (cli_history_idx_t k = 1; k <= cli->history_count && !overlap; k++) {
    cli_history_idx_t idx = cli_history_index(cli, k);
    int start = cli->history_off[idx];
    int end = start + (int)strlen(&cli->history_buf[start]) + 1;
    overlap = ((int)off < end && start < (int)off + (int)len);
  }

  return overlap;
}

/**
 * @brief Compute the ring-buffer index for history entry at @p offset.
 * @param[in] cli     Active CLI session.
 * @param[in] offset  1 = most recent, 2 = second most recent, etc.
 * @return Ring-buffer index into @c cli->history[].
 */
static cli_history_idx_t cli_history_index(const cli_struct_t *cli, cli_history_idx_t offset) {
  /* offset 1 = most recent, 2 = second most recent, ... */
  return (cli_history_idx_t)((cli->history_head - offset + CLI_MAX_HISTORY * 2) % CLI_MAX_HISTORY);
}

/**
 * @brief Erase the current input area without redrawing the prompt.
 * @param[in] cli  Active CLI session.
 */
static void cli_history_clear_displayed_input(cli_struct_t *cli) {
  cli_len_t len = cli->input_len;

  cli_cursor_goto(cli, cli->cursor, 0);
#if CLI_ENABLE_LINE_WRAP
  if (cli_wrap_aware(cli)) {
    CLI_WSTR(cli, "\x1b"
                  "[J"); /* the rows below too */
  } else
#endif
  {
    for (cli_len_t i = 0; i < len; i++) {
      cli_write_char(cli, ' ');
    }

    for (cli_len_t i = 0; i < len; i++) {
      cli_write_char(cli, ASCII_BS);
    }
  }

  cli->input[0] = '\0';
  cli->input_len = 0;
  cli->cursor = 0;
}

/**
 * @brief Move the history cursor backward or forward by one entry.
 *
 * When moving up from the tip, the current editable line is saved into
 * @c history_saved so it can be restored when navigating back down to the tip; editing a
 * recalled entry replaces it (@c cli_history_capture_edited_preview()), so that edit is
 * what returns at the tip.
 * Rendering uses an in-place erase/write sequence so the prompt itself is not
 * redrawn.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] dir  Navigation direction: @c CLI_HISTORY_NAV_PREV or
 *                 @c CLI_HISTORY_NAV_NEXT.
 */
static void cli_history_navigate(cli_struct_t *cli, cli_history_nav_dir_enum_t dir) {
  bool can_navigate = True;

  if (dir == CLI_HISTORY_NAV_PREV) {
#if CLI_HISTORY_RESTORE_PREBROWSE_LINE
    if (cli->history_nav == 0) {
      /* Save current editing line. */
      (void)cli_strlcpy(cli->history_saved, cli->input, CLI_MAX_INPUT_LEN);
    }
#endif
    if (cli->history_nav >= cli->history_count) {
      can_navigate = False;
    } else {
      cli->history_nav++;
    }
  } else {
    if (cli->history_nav == 0) {
      can_navigate = False;
    } else {
      cli->history_nav--;
    }
  }

  if (!can_navigate) {
    cli_write_char(cli, '\a');
  } else {
    cli_history_clear_displayed_input(cli);
    if (cli->history_nav == 0) {
#if CLI_HISTORY_RESTORE_PREBROWSE_LINE
      (void)cli_strlcpy(cli->input, cli->history_saved, CLI_MAX_INPUT_LEN);
#else
      cli->input[0] = '\0';
#endif
    } else {
      cli_history_idx_t idx = cli_history_index(cli, cli->history_nav);
      (void)cli_strlcpy(cli->input, &cli->history_buf[cli->history_off[idx]], CLI_MAX_INPUT_LEN);
    }
    cli->input_len = (int)strlen(cli->input);
    cli->cursor = cli->input_len;
    cli_write_str(cli, cli->input);
#if CLI_ENABLE_LINE_WRAP
    if (cli->input_len > 0) {
      cli_cursor_settle(cli, cli->input_len); /* only after text that was written */
    }
#endif
  }
}

#endif /* CLI_ENABLE_HISTORY */

/* Tokeniser ----------------------------------------------------------------------------*/

/**
 * @brief Split @p buf in-place into tokens and fill @p argv.
 *
 * Tokens are separated by spaces / tabs. A double-quoted section (@c "a b")
 * is part of the current token and may contain spaces, @c | and @c ?; inside
 * quotes @c \\" and @c \\\\ stand for a literal quote and backslash. Quotes are
 * removed from the stored token, so @c ab"c d"e yields @c "abc de".
 *
 * @param[in,out] buf       Mutable input buffer (unquoted in-place).
 * @param[out]    argv      Receives pointers into @p buf; terminated with NULL.
 * @param[in]     max_args  Maximum entries in @p argv (including sentinel NULL).
 * @param[out]    argc_out  Number of tokens stored, always < @p max_args.
 *
 * @return @c CLI_TOKENIZE_OK, @c CLI_TOKENIZE_TOO_MANY (extra tokens not stored),
 *         or @c CLI_TOKENIZE_UNTERMINATED (the last stored token has an open quote).
 */
static cli_tokenize_status_enum_t cli_tokenize(char *buf, const char *argv[], cli_argc_t max_args,
                                               cli_argc_t *argc_out) {
  cli_tokenize_status_enum_t status = CLI_TOKENIZE_OK;
  cli_argc_t argc = 0;
  char *p = buf;
  bool more = True; /* words left in the line */

  while (more && status == CLI_TOKENIZE_OK) {
    p = cli_skip_spaces(p);
    if (*p == '\0') {
      more = False;
    } else if (argc >= max_args - 1) {
      status = CLI_TOKENIZE_TOO_MANY;
    } else {
      char *start = p;
      char *w = p; /* Write position; never ahead of p. */
      bool in_quote = False;

      while (*p != '\0' && (in_quote || (*p != ' ' && *p != '\t'))) {
        if (*p == '"') {
          in_quote = !in_quote;
          p++;
        } else if (in_quote && *p == '\\' && (p[1] == '"' || p[1] == '\\')) {
          *w = p[1];
          w++;
          p = &p[2];
        } else {
          *w = *p;
          w++;
          p++;
        }
      }

      /* Taken before the word is ended: the terminator may overwrite the separator. */
      char *next = (*p != '\0') ? &p[1] : p;
      *w = '\0';
      p = next;
      argv[argc] = start;
      argc++;

      if (in_quote) {
        status = CLI_TOKENIZE_UNTERMINATED;
      }
    }
  }

  argv[argc] = NULL;
  *argc_out = argc;
  return status;
}

/* Command Tree Traversal ----------------------------------------------------------------*/

/**
 * @brief Print-callback that displays a single command's name and help text.
 *
 * Intended for use as a @c cli_match_cb_t with @c cli_foreach_match. Help text
 * starts at column @c CLI_HELP_NAME_COL (at least one space after the name).
 *
 * @param[in]     cli    Active CLI session.
 * @param[in]     h      Command handle of the node to display.
 * @param[in]     text   Matched keyword (unused: the command is listed by @p label).
 * @param[in]     label  The command's name, or the alias that reaches it here.
 * @param[in,out] match  Its @c help state: @c any is set; @c as_output selects the
 *                       command-output path (pipe filter applies) instead of a direct
 *                       terminal write.
 *
 * @return Always @c true (continue iteration).
 */
static bool cli_print_help_cb(cli_struct_t *cli, cli_cmd_handle_t h, const char *text,
                              const char *label, cli_match_ctx_struct_t *match) {
  cli_help_ctx_struct_t *ctx = &match->help;
  char line[CLI_HELP_LINE_SIZE];
  size_t pos = 0;

  (void)text;
  ctx->any = True;
  pos = cli_strlcpy(line, "  ", sizeof(line));
  pos = pos + cli_strlcpy(&line[pos], label, sizeof(line) - pos);
#if CLI_ENABLE_COMMAND_HELP
  const char *help = cli->cmd_pool[h].help;

  if (help[0] != '\0') {
    do {
      line[pos++] = ' ';
    } while (pos < CLI_HELP_NAME_COL);
    pos = pos + cli_strlcpy(&line[pos], help, sizeof(line) - pos);
  }
#else
  (void)h;
#endif
  line[pos] = '\0';

  if (ctx->as_output) {
    cli_print_process_stream(cli, line, (int)pos);
    cli_print_process_stream(cli, "\n", 1);
  } else {
    cli_write_str(cli, line);
    CLI_WSTR(cli, CLI_CRLF);
  }
  return True;
}

/**
 * @brief Find all commands under @p parent matching @p word (prefix).
 *
 * Scans the command pool and invokes @p cb for each match. When @p word is
 * empty every visible child of @p parent is reported.
 *
 * With @p first_word, the built-ins listed at the level follow (in a submenu) or join (at the
 * top level, in registration order) the level's commands.
 *
 * @param[in] cli         Active CLI session.
 * @param[in] word        Prefix to match, or empty string for all.
 * @param[in] parent      The level, or the command whose subcommands are listed.
 * @param[in] first_word  @p word is the first word of the line; @p parent is the level.
 * @param[in] cb          Callback for each match.
 * @param[in] ctx         Passed through to @p cb.
 */
static void cli_foreach_match(cli_struct_t *cli, const char *word, cli_cmd_handle_t parent,
                              bool first_word, cli_match_cb_t cb, cli_match_ctx_struct_t *ctx) {
  bool keep_going = True;
  bool builtins = first_word && cli_builtins_listed(parent);
  int passes = (builtins && parent != CLI_CMD_ROOT) ? 2 : 1;

  for (int pass = 0; pass < passes && keep_going; pass++) {
    bool own_pass = (pass == 0);
    bool builtin_pass = builtins && (pass == passes - 1);

    for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && keep_going; i++) {
      const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];
      const char *text = NULL;
      const char *label = cmd->name;

      if (CLI_CMD_IS_HIDDEN(cmd)) {
        /* Never listed: a hidden command runs only by its full keyword. */
      } else if (own_pass && cli_cmd_selectable(cli, cmd, parent)) {
        text = cli_cmd_prefix_text(cmd, word);
      } else if (builtin_pass && cli_builtin_offered(cli, i)) {
        text = cli_builtin_keyword(cli, cmd, word, parent, &label);
      } else {
        /* Not listed here in this pass. */
      }
      if (text != NULL) {
        keep_going = cb(cli, i, text, label, ctx);
      }
    }
  }
}

/**
 * @brief Test whether @p cmd is a live child of @p parent usable in the current
 *        privilege level and mode (hidden commands included).
 *
 * A container without a handler counts only while one of its subcommands is usable:
 * otherwise it could do nothing and would only reveal that the subcommands exist.
 *
 * @param[in] cli     Active CLI session.
 * @param[in] cmd     Command node (an element of @c cli->cmd_pool).
 * @param[in] parent  Expected parent handle.
 *
 * @return @c true if the command may be matched.
 */
static bool cli_cmd_selectable(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                               cli_cmd_handle_t parent) {
  bool selectable = (cmd->parent == parent && cli_cmd_usable(cli, cmd));

  if (selectable && !cli_cmd_runnable(cmd)) {
    selectable = cli_cmd_handler_below(cli, (cli_cmd_handle_t)(cmd - cli->cmd_pool));
  }

  return selectable;
}

/**
 * @brief Test whether @p cmd is in use and allowed at the session's privilege level and in
 *        its mode (hidden commands included).
 *
 * A built-in (or a command below one) registered for a mode also works in every level
 * entered from that mode: @c end in a configuration sub-mode.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] cmd  Command node.
 *
 * @return @c true if the session may use the command.
 */
static bool cli_cmd_usable(const cli_struct_t *cli, const cli_cmd_struct_t *cmd) {
  bool usable = CLI_CMD_IS_IN_USE(cmd) && cmd->privilege <= cli->privilege;

  if (usable && !cli_mode_includes(cli->mode, cmd->mode)) {
    usable = cli_mode_entered(cli, cmd->mode) &&
             cli_is_within(cli, (cli_cmd_handle_t)(cmd - cli->cmd_pool), CLI_CMD_BUILTIN);
  }

  return usable;
}

/**
 * @brief Test whether the session is in a level where @p mode's commands work, or in one
 *        entered from such a level.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] mode  Mode a command is registered for.
 *
 * @return @c true if the current level or a saved one includes @p mode.
 */
static bool cli_mode_entered(const cli_struct_t *cli, cli_mode_t mode) {
  bool entered = cli_mode_includes(cli->mode, mode);

  for (uint8_t i = 0U; i < cli->nav_depth && !entered; i++) {
    entered = cli_mode_includes(cli->nav_stack[i].mode, mode);
  }

  return entered;
}

/**
 * @brief Test whether a command registered for @p cmd_mode is usable in @p mode: the same
 *        mode, @c CLI_MODE_ANY, or user exec within privileged exec.
 */
static bool cli_mode_includes(cli_mode_t mode, cli_mode_t cmd_mode) {
  return (cmd_mode == CLI_MODE_ANY) || (cmd_mode == mode) ||
         (cmd_mode == CLI_MODE_EXEC && mode == CLI_MODE_ENABLE);
}

/**
 * @brief Test whether a command with a handler lies below @p container and is reached from
 *        it through usable commands only (@c cli_cmd_usable()): the command itself and every
 *        command between the two.
 *
 * Each usable command with a handler is followed up its parent links, so the tree is never
 * searched downwards.
 *
 * @param[in] cli        Active CLI session.
 * @param[in] container  Command node to look below.
 *
 * @return @c true when such a command exists.
 */
static bool cli_cmd_handler_below(const cli_struct_t *cli, cli_cmd_handle_t container) {
  bool found = False;

  for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && !found; i++) {
    const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];

    if (cli_cmd_usable(cli, cmd) && cli_cmd_runnable(cmd)) {
      cli_cmd_handle_t node = cmd->parent;
      bool usable_path = True;

      /* Each step moves one level up; a tree cannot be deeper than the pool. */
      for (cli_poolsize_t steps = 0;
           steps <= cli->cmd_pool_size && node != container && usable_path; steps++) {
        usable_path = cli_handle_valid(cli, node) && cli_cmd_usable(cli, &cli->cmd_pool[node]);
        if (usable_path) {
          node = cli->cmd_pool[node].parent;
        }
      }
      found = (node == container);
    }
  }

  return found;
}

/**
 * @brief Test whether @p cmd has a handler to run (registered with or without a context).
 *
 * @param[in] cmd  Command node.
 *
 * @return @c true if the command can be executed; @c false for a container node.
 */
static bool cli_cmd_runnable(const cli_cmd_struct_t *cmd) {
  bool runnable = (cmd->callback != NULL);

#if CLI_ENABLE_COMMAND_CONTEXT
  runnable = runnable || (cmd->ctx_callback != NULL);
#endif

  return runnable;
}

/**
 * @brief Run @p cmd's handler: with its context when it was registered with one.
 *
 * @p cmd must be runnable (@c cli_cmd_runnable()). The handler may remove its own command,
 * which clears @p cmd: nothing of it is read once the handler runs.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] cmd   Command node to run.
 * @param[in] name  The command's name, held apart from the node.
 * @param[in] argc  Number of tokens in @p argv (@p argv[0] is the command word).
 * @param[in] argv  Tokens.
 *
 * @return The handler's result.
 */
static int8_t cli_cmd_run(cli_struct_t *cli, const cli_cmd_struct_t *cmd, const char *name,
                          cli_argc_t argc, const char *argv[]) {
  int8_t rc;

#if CLI_ENABLE_COMMAND_CONTEXT
  if (cmd->ctx_callback != NULL) {
    rc = cmd->ctx_callback(cli, name, argc, argv, cmd->context);
  } else {
    rc = cmd->callback(cli, name, argc, argv);
  }
#else
  rc = cmd->callback(cli, name, argc, argv);
#endif

  return rc;
}

/**
 * @brief Return the keyword of @p cmd that @p word matched, ignoring case: the name or
 *        alias equal to @p word, otherwise the first (name, then aliases) starting with it.
 *
 * An exact keyword comes first: "int" typed for a command named "interface" with the
 * alias "int" matched the alias, and completion must not widen it to the name.
 *
 * @param[in] cmd   Command node.
 * @param[in] word  Typed (possibly partial) word; "" matches the name.
 *
 * @return The matching name / alias, or @c NULL when none matches.
 */
static const char *cli_cmd_prefix_text(const cli_cmd_struct_t *cmd, const char *word) {
  const char *text = NULL;

#if CLI_ENABLE_ALIASES
  for (cli_len_t a = 0; a < cmd->num_aliases && text == NULL; a++) {
    if (cli_case_equal(cmd->aliases[a], word)) {
      text = cmd->aliases[a];
    }
  }
#endif
  if (text == NULL && cli_case_prefix_match(cmd->name, word)) {
    text = cmd->name;
  }
#if CLI_ENABLE_ALIASES
  for (cli_len_t a = 0; a < cmd->num_aliases && text == NULL; a++) {
    if (cli_case_prefix_match(cmd->aliases[a], word)) {
      text = cmd->aliases[a];
    }
  }
#endif

  return text;
}

/**
 * @brief Test whether @p word is exactly the name or an alias of @p cmd,
 *        ignoring case.
 *
 * @param[in] cmd   Command node.
 * @param[in] word  Typed word.
 *
 * @return @c true on an exact (case-insensitive) match.
 */
static bool cli_cmd_exact(const cli_cmd_struct_t *cmd, const char *word) {
  bool exact = cli_case_equal(cmd->name, word);

#if CLI_ENABLE_ALIASES
  for (cli_len_t a = 0; a < cmd->num_aliases && !exact; a++) {
    exact = cli_case_equal(cmd->aliases[a], word);
  }
#endif

  return exact;
}

/**
 * @brief Test whether @p name is already the name or an alias of a sibling under
 *        @p parent that can be visible in the same mode.
 *
 * Two commands collide when one is usable in the other's mode (@c cli_mode_includes()): the
 * second one could never be selected by name.
 *
 * @param[in] cli     Active CLI session.
 * @param[in] parent  Parent of the new name.
 * @param[in] mode    Mode of the new name.
 * @param[in] name    Keyword to check (RAM).
 * @param[in] ignore  Node excluded from the check (the node receiving an alias), or
 *                    @c CLI_CMD_INVALID.
 *
 * @return @c true if the name is taken.
 */
static bool cli_name_taken(const cli_struct_t *cli, cli_cmd_handle_t parent, cli_mode_t mode,
                           const char *name, cli_cmd_handle_t ignore) {
  bool taken = False;

  for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && !taken; i++) {
    const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];
    if (i != ignore && CLI_CMD_IS_IN_USE(cmd) && cli_same_namespace(cmd->parent, parent) &&
        (cli_mode_includes(cmd->mode, mode) || cli_mode_includes(mode, cmd->mode))) {
      taken = cli_cmd_exact(cmd, name);
    }
  }

  return taken;
}

/**
 * @brief Test whether children of @p a and @p b share keywords: same parent, or the top level
 *        and the built-ins (listed together at the top level).
 */
static bool cli_same_namespace(cli_cmd_handle_t a, cli_cmd_handle_t b) {
  bool a_top = (a == CLI_CMD_ROOT || a == CLI_CMD_BUILTIN);
  bool b_top = (b == CLI_CMD_ROOT || b == CLI_CMD_BUILTIN);

  return (a == b) || (a_top && b_top);
}

/**
 * @brief Register a command node (shared by @c cli_add_command and
 *        @c cli_add_command_duplicate).
 *
 * @param[in] cli            Active CLI session.
 * @param[in] parent         Parent handle, @c CLI_CMD_ROOT or @c CLI_CMD_BUILTIN.
 * @param[in] name           Keyword.
 * @param[in] name_progmem   @p name is in program memory (AVR).
 * @param[in] callback       Handler, or @c NULL for a container node.
 * @param[in] privilege      Required privilege.
 * @param[in] mode           Required mode.
 * @param[in] help           Help text, or @c NULL.
 * @param[in] help_progmem   @p help is in program memory (AVR).
 *
 * @return New handle, or @c CLI_CMD_INVALID.
 */
static cli_cmd_handle_t cli_add_command_impl(cli_struct_t *cli, cli_cmd_handle_t parent,
                                             const char *name, bool name_progmem,
                                             cli_cmd_handler_fn callback, cli_priv_t privilege,
                                             cli_mode_t mode, const char *help, bool help_progmem) {
  cli_cmd_handle_t handle = CLI_CMD_INVALID;

  if (cli == NULL || cli->cmd_pool == NULL || name == NULL) {
    /* Invalid arguments. */
  } else if (parent != CLI_CMD_ROOT && parent != CLI_CMD_BUILTIN &&
             !cli_handle_valid(cli, parent)) {
    /* Parent must be the top level, the built-ins or a live node (e.g. not the result of a
     * failed add). */
  } else if (cli_text_len(name, name_progmem) >= (size_t)CLI_MAX_NAME_LEN) {
    /* A truncated keyword would silently register a different command name. */
  } else if (cli->cmd_pool_count >= cli->cmd_pool_size) {
    (void)cli_println(cli, "ERROR: Command pool full (%d/%d)", cli->cmd_pool_count,
                      cli->cmd_pool_size);
  } else {
    for (cli_cmd_handle_t i = 0; i < cli->cmd_pool_size; i++) {
      cli_cmd_struct_t *cmd = &cli->cmd_pool[i];

      if (!CLI_CMD_IS_IN_USE(cmd)) {
        /* Build the node in the free slot; it only becomes live once it is valid (a slot
         * that is not in use is ignored by cli_name_taken()). */
        (void)memset(cmd, 0, sizeof(*cmd));
        cli_text_copy(cmd->name, name, sizeof(cmd->name), name_progmem);

        /* Reject names the tokenizer can never produce as one word, and duplicates. */
        if (cli_keyword_valid(cmd->name) &&
            !cli_name_taken(cli, parent, mode, cmd->name, CLI_CMD_INVALID)) {
#if CLI_ENABLE_COMMAND_HELP
          if (help != NULL) {
            cli_text_copy(cmd->help, help, sizeof(cmd->help), help_progmem);
          }
#else
          (void)help;
          (void)help_progmem;
#endif
          cmd->callback = callback;
          cmd->privilege = privilege;
          cmd->mode = mode;
          cmd->parent = parent;
          CLI_CMD_SET_IN_USE(cmd);
          cli->cmd_pool_count++;
          handle = i;
        } else {
          (void)memset(cmd, 0, sizeof(*cmd));
        }
        break;
      }
    }
  }

  return handle;
}

/**
 * @brief Test whether a usable command of @p level (hidden ones included) has exactly
 *        @p keyword as its name or an alias, taking it from the built-ins there.
 */
static bool cli_level_has_keyword(const cli_struct_t *cli, cli_cmd_handle_t level,
                                  const char *keyword) {
  bool found = False;

  for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && !found; i++) {
    const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];

    found = cli_cmd_selectable(cli, cmd, level) && cli_cmd_exact(cmd, keyword);
  }

  return found;
}

/**
 * @brief Return the first alias of the built-in @p cmd that starts with @p word and that
 *        @p level doesn't take, or @c NULL.
 */
static const char *cli_cmd_free_alias(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                                      const char *word, cli_cmd_handle_t level) {
  const char *text = NULL;

#if CLI_ENABLE_ALIASES
  for (cli_len_t a = 0; a < cmd->num_aliases && text == NULL; a++) {
    if (cli_case_prefix_match(cmd->aliases[a], word) &&
        !cli_level_has_keyword(cli, level, cmd->aliases[a])) {
      text = cmd->aliases[a];
    }
  }
#else
  (void)cli;
  (void)cmd;
  (void)word;
  (void)level;
#endif

  return text;
}

/**
 * @brief Return the keyword of the built-in @p cmd that @p word reaches at @p level (one the
 *        level doesn't take), or @c NULL.
 *
 * @param[out] label  The keyword a list names it by: its name, or that alias when the level
 *                    takes the name.
 */
static const char *cli_builtin_keyword(const cli_struct_t *cli, const cli_cmd_struct_t *cmd,
                                       const char *word, cli_cmd_handle_t level,
                                       const char **label) {
  const char *text = cli_cmd_prefix_text(cmd, word);

  if (text != NULL && cli_level_has_keyword(cli, level, text)) {
    text = cli_cmd_free_alias(cli, cmd, word, level);
  }
  *label = cmd->name;
  if (text != NULL && cli_level_has_keyword(cli, level, cmd->name)) {
    *label = text;
  }

  return text;
}

/**
 * @brief Lookup result: the exact match, else the only abbreviation; @c CLI_ERR for none,
 *        @c CLI_ERR_AMBIG for several.
 */
static int8_t cli_match_result(cli_cmd_handle_t exact, cli_len_t count, cli_cmd_handle_t first,
                               cli_cmd_handle_t *out) {
  int8_t rc;

  if (exact != CLI_CMD_INVALID) {
    *out = exact;
    rc = CLI_OK;
  } else if (count == 0) {
    rc = CLI_ERR;
  } else if (count == 1) {
    *out = first;
    rc = CLI_OK;
  } else {
    rc = CLI_ERR_AMBIG;
  }

  return rc;
}

/**
 * @brief Resolve @p word among the subcommands of @p parent (words after the first).
 *
 * @return @c CLI_OK (stored in @p *out), @c CLI_ERR or @c CLI_ERR_AMBIG.
 */
static int8_t cli_resolve_one(cli_struct_t *cli, const char *word, cli_cmd_handle_t parent,
                              cli_cmd_handle_t *out) {
  cli_cmd_handle_t first = CLI_CMD_INVALID;
  cli_cmd_handle_t exact = CLI_CMD_INVALID;
  cli_len_t count = 0;
  /* An empty word (a quoted "") names no command: as a prefix it would match them all. */
  cli_poolsize_t scan = (word[0] != '\0') ? cli->cmd_pool_size : 0;

  for (cli_poolsize_t i = 0; i < scan; i++) {
    const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];

    if (!cli_cmd_selectable(cli, cmd, parent)) {
      /* Not a subcommand the session can use. */
    } else if (cli_cmd_exact(cmd, word)) {
      /* An exact (case-insensitive) name always wins; hidden commands match only exactly. */
      if (exact == CLI_CMD_INVALID) {
        exact = i;
      }
    } else if (!CLI_CMD_IS_HIDDEN(cmd) && cli_cmd_prefix_text(cmd, word) != NULL) {
      count++;
      if (count == 1) {
        first = i;
      }
    } else {
      /* Not a match. */
    }
  }

  return cli_match_result(exact, count, first, out);
}

/**
 * @brief Test whether @p parent has a direct child the session can use now.
 *
 * Only children allowed at the current privilege and mode count (hidden ones included):
 * a command whose subcommands are all out of reach takes arguments and is no submenu,
 * so it behaves the same as without them and does not reveal they exist.
 *
 * @param[in] cli     Active CLI session.
 * @param[in] parent  Parent command handle.
 *
 * @return @c true when such a child exists, otherwise @c false.
 */
static bool cli_cmd_has_children(const cli_struct_t *cli, cli_cmd_handle_t parent) {
  bool has_children = False;

  for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && !has_children; i++) {
    has_children = cli_cmd_selectable(cli, &cli->cmd_pool[i], parent);
  }

  return has_children;
}

#if CLI_ENABLE_ALIASES
/**
 * @brief Test whether @p parent has any registered child, whatever its privilege or mode.
 *
 * @param[in] cli     Active CLI session.
 * @param[in] parent  Parent command handle.
 *
 * @return @c true when a child exists, otherwise @c false.
 */
static bool cli_cmd_has_registered_children(const cli_struct_t *cli, cli_cmd_handle_t parent) {
  bool found = False;

  for (cli_poolsize_t i = 0; i < cli->cmd_pool_size && !found; i++) {
    found = CLI_CMD_IS_IN_USE(&cli->cmd_pool[i]) && cli->cmd_pool[i].parent == parent;
  }

  return found;
}
#endif

/**
 * @brief Resolve the first word of a line among the current level's commands and the
 *        built-ins offered there (execution, @c help, Tab and @c ?).
 *
 * An exact keyword wins (the level's, then a built-in's); otherwise one abbreviation of what
 * @c cli_foreach_match() lists here.
 *
 * @return @c CLI_OK (stored in @p *out), @c CLI_ERR or @c CLI_ERR_AMBIG.
 */
static int8_t cli_resolve_first(cli_struct_t *cli, const char *word, cli_cmd_handle_t *out) {
  cli_cmd_handle_t level = cli_menu_context_parent(cli);
  bool listed = cli_builtins_listed(level);
  cli_cmd_handle_t own_exact = CLI_CMD_INVALID;
  cli_cmd_handle_t builtin_exact = CLI_CMD_INVALID;
  cli_cmd_handle_t first = CLI_CMD_INVALID;
  cli_len_t count = 0;
  /* An empty word (a quoted "") names no command: as a prefix it would match them all. */
  cli_poolsize_t scan = (word[0] != '\0') ? cli->cmd_pool_size : 0;

  for (cli_poolsize_t i = 0; i < scan; i++) {
    const cli_cmd_struct_t *cmd = &cli->cmd_pool[i];
    bool own = cli_cmd_selectable(cli, cmd, level);
    bool builtin = !own && cli_builtin_offered(cli, i);
    bool abbreviated = False;

    if (own && cli_cmd_exact(cmd, word)) {
      if (own_exact == CLI_CMD_INVALID) {
        own_exact = i;
      }
    } else if (builtin && cli_cmd_exact(cmd, word)) {
      if (builtin_exact == CLI_CMD_INVALID) {
        builtin_exact = i;
      }
    } else if (CLI_CMD_IS_HIDDEN(cmd)) {
      /* Hidden commands match only exactly. */
    } else if (own) {
      abbreviated = (cli_cmd_prefix_text(cmd, word) != NULL);
    } else if (builtin && listed) {
      const char *label = NULL;
      abbreviated = (cli_builtin_keyword(cli, cmd, word, level, &label) != NULL);
    } else {
      /* Not offered at this level. */
    }

    if (abbreviated) {
      count++;
      if (count == 1) {
        first = i;
      }
    }
  }

  return cli_match_result((own_exact != CLI_CMD_INVALID) ? own_exact : builtin_exact, count,
                          first, out);
}

/**
 * @brief Test whether the built-ins are listed (and may be abbreviated) at @p level: always at
 *        the top level, in a submenu per @c CLI_SUBMENU_LISTS_BUILTINS.
 */
static bool cli_builtins_listed(cli_cmd_handle_t level) {
  bool listed;

#if CLI_SUBMENU_LISTS_BUILTINS
  (void)level;
  listed = True;
#else
  listed = (level == CLI_CMD_ROOT);
#endif

  return listed;
}

/**
 * @brief Test whether @p h is a built-in the session can use here, other than one it is
 *        already inside.
 */
static bool cli_builtin_offered(const cli_struct_t *cli, cli_cmd_handle_t h) {
  return cli_cmd_selectable(cli, &cli->cmd_pool[h], CLI_CMD_BUILTIN) &&
         !cli_is_within(cli, cli->context, h);
}

/** @brief Test whether @p h is in the command tree (not detached by a removal). */
static bool cli_cmd_attached(const cli_struct_t *cli, cli_cmd_handle_t h) {
  return cli_is_within(cli, h, CLI_CMD_ROOT) || cli_is_within(cli, h, CLI_CMD_BUILTIN);
}

/**
 * @brief Resolve the complete words of a partly typed line the way execution does
 *        (used by Tab completion and inline @c ? help).
 *
 * Words select subcommands while the current command has subcommands; once a
 * command without subcommands is reached, everything after it is an argument.
 *
 * @param[in]  cli     Active CLI session.
 * @param[in]  argv    Complete words.
 * @param[in]  count   Number of words in @p argv.
 * @param[out] parent  Node whose subcommands may follow the words.
 * @param[out] args    @c true when the words reached a command that takes arguments.
 *
 * @return @c CLI_OK, @c CLI_ERR for an unknown word, or @c CLI_ERR_AMBIG.
 */
static int8_t cli_walk_words(cli_struct_t *cli, const char *argv[], int count,
                             cli_cmd_handle_t *parent, bool *args) {
  int8_t rc = CLI_OK;
  cli_cmd_handle_t level = cli_menu_context_parent(cli);
  bool in_args = False;

  for (int d = 0; d < count && rc == CLI_OK && !in_args; d++) {
    cli_cmd_handle_t h;

    if (d == 0) {
      rc = cli_resolve_first(cli, argv[0], &h);
    } else {
      rc = cli_resolve_one(cli, argv[d], level, &h);
    }
    if (rc == CLI_OK) {
      level = h;
      in_args = !cli_cmd_has_children(cli, h);
    }
  }

  *parent = level;
  *args = in_args;
  return rc;
}

/**
 * @brief Return the handle at the top of the context stack, or @c
 * CLI_CMD_INVALID.
 * @param[in] cli  Active CLI session.
 * @return Top-of-stack handle, or @c CLI_CMD_INVALID if the stack is empty.
 */
static cli_cmd_handle_t cli_context_current(const cli_struct_t *cli) {
  return (cli && cli->context != CLI_CMD_ROOT) ? cli->context : CLI_CMD_INVALID;
}

/**
 * @brief Enter the submenu @p node after its command callback succeeded.
 *
 * If the callback already pushed a navigation level (e.g. by switching mode via
 * @c cli_set_mode), that level records where @c exit must return to and is
 * reused; otherwise the current mode and context are pushed first.
 *
 * The callback may also have returned to an enclosing level first
 * (@c cli_set_mode() to an ancestor mode): the command's @c nav_floor entry is the
 * lowest level it reached and its @c nav_floor_priv entry the privilege in effect
 * there. The level created at that floor restores at most that privilege: one the
 * callback granted for the submenu ends when the submenu is left; one it gave up
 * stays given up.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] node  Submenu node to enter.
 * @param[in] slot  The running command's entry in @c nav_floor (@c exec_depth - 1).
 *
 * @return @c CLI_OK, or @c CLI_ERR_NOMEM when the navigation stack is full.
 */
static int8_t cli_context_enter(cli_struct_t *cli, cli_cmd_handle_t node, uint8_t slot) {
  int8_t rc = CLI_OK;

  if (cli->context != node) {
    if (cli->nav_depth <= cli->nav_floor[slot]) {
      rc = cli_nav_push(cli);
    }
    if (rc == CLI_OK) {
      cli_nav_frame_struct_t *frame = &cli->nav_stack[cli->nav_floor[slot]];
      if (frame->privilege > cli->nav_floor_priv[slot]) {
        frame->privilege = cli->nav_floor_priv[slot];
      }
      cli->context = node;
    }
  }

  return rc;
}

/**
 * @brief Return the effective parent handle for command matching.
 *
 * Returns the current submenu node when one is active, otherwise
 * @c CLI_CMD_ROOT. Modes only filter which commands are visible; they never
 * change where matching starts.
 *
 * @param[in] cli  Active CLI session (not @c NULL).
 * @return Effective parent handle for the current menu context.
 */
static cli_cmd_handle_t cli_menu_context_parent(const cli_struct_t *cli) {
  cli_cmd_handle_t cur = cli_context_current(cli);

  return (cur != CLI_CMD_INVALID) ? cur : CLI_CMD_ROOT;
}

/* Tab Completion -----------------------------------------------------------------------*/

#if CLI_ENABLE_TAB_COMPLETION
/**
 * @brief Attempt tab-completion on the current input buffer.
 *
 * On a unique match: completes the word and appends a space.
 * On multiple matches: extends to the longest common prefix, then lists all
 * candidates on a new line.
 * On no match: rings the terminal bell.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_tab_complete(cli_struct_t *cli) {
  /* With the cursor inside a word, that whole word is completed: the cursor moves to the
   * word's end first (as zsh does), so a completion never splits a word. A word ends where
   * the tokenizer ends it: at a space or an unquoted '|'; a quoted part belongs to it. Inside
   * an open quote there is no word to complete, and the cursor stays. */
  if (!cli_quote_open(cli->input, cli->cursor)) {
    cli_len_t end = cli->cursor;
    bool in_quote = False;
    bool word_end = False;

    while (end < cli->input_len && !word_end) {
      char c = cli->input[end];
      bool separator = (c == ' ' || c == '\t');
#if CLI_ENABLE_PIPE_FILTER
      separator = separator || (c == (char)ASCII_PIPE);
#endif
      if (in_quote && c == '\\' && end + 1 < cli->input_len &&
          (cli->input[end + 1] == '"' || cli->input[end + 1] == '\\')) {
        end += 2; /* escaped character inside quotes */
      } else if (!in_quote && separator) {
        word_end = True;
      } else {
        if (c == '"') {
          in_quote = !in_quote;
        }
        end++;
      }
    }
    cli_move_cursor(cli, end);
  }

  /* Complete the word that ends at the cursor: only the text before it counts. */
  char scratch[CLI_MAX_INPUT_LEN];
  (void)cli_strlcpy(scratch, cli->input, CLI_MAX_INPUT_LEN);
  scratch[cli->cursor] = '\0';

#if CLI_ENABLE_PIPE_FILTER
  char *pipe = cli_find_pipe(scratch);
  if (pipe != NULL) {
    /* After '|': a filter keyword, then its pattern. */
    cli_filter_tab_complete(cli, &pipe[1]);
  } else
#endif
  {
    cli_tab_complete_words(cli, scratch);
  }
}

/**
 * @brief Tab completion of command words (no pipe filter before the cursor).
 *
 * @param[in]     cli      Active CLI session.
 * @param[in,out] scratch  The line up to the cursor (tokenized in place).
 */
static void cli_tab_complete_words(cli_struct_t *cli, char *scratch) {
  const char *argv[CLI_MAX_ARGS];
  cli_argc_t argc = 0;
  cli_tokenize_status_enum_t tok = cli_tokenize(scratch, argv, CLI_MAX_ARGS, &argc);
  bool done = False;

  if (tok != CLI_TOKENIZE_OK) {
    /* Inside an open quote (free text) or beyond CLI_MAX_ARGS: nothing to complete. */
    cli_write_char(cli, '\a');
    done = True;
  }

  /* A separator right before the cursor means a new word is being started. */
  bool trailing_space = (cli->cursor > 0 && (cli->input[cli->cursor - 1] == ' ' ||
                                             cli->input[cli->cursor - 1] == '\t'));

  const char *partial = (argc > 0 && !trailing_space) ? argv[argc - 1] : "";
  int depth = (trailing_space) ? argc : ((argc > 0) ? argc - 1 : 0);

  /* Walk the command tree through the complete words, exactly as execution would. */
  cli_cmd_handle_t parent = CLI_CMD_ROOT;
  bool args = False;
  if (!done && (cli_walk_words(cli, argv, depth, &parent, &args) != CLI_OK || args)) {
    /* Unknown word, or the word being typed is an argument: nothing to complete. */
    cli_write_char(cli, '\a');
    done = True;
  }
  bool first_word = (depth == 0);

  if (!done) {
    /* Pass 1: count matches and compute the common prefix of the matched keywords
     * (name or alias — whichever the partial word actually matched). */
    cli_match_ctx_struct_t match = {.complete = {0, NULL, 0}};
    cli_foreach_match(cli, partial, parent, first_word, cli_complete_cb, &match);

    cli_len_t count = match.complete.count;
    const char *first_text = match.complete.first_text;
    cli_len_t common = match.complete.common;
    cli_len_t partial_len = (cli_len_t)strlen(partial);

    /* Characters the completion adds (the same when it rewrites the typed case): it is made
     * in full or not at all, never cut at CLI_MAX_INPUT_LEN. */
    cli_len_t grow = 0;
    if (count == 1) {
      grow = (cli_len_t)strlen(first_text) - partial_len + 1; /* + the space after it */
    } else if (count > 1 && common > partial_len) {
      grow = common - partial_len;
    } else {
      /* Nothing is inserted. */
    }
    bool fits = (grow <= (cli_len_t)CLI_MAX_INPUT_LEN - 1 - cli->input_len);

    /* Keyword characters already typed. A plainly typed word (no quotes) whose case
     * differs from the keyword ("SH" for "show") is rewritten in the keyword's case. */
    cli_len_t keep = partial_len;
    if (fits && count > 0 && (count == 1 || common > partial_len) && cli->cursor >= partial_len &&
        memcmp(&cli->input[cli->cursor - partial_len], partial, (size_t)partial_len) == 0 &&
        strncmp(first_text, partial, (size_t)partial_len) != 0) {
      for (cli_len_t i = 0; i < partial_len; i++) {
        cli_backspace(cli);
      }
      keep = 0;
    }

    if (count == 0 || !fits) {
      cli_write_char(cli, '\a'); /* no match, or the completion does not fit on the line */
    } else if (count == 1) {
      /* Unique match — complete the word and start the next one */
      for (cli_len_t i = keep; first_text[i] != '\0'; i++) {
        cli_insert_char(cli, first_text[i]);
      }
      cli_insert_char(cli, ' ');
    } else if (common > partial_len) {
      /* Complete to the common prefix */
      for (cli_len_t i = keep; i < common; i++) {
        cli_insert_char(cli, first_text[i]);
      }
    } else {
      /* Pass 2: list all candidates */
      cli_match_ctx_struct_t listing = {.help = {False, False}};
      cli_input_newline(cli);
      cli_foreach_match(cli, partial, parent, first_word, cli_print_help_cb, &listing);
      cli_redraw_line(cli);
    }
  }
}

/**
 * @brief Match callback for Tab completion: counts the matches and narrows the
 *        common prefix of the matched keywords.
 *
 * @param[in]     cli    Active CLI session (unused).
 * @param[in]     h      Matched command (unused).
 * @param[in]     text   Matched keyword.
 * @param[in]     label  Listed keyword (unused: the typed word is completed to @p text).
 * @param[in,out] match  Its @c complete state.
 *
 * @return Always @c true (continue iteration).
 */
static bool cli_complete_cb(cli_struct_t *cli, cli_cmd_handle_t h, const char *text,
                            const char *label, cli_match_ctx_struct_t *match) {
  cli_complete_ctx_struct_t *cc = &match->complete;

  (void)cli;
  (void)h;
  (void)label;
  cc->count++;
  if (cc->count == 1) {
    cc->first_text = text;
    cc->common = (cli_len_t)strlen(text);
  } else {
    cli_len_t j = 0;
    while (j < cc->common &&
           tolower((int)(unsigned char)cc->first_text[j]) == tolower((int)(unsigned char)text[j])) {
      j++;
    }
    cc->common = j;
  }
  return True;
}
#endif /* CLI_ENABLE_TAB_COMPLETION */

/* Inline '?' Help ----------------------------------------------------------------------*/

/**
 * @brief Print context-sensitive @c ? help for the current input line.
 *
 * Lists all commands / sub-commands that match the tokens typed so far (on the rows below
 * the line, which @c cli_show_help_words() and the filter help expect),
 * then redraws the input line.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_show_help(cli_struct_t *cli) {
  /* Help describes the words before the cursor (where '?' was typed). */
  char scratch[CLI_MAX_INPUT_LEN];
  (void)cli_strlcpy(scratch, cli->input, CLI_MAX_INPUT_LEN);
  scratch[cli->cursor] = '\0';

  /* Echo the '?' after the line, so the help request is visible on it without covering the
   * text after the cursor. The help follows on new lines, and the line is then redrawn with
   * the cursor where it was. The echo leaves the cursor past the line's end (at the last
   * column of a row it filled, waiting to wrap): a line ending takes it to a fresh row. */
  cli_raw_write(cli, (const uint8_t *)&cli->input[cli->cursor],
                (cli_transport_buflen_t)(cli->input_len - cli->cursor));
  cli_write_char(cli, '?');
  CLI_WSTR(cli, CLI_CRLF);

#if CLI_ENABLE_PIPE_FILTER
  char *pipe = cli_find_pipe(scratch);
  if (pipe != NULL) {
    /* After '|': the filter keywords, or what the chosen filter takes. */
    cli_filter_show_help(cli, &pipe[1]);
    cli_redraw_line(cli);
  } else
#endif
  {
    cli_show_help_words(cli, scratch);
  }
}

/**
 * @brief End the help for the command @p node (the words typed so far) by what Enter
 *        would do with them: @c <cr> when the command runs (also after its listed
 *        subcommands), "% Incomplete command." when it cannot and nothing was listed.
 *
 * @param[in] cli        Active CLI session.
 * @param[in] node       Command the typed words reached.
 * @param[in] listed     Subcommands of @p node were listed.
 * @param[in] as_output  @c true for command output (the @c help command: pipe filter
 *                       applies); @c false for the editor's inline help.
 */
static void cli_help_complete_line(cli_struct_t *cli, cli_cmd_handle_t node, bool listed,
                                   bool as_output) {
  if (cli_cmd_runnable(&cli->cmd_pool[node])) {
    if (as_output) {
      CLI_PRINTLN_STR(cli, "  <cr>");
    } else {
      CLI_WSTR(cli, "  <cr>\r\n");
    }
  } else if (!listed) {
    if (as_output) {
      CLI_PRINTLN_STR(cli, "% Incomplete command.");
    } else {
      CLI_WSTR(cli, "% Incomplete command.\r\n");
    }
  } else {
    /* A container: only its subcommands can follow. */
  }
}

/**
 * @brief Inline @c ? help for command words (no pipe filter before the cursor).
 *
 * @param[in]     cli      Active CLI session.
 * @param[in,out] scratch  The line up to the cursor (tokenized in place).
 */
static void cli_show_help_words(cli_struct_t *cli, char *scratch) {
  const char *argv[CLI_MAX_ARGS];
  cli_argc_t argc = 0;
  cli_tokenize_status_enum_t tok = cli_tokenize(scratch, argv, CLI_MAX_ARGS, &argc);

  bool trailing_space = (cli->cursor > 0 && (cli->input[cli->cursor - 1] == ' ' ||
                                             cli->input[cli->cursor - 1] == '\t'));
  const char *partial = (argc > 0 && !trailing_space) ? argv[argc - 1] : "";
  int depth = (trailing_space) ? argc : ((argc > 0) ? argc - 1 : 0);
  bool show = True;

  if (tok == CLI_TOKENIZE_TOO_MANY) {
    CLI_WSTR(cli, "% Too many arguments.\r\n");
    cli_redraw_line(cli);
    show = False;
  }

  cli_cmd_handle_t parent = CLI_CMD_ROOT;
  bool args = False;
  if (show) {
    int8_t r = cli_walk_words(cli, argv, depth, &parent, &args);
    if (r != CLI_OK) {
      if (r == CLI_ERR) {
        CLI_WSTR(cli, "% Unknown command.\r\n");
      } else {
        CLI_WSTR(cli, "% Ambiguous command.\r\n");
      }
      cli_redraw_line(cli);
      show = False;
    }
  }

  if (show) {
    /* "word?" lists the commands starting with "word" at this level; "word ?" (with a
     * space) lists what may follow "word" — the partial is "" in that case. Words after a
     * command without subcommands are its arguments: only <cr> can be listed. */
    cli_match_ctx_struct_t match = {.help = {False, False}};
    if (!args) {
      cli_foreach_match(cli, partial, parent, depth == 0, cli_print_help_cb, &match);
    }
    if (partial[0] != '\0') {
      if (!match.help.any) {
        if (args) {
          CLI_WSTR(cli, "  <cr>\r\n"); /* an argument being typed */
        } else {
          CLI_WSTR(cli, "% Unknown command.\r\n");
        }
      }
    } else if (depth == 0) {
      if (!match.help.any) {
        CLI_WSTR(cli, "  <cr>\r\n"); /* nothing to choose from: Enter does nothing */
      }
    } else {
      cli_help_complete_line(cli, parent, match.help.any, False);
    }
    cli_redraw_line(cli);
  }
}

/* Output Filter (Pipe Processing) ------------------------------------------------------*/

#if CLI_ENABLE_PIPE_FILTER
/**
 * @brief Reset all pipe-filter state to @c CLI_FILTER_NONE.
 * @param[in] cli  Active CLI session.
 */
static void cli_filter_reset(cli_struct_t *cli) {
  cli->filter_type = CLI_FILTER_NONE;
  cli->filter_pattern[0] = '\0';
  cli->filter_count = 0U;
  cli->filter_begin_found = False;
  cli->filter_line_cont = False;
  cli->filter_line_match = False;
}

/**
 * @brief Decide whether @p line should be emitted given the active filter.
 *
 * A line longer than the line buffer arrives in pieces (@c filter_line_cont). It is
 * counted once, and once a piece has contained the grep / exclude pattern, the rest of
 * that line is shown / hidden with it. A piece emitted before the pattern appears has
 * already been decided.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] line  NUL-terminated output line (or piece of one) to test.
 *
 * @return @c true if the line should be shown, @c false if it should be
 * suppressed.
 */
static bool cli_filter_line(cli_struct_t *cli, const char *line) {
  bool result = True;

  if (!cli->filter_line_cont) {
    cli->filter_line_match = False; /* a new line */
  }

  switch (cli->filter_type) {
  case CLI_FILTER_NONE:
    break;

  case CLI_FILTER_GREP:
    if (strstr(line, cli->filter_pattern) != NULL) {
      cli->filter_line_match = True;
    }
    result = cli->filter_line_match;
    break;

  case CLI_FILTER_EXCLUDE:
    if (strstr(line, cli->filter_pattern) != NULL) {
      cli->filter_line_match = True;
    }
    result = !cli->filter_line_match;
    break;

  case CLI_FILTER_BEGIN:
    if (cli->filter_begin_found) {
    } else if (strstr(line, cli->filter_pattern) != NULL) {
      cli->filter_begin_found = True;
    } else {
      result = False;
    }
    break;

  case CLI_FILTER_COUNT:
    if (!cli->filter_line_cont && cli->filter_count < UINT32_MAX) {
      cli->filter_count++; /* saturates rather than wrapping to a small count */
    }
    result = False; /* accumulate, print in flush */
    break;

  default:
    /* To silence MISRA */
    break;
  }

  return result;
}

/**
 * @brief Flush any deferred filter output (e.g. the count total for @c |
 * count).
 * @param[in] cli  Active CLI session.
 */
static void cli_filter_flush(cli_struct_t *cli) {
  if (cli->filter_type == CLI_FILTER_COUNT) {
    char buf[32];
#if defined(__AVR__) || defined(ARDUINO_ARCH_AVR)
    snprintf_P(buf, sizeof(buf), PSTR("Count: %lu"), (unsigned long)cli->filter_count);
#else
    (void)cli_snprintf(buf, sizeof(buf), "Count: %lu", (unsigned long)cli->filter_count);
#endif
    /* The total itself must not pass through the count filter. */
#if CLI_ENABLE_PRINT_TRANSPORT_CB
    if (cli->print_transport_cb != NULL) {
      cli->print_transport_cb(cli, buf);
    } else
#endif
    {
      cli_write_str(cli, buf);
      CLI_WSTR(cli, CLI_CRLF);
    }
  }
}
#endif /* CLI_ENABLE_PIPE_FILTER */

#if CLI_ENABLE_PIPE_FILTER
/* Pipe Filter Parser -------------------------------------------------------------------*/

/**
 * @brief Find the first @c '|' outside double quotes.
 *
 * @param[in] line  Command line.
 *
 * @return Pointer to the pipe character, or @c NULL if the line has no filter.
 */
static char *cli_find_pipe(char *line) {
  char *pipe = NULL;
  bool in_quote = False;

  for (char *p = line; *p != '\0' && pipe == NULL; p++) {
    if (in_quote && *p == '\\' && (p[1] == '"' || p[1] == '\\')) {
      p++;
    } else if (*p == '"') {
      in_quote = !in_quote;
    } else if (!in_quote && *p == (char)ASCII_PIPE) {
      pipe = p;
    } else {
      /* Part of the command. */
    }
  }

  return pipe;
}

/** @brief Pipe filter keyword table (any unambiguous prefix is accepted). */
static const struct {
  const char *keyword;
  cli_filter_enum_t type;
} s_filter_keywords[] = {
    {"grep", CLI_FILTER_GREP},   {"include", CLI_FILTER_GREP}, {"exclude", CLI_FILTER_EXCLUDE},
    {"begin", CLI_FILTER_BEGIN}, {"count", CLI_FILTER_COUNT},
};

/** @brief Number of entries in @c s_filter_keywords. */
#define CLI_FILTER_KEYWORD_COUNT (sizeof(s_filter_keywords) / sizeof(s_filter_keywords[0]))

/**
 * @brief Look up a pipe filter keyword, which may be abbreviated.
 *
 * @param[in]  kw         Keyword as typed.
 * @param[out] ambiguous  Set when @p kw abbreviates keywords of different filters.
 *
 * @return The filter, or @c CLI_FILTER_NONE when no keyword starts with @p kw.
 */
static cli_filter_enum_t cli_filter_lookup(const char *kw, bool *ambiguous) {
  cli_filter_enum_t type = CLI_FILTER_NONE;

  *ambiguous = False;
  for (size_t i = 0; i < CLI_FILTER_KEYWORD_COUNT; i++) {
    if (kw[0] != '\0' && cli_case_prefix_match(s_filter_keywords[i].keyword, kw)) {
      if (type != CLI_FILTER_NONE && type != s_filter_keywords[i].type) {
        *ambiguous = True;
      }
      type = s_filter_keywords[i].type;
    }
  }

  return type;
}

/**
 * @brief Split the filter part of a line being edited (the text after '|' up to the
 *        cursor) for @c ? and Tab.
 *
 * @param[in,out] tail     Text after the '|'; the keyword is terminated in place.
 * @param[out]    kw       Keyword typed so far (may be empty).
 * @param[out]    pattern  Pattern typed so far (empty while the keyword is being typed).
 *
 * @return @c true while the cursor is still on the keyword.
 */
static bool cli_filter_split(char *tail, char **kw, char **pattern) {
  char *kw_end;
  bool at_keyword;

  *kw = cli_skip_spaces(tail);
  kw_end = cli_skip_non_spaces(*kw);
  at_keyword = (*kw_end == '\0');
  *pattern = kw_end;
  if (!at_keyword) {
    *kw_end = '\0';
    *pattern = cli_skip_spaces(&kw_end[1]);
  }

  return at_keyword;
}

/**
 * @brief Print one line of filter help: @p name, then the description of @p type in the
 *        help column (@c CLI_FILTER_NONE describes the pattern).
 *
 * @param[in] cli   Active CLI session.
 * @param[in] name  Keyword or placeholder shown.
 * @param[in] type  Filter described.
 */
static void cli_filter_help_line(cli_struct_t *cli, const char *name, cli_filter_enum_t type) {
  size_t col = 2U + strlen(name);

  CLI_WSTR(cli, "  ");
  cli_write_str(cli, name);
  do {
    cli_write_char(cli, ' ');
    col++;
  } while (col < CLI_HELP_NAME_COL);

  switch (type) {
  case CLI_FILTER_GREP:
    CLI_WSTR(cli, "Show the lines that contain the pattern");
    break;
  case CLI_FILTER_EXCLUDE:
    CLI_WSTR(cli, "Hide the lines that contain the pattern");
    break;
  case CLI_FILTER_BEGIN:
    CLI_WSTR(cli, "Show the output from the first line with the pattern");
    break;
  case CLI_FILTER_COUNT:
    CLI_WSTR(cli, "Count the output lines");
    break;
  default:
    CLI_WSTR(cli, "Text to look for (in double quotes to keep spaces)");
    break;
  }
  CLI_WSTR(cli, CLI_CRLF);
}

/**
 * @brief Inline @c ? help after a '|': the filter keywords that match what is typed, or
 *        what the chosen filter takes.
 *
 * @param[in]     cli   Active CLI session.
 * @param[in,out] tail  Text after the '|' up to the cursor.
 */
static void cli_filter_show_help(cli_struct_t *cli, char *tail) {
  char *kw;
  char *pattern;

  if (cli_filter_split(tail, &kw, &pattern)) {
    bool any = False;
    for (size_t i = 0; i < CLI_FILTER_KEYWORD_COUNT; i++) {
      if (cli_case_prefix_match(s_filter_keywords[i].keyword, kw)) {
        cli_filter_help_line(cli, s_filter_keywords[i].keyword, s_filter_keywords[i].type);
        any = True;
      }
    }
    if (!any) {
      CLI_WSTR(cli, "% Invalid filter (use grep, include, exclude, begin or count).\r\n");
    }
  } else {
    bool ambiguous;
    cli_filter_enum_t type = cli_filter_lookup(kw, &ambiguous);

    if (type == CLI_FILTER_NONE || ambiguous) {
      CLI_WSTR(cli, "% Invalid filter (use grep, include, exclude, begin or count).\r\n");
    } else if (type == CLI_FILTER_COUNT) {
      if (pattern[0] != '\0') {
        CLI_WSTR(cli, "% The count filter takes no pattern.\r\n");
      } else {
        CLI_WSTR(cli, "  <cr>\r\n");
      }
    } else if (pattern[0] == '\0') {
      cli_filter_help_line(cli, "<pattern>", CLI_FILTER_NONE);
    } else {
      CLI_WSTR(cli, "  <cr>\r\n");
    }
  }
}

#if CLI_ENABLE_TAB_COMPLETION
/**
 * @brief Tab completion after a '|': completes the filter keyword. The pattern is free
 *        text and is never completed.
 *
 * @param[in]     cli   Active CLI session.
 * @param[in,out] tail  Text after the '|' up to the cursor.
 */
static void cli_filter_tab_complete(cli_struct_t *cli, char *tail) {
  char *kw;
  char *pattern;

  if (!cli_filter_split(tail, &kw, &pattern)) {
    cli_write_char(cli, '\a');
  } else {
    size_t kw_len = strlen(kw);
    size_t count = 0U;
    size_t first = 0U;
    size_t common = 0U;

    for (size_t i = 0; i < CLI_FILTER_KEYWORD_COUNT; i++) {
      const char *name = s_filter_keywords[i].keyword;
      if (cli_case_prefix_match(name, kw)) {
        if (count == 0U) {
          first = i;
          common = strlen(name);
        } else {
          size_t j = 0U;
          while (j < common && name[j] == s_filter_keywords[first].keyword[j]) {
            j++;
          }
          common = j;
        }
        count++;
      }
    }

    /* Characters the completion adds (the same when it rewrites the typed case): made in
     * full or not at all. */
    size_t stop = (count == 1U) ? strlen(s_filter_keywords[first].keyword) : common;
    size_t grow = (count == 1U) ? stop - kw_len + 1U : ((stop > kw_len) ? stop - kw_len : 0U);
    bool fits = (grow <= (size_t)((cli_len_t)CLI_MAX_INPUT_LEN - 1 - cli->input_len));

    if (count == 0U || !fits) {
      cli_write_char(cli, '\a'); /* no match, or the completion does not fit on the line */
    } else if (count == 1U || common > kw_len) {
      const char *name = s_filter_keywords[first].keyword;
      size_t keep = kw_len;

      /* Typed in another case ("INC"): rewritten in the keyword's case, as commands are. */
      if (strncmp(name, kw, kw_len) != 0) {
        for (size_t i = 0; i < kw_len; i++) {
          cli_backspace(cli);
        }
        keep = 0U;
      }
      for (size_t i = keep; i < stop; i++) {
        cli_insert_char(cli, name[i]);
      }
      if (count == 1U) {
        cli_insert_char(cli, ' ');
      }
    } else {
      cli_input_newline(cli);
      for (size_t i = 0; i < CLI_FILTER_KEYWORD_COUNT; i++) {
        if (cli_case_prefix_match(s_filter_keywords[i].keyword, kw)) {
          cli_filter_help_line(cli, s_filter_keywords[i].keyword, s_filter_keywords[i].type);
        }
      }
      cli_redraw_line(cli);
    }
  }
}
#endif /* CLI_ENABLE_TAB_COMPLETION */

/**
 * @brief Parse and activate a pipe filter from the input line.
 *
 * Locates the first @c '|' outside double quotes, NUL-terminates the command
 * portion, and configures the session filter from the keyword and pattern that
 * follow. The keyword may be abbreviated (@c "| inc x"). The pattern is the rest
 * of the line with surrounding spaces removed; a pattern written as a single
 * double-quoted string keeps its inner spaces and may contain @c |.
 *
 * Errors are reported to the user and leave the filter inactive. The caller
 * resets the filter state beforehand.
 *
 * @param[in]     cli   Active CLI session (filter state updated in-place).
 * @param[in,out] line  Mutable command line string without trailing blanks (modified by
 *                      NUL insertion).
 *
 * @return @c CLI_OK (with or without a filter), or @c CLI_ERR on an invalid filter.
 */
static int8_t cli_parse_filter(cli_struct_t *cli, char *line) {
  int8_t rc = CLI_OK;
  char *pipe = cli_find_pipe(line);

  if (pipe != NULL) {
    bool ambiguous;

    *pipe = '\0'; /* truncate the command at '|' */

    char *kw = cli_skip_spaces(&pipe[1]);
    char *kw_end = cli_skip_non_spaces(kw);
    char *pattern = cli_skip_spaces(kw_end);
    *kw_end = '\0';

    cli_filter_enum_t type = cli_filter_lookup(kw, &ambiguous);
    cli_len_t plen = (cli_len_t)strlen(pattern); /* no trailing blanks: the line is trimmed */

    if (type == CLI_FILTER_NONE || ambiguous) {
      cli_diag(cli, CMD_STR("% Invalid filter: "), (kw[0] != '\0') ? kw : "(missing)",
               CMD_STR(" (use grep, include, exclude, begin or count)"));
      rc = CLI_ERR;
    } else if (type == CLI_FILTER_COUNT) {
      if (plen > 0) {
        CLI_DIAG(cli, "% The count filter takes no pattern.");
        rc = CLI_ERR;
      }
    } else if (plen == 0) {
      CLI_DIAG(cli, "% Missing filter pattern.");
      rc = CLI_ERR;
    } else if (pattern[0] == '"') {
      const char *argv[2];
      cli_argc_t argc = 0;
      if (cli_tokenize(pattern, argv, 2, &argc) != CLI_TOKENIZE_OK || argc != 1 ||
          argv[0][0] == '\0') {
        CLI_DIAG(cli, "% Invalid filter pattern.");
        rc = CLI_ERR;
      }
      /* On success the tokenizer unquoted the pattern in place, starting at pattern[0]. */
    } else {
      /* Unquoted pattern: the rest of the line, used verbatim. */
    }

    if (rc == CLI_OK) {
      cli->filter_type = type;
      (void)cli_strlcpy(cli->filter_pattern, pattern, CLI_MAX_INPUT_LEN);
    }
  }

  return rc;
}
#endif /* CLI_ENABLE_PIPE_FILTER */

/* Command Execution --------------------------------------------------------------------*/

/* Single-Byte Processor  (heart of the non-blocking API) -------------------------------*/
/**
 * @brief Feed one received byte into the CLI engine.
 *
 * Handles escape sequences (Esc B/F/D/C/L/U/Q included), control characters
 * (Ctrl+A/E/B/F/K/W/U/X/T/R/V/D/L/Z, Tab, Backspace, Enter), printable characters, and the
 * @c ? inline-help trigger.  Call from an RTOS task, ISR-driven drain, or select/poll loop.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] byte  The received byte to process.
 *
 * @return @c CLI_OK keep feeding. @n
 *         @c CLI_ERR_QUIT session ended cleanly. @n
 *         @c CLI_ERR transport / internal error.
 */
static int8_t cli_feed(cli_struct_t *cli, int byte) {
  int8_t rc = CLI_ERR;
  bool printable = False;

  if (cli != NULL && cli->session_state != CLI_SESSION_STOP) {
    rc = CLI_OK;

    if (cli_eol_pair(cli, byte)) {
      /* Second byte of a CR LF / LF CR line ending: the line was already submitted (and
       * may have restarted the session, which must stay untouched). */
    } else {
      /* Escape / CSI sequences. Only keys are user activity: a sequence counts once it is
       * complete, the terminal's width reply not at all. */
      cli_esc_result_enum_t esc = cli_process_escape(cli, byte, True);

      if (esc == CLI_ESC_KEY) {
        cli_touch_activity_internal(cli);
      } else if (esc == CLI_ESC_NONE) {
        cli_touch_activity_internal(cli);
        /* Control characters */
        switch (byte) {
        /* Enter */
        case ASCII_CR:
          /* fallthrough */
        case ASCII_LF:
          cli_input_newline(cli);
          cli_after_command(cli, cli_submit_line(cli), &rc);
          break;

          /* Tab — completion */
#if CLI_ENABLE_TAB_COMPLETION
        case ASCII_TAB:
          cli_tab_complete(cli);
          break;
#endif

        /* Backspace / DEL */
        case ASCII_BS:
        case ASCII_DEL:
          cli_backspace(cli);
          break;

        /* Ctrl+A — beginning of line */
        case 0x01:
          cli_move_cursor(cli, 0);
          break;

        /* Ctrl+E — end of line */
        case 0x05:
          cli_move_cursor_end(cli);
          break;

        /* Ctrl+B — back one char */
        case 0x02:
          cli_move_cursor_delta(cli, -1);
          break;

        /* Ctrl+F — forward one char */
        case 0x06:
          cli_move_cursor_delta(cli, 1);
          break;

        /* Ctrl+K — kill to EOL */
        case 0x0B:
          cli_kill_line(cli);
          break;

        /* Ctrl+W — kill word backward */
        case 0x17:
          cli_delete_range(cli, cli_word_start(cli), cli->cursor);
          break;

        /* Ctrl+U, Ctrl+X — kill to start of line */
        case 0x15:
        case 0x18:
          cli_delete_range(cli, 0, cli->cursor);
          break;

        /* Ctrl+T — swap characters */
        case 0x14:
          cli_transpose_chars(cli);
          break;

        /* Ctrl+R — show the line again, on a new row */
        case 0x12:
          cli_input_newline(cli);
          cli_redraw_line(cli);
          break;

        /* Ctrl+V — the next printable key is typed as is ('?' too) */
        case 0x16:
          cli->esc_state = ESC_STATE_QUOTE;
          break;

        /* Ctrl+Z — 'end' in a config level, after the typed line runs */
        case 0x1A:
          if (cli_end_key_applies(cli)) {
            cli_input_newline(cli);
            cli_after_command(cli, cli_end_key(cli), &rc);
          }
          break;

        /* Ctrl+D — delete char under cursor */
        case 0x04:
          if (cli->input_len == 0) {
            /* EOF on empty line behaves exactly like the 'quit' command (hook + policy). */
            cli_input_newline(cli);
            cli_after_command(cli, cli_quit_key(cli), &rc);
          } else {
            cli_delete_char(cli);
          }
          break;

        /* Ctrl+L — clear screen and redraw (a dumb terminal just gets a fresh line). The
         * terminal may have been resized: its width is asked for again. */
        case 0x0C:
          if (cli->ansi_supported) {
            CLI_WSTR(cli, "\x1b"
                          "[2J\x1b"
                          "[H");
#if CLI_ENABLE_LINE_WRAP
            cli_term_width_query(cli);
#endif
          } else {
            CLI_WSTR(cli, CLI_CRLF);
          }
          cli_redraw_line(cli);
          break;

#if CLI_ENABLE_HISTORY
        /* Ctrl+P — history up (previous command) */
        case 0x10:
          cli_history_navigate(cli, CLI_HISTORY_NAV_PREV);
          break;

        /* Ctrl+N — history down (next command) */
        case 0x0E:
          cli_history_navigate(cli, CLI_HISTORY_NAV_NEXT);
          break;
#endif /* CLI_ENABLE_HISTORY */

        /* Ignore other control characters */
        default:
          if (byte >= 0x20 && byte <= 0x7E) {
            printable = True;
          }
          break;
        }

        if (printable) {
          if (byte == ASCII_QUESTION && !cli_quote_open(cli->input, cli->cursor)) {
            /* Inline help; the '?' is not part of the line. Inside quotes it is literal. */
            cli_show_help(cli);
          } else {
            /* Printable character — insert at cursor */
            cli_insert_char(cli, (char)byte);
          }
        }
      } else {
        /* Part of a sequence, or the terminal's width reply. */
      }
    }
  }

  return rc;
}

/**
 * @brief Apply the result of a submitted line (or Ctrl-D quit) to the session.
 *
 * Stops the session on @c CLI_ERR_QUIT / @c CLI_ERR_AUTH, otherwise shows the
 * next prompt — unless the line was replayed into the editor, the session is
 * restarting, or the command is waiting for a password.
 *
 * @param[in]     cli      Active CLI session.
 * @param[in]     exec_rc  Result of the executed command.
 * @param[in,out] rc       Feed result; updated when the session must stop.
 */
static void cli_after_command(cli_struct_t *cli, int8_t exec_rc, int8_t *rc) {
  if (exec_rc == CLI_ERR_QUIT || exec_rc == CLI_ERR_AUTH) {
    cli->session_state = CLI_SESSION_STOP;
    *rc = exec_rc;
  } else if (exec_rc == CLI_EXEC_REPLAY_INPUT) {
    /* The recalled line is already redrawn for editing. */
  } else if (cli->session_state == CLI_SESSION_RUN) {
    /* The command prompt, or what the command asked for (Username:, Password:). */
    cli_redisplay_input(cli);
  } else {
    /* Restarting: the banner follows. */
  }
}

/**
 * @brief Ctrl-D on an empty line: run the quit handler (hook and policy) at any level, with
 *        the same output handling as any command.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return Result of @c cli_cmd_builtin_quit().
 */
static int8_t cli_quit_key(cli_struct_t *cli) {
  bool outermost;
  int8_t rc;

  /* Reserve the (empty) editor line like a typed one, so a cli_exec() made by the quit hook
   * places its line after it. */
  cli->exec_used = cli->input_len + 1;
  outermost = cli_command_begin(cli);
  rc = cli_cmd_builtin_quit(cli, "quit", 0, NULL);
  cli_command_end(cli, outermost);

  return rc;
}

/**
 * @brief Test whether Ctrl-Z acts: where the built-in @c end works (a configuration level,
 *        or one entered from it, at privileged level).
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true in such a level.
 */
static bool cli_end_key_applies(const cli_struct_t *cli) {
  return cli_mode_entered(cli, CLI_MODE_CONFIG) && cli->privilege >= CLI_PRIV_PRIVILEGED;
}

/**
 * @brief Ctrl-Z in a configuration level: run the typed line as Enter does, then the end
 *        handler, unless the line left the configuration level or the session.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return Result of @c cli_cmd_builtin_end(), or of the line when the handler did not run.
 */
static int8_t cli_end_key(cli_struct_t *cli) {
  int8_t rc = CLI_OK;

  if (cli->input_len > 0) {
    rc = cli_submit_line(cli);
  }

  if (rc != CLI_ERR_QUIT && rc != CLI_ERR_AUTH && rc != CLI_EXEC_REPLAY_INPUT &&
      cli->session_state == CLI_SESSION_RUN && !cli_state_is_auth_input(cli) &&
      cli_end_key_applies(cli)) {
    bool outermost;

    cli->exec_used = cli->input_len + 1; /* as cli_quit_key() */
    outermost = cli_command_begin(cli);
    rc = cli_cmd_builtin_end(cli, "end", 0, NULL);
    cli_command_end(cli, outermost);
  }

  return rc;
}

/**
 * @brief Iterative command tree walk and execution.
 *
 * Matches tokens in @p argv against the command tree, descending through
 * intermediate nodes, and calls the leaf callback with remaining tokens. The
 * first word is looked up by @c cli_resolve_first().
 *
 * @param[in] cli     Active CLI session.
 * @param[in] argv    Full token array.
 * @param[in] argc    Total number of tokens.
 *
 * @return @c CLI_OK, @c CLI_ERR, @c CLI_ERR_QUIT, or @c CLI_ERR_AMBIG.
 */
static int8_t cli_execute_command(cli_struct_t *cli, const char *argv[], cli_argc_t argc) {
  int8_t rc = CLI_ERR;
  bool done = False;
  cli_cmd_handle_t parent = CLI_CMD_ROOT;

  for (cli_argc_t depth = 0; depth < argc && !done; depth++) {
    cli_cmd_handle_t h;
    int8_t r;

    if (depth == 0) {
      r = cli_resolve_first(cli, argv[0], &h);
    } else {
      r = cli_resolve_one(cli, argv[depth], parent, &h);
    }

    if (r == CLI_ERR) {
      cli_diag(cli, CMD_STR("% Unknown command: "), argv[depth], NULL);
      done = True;
    } else if (r == CLI_ERR_AMBIG) {
      cli_diag(cli, CMD_STR("% Ambiguous command: "), argv[depth], NULL);
      rc = CLI_ERR_AMBIG;
      done = True;
    } else {
      // --- Execution Path ---
      const cli_cmd_struct_t *cmd = &cli->cmd_pool[h];
      bool has_children = cli_cmd_has_children(cli, h);

      /* If this node has children and more tokens remain, descend to next level */
      if (has_children && depth + 1 < argc) {
        parent = h;
        /* continue implied by loop increment */
      } else {
        /* Execute this node's callback with remaining tokens as args */
        if (cli_cmd_runnable(cmd)) {
          cli_argc_t rem_argc = argc - depth;
          cli_session_mark_struct_t mark = cli_session_mark(cli);
          /* This command's entry: commands run from it (cli_exec()) use the ones above. */
          uint8_t slot = (uint8_t)(cli->exec_depth - 1U);
          /* The callback may remove its own command, which clears the node it would name. */
          char name[CLI_MAX_NAME_LEN];

          (void)cli_strlcpy(name, cmd->name, sizeof(name));
          /* Track the lowest level this command reaches (cli_context_enter()), and whether
           * it is removed while it runs (cli_remove_command()). */
          cli->nav_floor[slot] = cli->nav_depth;
          cli->nav_floor_priv[slot] = cli->privilege;
          cli->exec_cmd[slot] = h;
          rc = cli_cmd_run(cli, cmd, name, rem_argc, &argv[depth]);

          /* A bare submenu command (no arguments) enters that submenu. Its subcommands are
           * looked up again now: the callback may have switched to the mode (or raised the
           * privilege) they need. The callback may have replaced the session or the login
           * (a restart, cli_request_auth()), in which case navigation is left alone; or
           * removed the command, whose slot may hold another command by now; or removed a
           * submenu above it, which leaves it detached with its subcommands unreachable. */
          if (rc == CLI_OK && rem_argc == 1 && cli_session_kept(cli, &mark) &&
              cli->exec_cmd[slot] == h && cli_cmd_attached(cli, h) &&
              cli_cmd_has_children(cli, h)) {
            if (cli_context_enter(cli, h, slot) != CLI_OK) {
              CLI_DIAG(cli, "% Navigation depth limit reached.");
              rc = CLI_ERR_NOMEM;
            }
          }
        } else {
          CLI_DIAG(cli, "% Incomplete command.");
        }
        done = True;
      }
    }
  }

  return rc;
}

/**
 * @brief Parse and execute one command line.
 *
 * Trims whitespace, extracts any pipe filter, tokenises, adds interactive lines
 * to the history, and dispatches via @c cli_execute_command(). Command handlers
 * may run further lines through @c cli_exec(); those nested executions share
 * the outer command's output state (pipe filter, open output line), which only
 * the outermost execution sets up and finishes. A typed command is then reported to the
 * command log callback.
 *
 * @param[in]     cli          Active CLI session.
 * @param[in,out] line         Line to run (tokenized in place).
 * @param[in]     interactive  @c true for a line typed by the user (recorded in history and
 *                             the command log).
 *
 * @return @c CLI_OK on success, @c CLI_ERR_QUIT on exit/quit, @c CLI_ERR on
 * failure.
 */
static int8_t cli_execute(cli_struct_t *cli, char *line, bool interactive) {
  int8_t rc = CLI_OK;
  bool outermost = cli_command_begin(cli);
#if CLI_ENABLE_COMMAND_LOG
  cli_mode_t mode = cli->mode; /* the command may change it */
#endif
#if !CLI_ENABLE_HISTORY && !CLI_ENABLE_COMMAND_LOG
  (void)interactive; /* only decides whether the line is recorded */
#endif

  /* Trim leading/trailing whitespace */
  char *start = cli_skip_spaces(line);

  cli_len_t slen = (cli_len_t)strlen(start);
  while (slen > 0 && (start[slen - 1] == ' ' || start[slen - 1] == '\t')) {
    start[--slen] = '\0';
  }

  if (slen > 0) {
#if CLI_ENABLE_HISTORY
#if CLI_HISTORY_INDEX_SELECTION
    char history_line[CLI_MAX_INPUT_LEN];
    if (interactive) {
      (void)cli_strlcpy(history_line, start, CLI_MAX_INPUT_LEN);
      cli->history_cleared = False;
    }
#else
    if (interactive) {
      cli_history_add(cli, start);
    }
#endif
#endif

    const char *argv[CLI_MAX_ARGS];
    cli_argc_t argc = 0;

    /* Extract pipe filter before tokenising the command */
#if CLI_ENABLE_PIPE_FILTER
    if (outermost) {
      rc = cli_parse_filter(cli, start);
    } else if (cli_find_pipe(start) != NULL) {
      /* Nested output already flows through the outer command's filter. */
      CLI_DIAG(cli, "% Pipe filters cannot be used in a nested command.");
      rc = CLI_ERR;
    } else {
      /* Nested command without a filter. */
    }
#endif

    if (rc == CLI_OK) {
      cli_tokenize_status_enum_t tok = cli_tokenize(start, argv, CLI_MAX_ARGS, &argc);
      if (tok == CLI_TOKENIZE_TOO_MANY) {
        CLI_DIAG(cli, "% Too many arguments.");
        rc = CLI_ERR;
      } else if (tok == CLI_TOKENIZE_UNTERMINATED) {
        CLI_DIAG(cli, "% Unterminated quoted string.");
        rc = CLI_ERR;
      } else {
        /* Tokens ready. */
      }
    }

    if (rc != CLI_OK) {
      /* Reported above. */
    } else if (argc > 0) {
      rc = cli_execute_command(cli, argv, argc);
#if CLI_ENABLE_COMMAND_LOG
      if (interactive && outermost && cli->command_log_cb != NULL) {
        cli_command_output_end(cli); /* the command's output is done; the log's is unfiltered */
        cli->command_log_cb(cli, mode, argc, argv, rc);
      }
#endif
    } else {
      /* The line is not empty, so it was only a filter ('| include x'). */
      CLI_DIAG(cli, "% Missing command before '|'.");
      rc = CLI_ERR;
    }

#if CLI_ENABLE_HISTORY
#if CLI_HISTORY_INDEX_SELECTION
    /* Recorded after it ran (so 'history N' counts the entries before it), unless the
     * command cleared the history: the next login must not see it. */
    if (interactive && rc != CLI_EXEC_REPLAY_INPUT && !cli->history_cleared) {
      cli_history_add(cli, history_line);
    }
#endif
#endif
  }

  cli_command_end(cli, outermost);
  return rc;
}

/**
 * @brief Enter command execution (shared by typed lines, @c cli_exec() and the Ctrl-D quit).
 *
 * Nested executions share the outer command's output state; the outermost one starts it
 * without a pipe filter.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true for the outermost execution, which must pass it to @c cli_command_end().
 */
static bool cli_command_begin(cli_struct_t *cli) {
  bool outermost;

  outermost = (cli->exec_depth == 0U);
#if CLI_HAS_LINE_BUFFER
  if (outermost && cli->filter_line_buf_len > 0) {
    /* A partial line printed outside any command (a callback) is a line of its own, not the
     * start of this command's output or input to its filter. */
    cli_line_buffer_emit(cli, False);
  }
#endif
  cli->exec_depth++;
#if CLI_ENABLE_PIPE_FILTER
  if (outermost) {
    cli_filter_reset(cli);
  }
#endif

  return outermost;
}

/**
 * @brief Leave command execution entered with @c cli_command_begin().
 *
 * The outermost execution delivers a trailing partial line (e.g. @c cli_print() without
 * '\\n') while the filter is still active, emits a deferred filter result, and makes sure
 * the next prompt starts on a fresh line.
 *
 * @param[in] cli        Active CLI session.
 * @param[in] outermost  Value returned by the matching @c cli_command_begin().
 */
static void cli_command_end(cli_struct_t *cli, bool outermost) {
  if (outermost) {
    cli_command_output_end(cli);
  }

  cli->exec_depth--;
}

/**
 * @brief Finish the outermost command's output: end its last line, emit a deferred filter
 *        result and drop the filter.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_command_output_end(cli_struct_t *cli) {
  cli_output_end_line(cli);
#if CLI_ENABLE_PIPE_FILTER
  cli_filter_flush(cli);
  cli_filter_reset(cli);
#endif
}

/* Authentication -----------------------------------------------------------------------*/

#if CLI_ENABLE_AUTH
/**
 * @brief Clear the in-progress username and password collection buffers.
 * @param[in] cli  Active CLI session.
 */
static void cli_auth_reset_work(cli_struct_t *cli) {
  cli->auth_username[0] = '\0';
  cli_reset_input(cli);
}

/**
 * @brief Reset auth work buffers and ask for a username (the prompt is shown by the
 *        caller: @c cli_auth_prompt_username(), or @c cli_auth_handle() once the line
 *        being handled is done).
 * @param[in] cli  Active CLI session.
 */
static void cli_auth_ask_username(cli_struct_t *cli) {
  cli_auth_reset_work(cli);
  cli->auth_state = CLI_AUTH_USERNAME;
}

/**
 * @brief Reset auth work buffers and print the @c "Username: " prompt.
 * @param[in] cli  Active CLI session.
 */
static void cli_auth_prompt_username(cli_struct_t *cli) {
  cli_auth_ask_username(cli);
  cli_show_username_prompt(cli);
  cli_flush(cli);
}

/**
 * @brief Test whether the current lockout is timed but has no clock to time it.
 * @param[in] cli  Active CLI session.
 * @return @c true when the lockout could never expire.
 */
static bool cli_auth_lockout_unending(const cli_struct_t *cli) {
#if CLI_ENABLE_TIME_SOURCE
  return (cli->auth_lockout_seconds != 0UL && cli->time_source == NULL);
#else
  return (cli->auth_lockout_seconds != 0UL);
#endif
}

/**
 * @brief Test whether the current auth lockout period has expired.
 * @param[in] cli  Active CLI session.
 * @return @c true if the lockout has expired or is not active.
 */
static bool cli_auth_lockout_expired(const cli_struct_t *cli) {
  bool expired = True;

  if (cli != NULL && cli->auth_lockout_seconds != 0UL) {
#if CLI_ENABLE_TIME_SOURCE
    /* A timed lockout only exists with a clock (cli_auth_limit_reached(); the engine closes
     * the session when the clock is removed during one). */
    if (cli->time_source != NULL) {
      uint32_t now = cli->time_source(cli->time_source_ctx);
      uint32_t elapsed = now - cli->auth_lockout_started_ts;

      expired = (elapsed >= cli->auth_lockout_seconds);
    }
#endif
  }

  return expired;
}

/**
 * @brief Leave the lockout state once it has expired.
 *
 * A login lockout returns to the @c "Username:" prompt; an enable-secret lockout
 * returns the still-authenticated user to the command prompt.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_auth_lockout_end(cli_struct_t *cli) {
  bool reply_open = False; /* the terminal's width reply is being received */

#if CLI_ENABLE_LINE_WRAP
  reply_open = cli_term_width_reply_open(cli);
#endif
  if (!reply_open) {
    /* A sequence still open (a lone Esc) was typed during the lockout: it is discarded
     * with the rest of that input, instead of taking the first keys typed after it. A
     * width reply in progress (its rest may come in the next tick) is followed on. */
    cli_escape_reset(cli);
  }

  cli->auth_lockout_started_ts = 0UL;
  cli_idle_period_restart(cli); /* the idle timer was paused during the lockout */

  if (cli->auth_resume_state == CLI_AUTH_USERNAME) {
    cli->auth_attempts = 0;
    cli_auth_prompt_username(cli); /* a new login: forgets the previous username too */
  } else {
    /* Still logged in: the username stays (the enable callback receives it). */
    cli_reset_input(cli);
    cli->enable_attempts = 0;
    cli->auth_state = cli->auth_resume_state;
    cli_show_prompt(cli);
  }
}

/**
 * @brief Apply @c auth_failure_mode after too many failed login / enable attempts.
 *
 * @param[in] cli           Active CLI session.
 * @param[in] resume_state  State to restore when a lockout expires
 *                          (@c CLI_AUTH_USERNAME = log in again).
 *
 * @return @c CLI_OK when locked out, @c CLI_ERR_AUTH when the session is closed.
 */
static int8_t cli_auth_limit_reached(cli_struct_t *cli, cli_auth_state_enum_t resume_state) {
  int8_t rc = CLI_ERR_AUTH;
  bool can_lock = (cli->auth_failure_mode == CLI_AUTH_FAILURE_MODE_LOCKOUT);

#if CLI_ENABLE_TIME_SOURCE
  /* Without a clock a timed lockout could never expire: close the session instead. */
  can_lock = can_lock && (cli->auth_lockout_seconds == 0UL || cli->time_source != NULL);
#else
  can_lock = can_lock && (cli->auth_lockout_seconds == 0UL);
#endif

  if (can_lock) {
    CLI_WSTR(cli, "% Too many failed attempts. Lock-Out Session.\r\n");
    cli->auth_state = CLI_AUTH_LOCKOUT;
    cli->auth_resume_state = resume_state;
#if CLI_ENABLE_TIME_SOURCE
    if (cli->time_source != NULL) {
      cli->auth_lockout_started_ts = cli->time_source(cli->time_source_ctx);
    }
#endif
    rc = CLI_OK;
  } else {
    CLI_WSTR(cli, "% Too many failed attempts. Closing Session.\r\n");
    cli->session_state = CLI_SESSION_STOP;
  }

  return rc;
}

/**
 * @brief Verify collected credentials and transition auth state.
 *
 * Calls @c authorization_cb or searches the local user table.  On success, marks the
 * session authenticated and starts it at the login floor: @c CLI_MODE_ENABLE for
 * privileged users, @c CLI_MODE_EXEC otherwise.  On failure, increments the attempt
 * counter and re-prompts or applies the failure mode.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c CLI_OK to continue, @c CLI_ERR_AUTH on permanent failure.
 */
static int8_t cli_auth_verify(cli_struct_t *cli) {
  int8_t ok = CLI_ERR_AUTH;
  int8_t rc = CLI_OK;
  cli_len_t match = -1;

  /* Every login starts from a clean, unprivileged state. The mode-change callback hears of
   * it only when something changes (the password is still typed in at this point). */
  cli_nav_reset(cli, CLI_MODE_EXEC);
  if (cli->privilege != CLI_PRIV_USER) {
    cli_set_privilege(cli, CLI_PRIV_USER);
  }

  if (cli->authorization_cb != NULL) {
    ok = cli_auth_run_callback(cli, cli->authorization_cb);
  } else {
    /* Every entry is checked with constant-time comparisons and without stopping at a
     * match, so response time does not reveal which usernames exist or how much of a
     * password was right. */
    for (cli_len_t i = 0; i < cli->num_users; i++) {
      bool user_ok = cli_secret_equal(cli->users[i], cli->auth_username, CLI_MAX_USERNAME_LEN);
      bool pass_ok = cli_secret_equal(cli->passwords[i], cli->input, CLI_MAX_PASSWORD_LEN);
      if (user_ok && pass_ok && match < 0) {
        match = i;
      }
    }
    if (match >= 0) {
      ok = CLI_OK;
    }
  }

  /* The typed password is not needed any more: gone before anything reacts to the result
   * (privilege change, mode-change callback), so nothing can show or keep it. */
  cli_wipe_input(cli);

  if (cli->session_state != CLI_SESSION_RUN) {
    /* The callback restarted or stopped the session: this attempt belongs to the old one. */
  } else if (cli->auth_state != CLI_AUTH_PASSWORD) {
    /* The callback asked for a new login (cli_request_auth()). That replaces this attempt;
     * its prompt is shown when the line is done. */
  } else if (ok == CLI_OK) {
    /* Logged in before anything reacts to it: a line a mode-change callback has redrawn
     * shows the command prompt, not the "Password:" prompt. */
    cli->auth_state = CLI_AUTH_AUTHENTICATED;
    cli->auth_attempts = 0;
    if (match >= 0) {
      cli_set_privilege(cli, cli->user_privileges[match]);
    }
    if (cli->session_state == CLI_SESSION_RUN && cli->auth_state == CLI_AUTH_AUTHENTICATED) {
      /* The session starts at this login's floor, with no level to 'exit' back to:
       * privileged exec for a privileged user, user exec otherwise. Levels the callback
       * entered while the login was checked (cli_set_mode()) are not kept. */
      if (cli->privilege >= CLI_PRIV_PRIVILEGED) {
        cli_nav_reset(cli, CLI_MODE_ENABLE);
      } else {
        cli_nav_reset(cli, CLI_MODE_EXEC);
      }
    }
    rc = CLI_OK;
  } else {
    if (cli->privilege != CLI_PRIV_USER) {
      cli_set_privilege(cli, CLI_PRIV_USER); /* Never keep what a rejecting callback granted. */
    }
    cli->auth_attempts++;
    CLI_WSTR(cli, "% Authentication failed.\r\n");

    if (cli->auth_attempts >= CLI_AUTH_MAX_ATTEMPTS) {
      rc = cli_auth_limit_reached(cli, CLI_AUTH_USERNAME);
    } else {
      cli_auth_ask_username(cli);
      rc = CLI_OK;
    }
  }

  return rc;
}

static bool cli_auth_secret_input(const cli_struct_t *cli) {
  return cli &&
         (cli->auth_state == CLI_AUTH_PASSWORD || cli->auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD);
}

/**
 * @brief Number of characters the current credential prompt accepts.
 *
 * One more than the longest valid entry: an entry typed too long keeps its extra
 * character and therefore never matches, instead of being cut down to a valid one.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return Maximum input length (below @c CLI_MAX_INPUT_LEN, see the config check).
 */
static cli_len_t cli_auth_input_limit(const cli_struct_t *cli) {
  cli_len_t limit = CLI_MAX_INPUT_LEN - 1;

  if (cli != NULL) {
    if (cli->auth_state == CLI_AUTH_USERNAME) {
      limit = CLI_MAX_USERNAME_LEN;
    } else if (cli->auth_state == CLI_AUTH_PASSWORD) {
      limit = CLI_MAX_PASSWORD_LEN;
    } else if (cli->auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD) {
      limit = CLI_MAX_ENABLE_SECRET_LEN;
    } else {
      /* To silence MISRA */
    }
  }

  return limit;
}

static int8_t cli_auth_submit_line(cli_struct_t *cli) {
  int8_t rc = CLI_OK;

  /* What is asked for next is shown by cli_auth_handle() once the line is done. */
  if (cli->auth_state == CLI_AUTH_USERNAME && cli->input_len == 0) {
    /* Enter alone is not a login attempt (it is how a user checks that the line is
     * alive): ask for the username again, as login(1) does. */
    cli_auth_ask_username(cli);

  } else if (cli->auth_state == CLI_AUTH_USERNAME) {
    (void)cli_strlcpy(cli->auth_username, cli->input, sizeof(cli->auth_username));
    cli_reset_input(cli);
    cli->auth_state = CLI_AUTH_PASSWORD;

  } else if (cli->auth_state == CLI_AUTH_PASSWORD) {
    rc = cli_auth_verify(cli); /* wipes the typed password */

  } else if (cli->auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD) {
    rc = cli_auth_enable_check(cli); /* wipes the typed secret */

  } else {
    /* To silence MISRA */
  }

  return rc;
}

/**
 * @brief Run a credential check callback (login or enable secret) like a command.
 *
 * Output it prints is finished properly, and a prompt change it causes
 * (@c cli_request_auth()) is shown after it rather than in the middle. The typed secret
 * occupies the editor's line, so a @c cli_exec() it makes is placed after it.
 *
 * @param[in] cli  Active CLI session.
 * @param[in] fn   Callback; receives the username and the typed secret.
 *
 * @return The callback's result.
 */
static int8_t cli_auth_run_callback(cli_struct_t *cli, cli_auth_fn fn) {
  bool outermost;
  int8_t ok;

  cli->exec_used = cli->input_len + 1;
  outermost = cli_command_begin(cli);
  ok = fn(cli, cli->auth_username, cli->input);
  cli_command_end(cli, outermost);

  return ok;
}

/**
 * @brief Check the typed enable secret, wipe it and apply the result.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c CLI_OK, or @c CLI_ERR_AUTH when the attempt limit closes the session.
 */
static int8_t cli_auth_enable_check(cli_struct_t *cli) {
  int8_t rc = CLI_OK;
  int8_t ok;

  if (cli->enable_privilege_cb != NULL) {
    ok = cli_auth_run_callback(cli, cli->enable_privilege_cb);
  } else if (cli_secret_equal(cli->input, cli->enable_privilege_secret,
                              CLI_MAX_ENABLE_SECRET_LEN)) {
    ok = CLI_OK;
  } else {
    ok = CLI_ERR_AUTH;
  }
  cli_wipe_input(cli); /* do not leave the secret in memory */

  if (cli->session_state != CLI_SESSION_RUN) {
    /* The callback restarted or stopped the session: nothing of this attempt is shown. */
  } else if (cli->auth_state != CLI_AUTH_ENABLE_MODE_PASSWORD) {
    /* The callback asked for something else instead (cli_request_auth(): a new login).
     * That replaces this attempt; its prompt is shown when the line is done. */
  } else {
    cli->auth_state = cli->auth_resume_state;
    cli_auth_enable_result(cli, ok, &rc);
  }

  return rc;
}

/**
 * @brief Apply the result of an enable-secret check: privileged exec, or a failed attempt.
 *
 * @param[in]     cli  Active CLI session.
 * @param[in]     ok   @c CLI_OK when the secret was accepted.
 * @param[in,out] rc   Set to @c CLI_ERR_AUTH when the attempt limit closes the session.
 */
static void cli_auth_enable_result(cli_struct_t *cli, int8_t ok, int8_t *rc) {
  if (ok == CLI_OK) {
    cli->enable_attempts = 0;
    (void)cli_enable_enter(cli);
  } else {
    CLI_WSTR(cli, "% Access denied.\r\n");
    cli->enable_attempts++;
    if (cli->enable_attempts >= CLI_AUTH_MAX_ATTEMPTS) {
      *rc = cli_auth_limit_reached(cli, cli->auth_resume_state);
    }
  }
}

static int8_t cli_auth_handle(cli_struct_t *cli, int byte) {
  int8_t rc = CLI_OK;
  bool done = False;

  if (cli_eol_pair(cli, byte)) {
    done = True; /* second byte of a CR LF / LF CR line ending */
  } else {
    /* Swallow escape sequences without acting on them: cursor keys, Delete and history
     * recall must not echo the hidden password or reveal previous commands. A key is user
     * activity (a sequence once complete); the terminal's width reply is not. */
    cli_esc_result_enum_t esc = cli_process_escape(cli, byte, False);

    if (esc != CLI_ESC_PART) {
      cli_touch_activity_internal(cli);
    }
    done = (esc != CLI_ESC_NONE);
  }

  if (!done) {
    switch (byte) {
    case ASCII_CR:
    case ASCII_LF: {
      int8_t exec_rc;

      cli_input_newline(cli);
      /* Until the line is done no prompt is on screen: what callbacks print or run while
       * it is handled (cli_exec(), cli_request_auth()) shows none of its own. */
      cli->auth_line_pending = True;
      exec_rc = cli_auth_submit_line(cli);
      cli->auth_line_pending = False;

      if (exec_rc == CLI_ERR_AUTH) {
        cli->session_state = CLI_SESSION_STOP;
        rc = CLI_ERR_AUTH;
      } else if (cli->session_state != CLI_SESSION_RUN) {
        /* A callback restarted or stopped the session: the banner (or nothing) follows. */
      } else {
        /* The prompt for what is asked next, once: the command prompt, "Username:",
         * "Password:", or nothing during a lockout. */
        cli_redisplay_input(cli);
      }
    } break;

    case ASCII_BS:
    case ASCII_DEL:
      cli_auth_backspace(cli);
      break;

    case 0x0B:
    case 0x15:
    case 0x18:
      cli_auth_clear_input(cli);
      break;

    default:
      if (byte >= 0x20 && byte <= 0x7E) {
        cli_auth_insert_char(cli, (char)byte);
      }
      break;
    }
  }

  return rc;
}
#endif

/**
 * @brief Recognise the second byte of a two-byte line ending.
 *
 * A line is submitted by the first CR or LF. If the very next byte is the other
 * one (CR LF or LF CR, as sent by different terminals), it belongs to the same
 * line ending and must not submit an empty line. Two identical bytes (CR CR,
 * LF LF) are two separate line endings.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] byte  Received byte.
 *
 * @return @c true if @p byte completes the previous line ending and is to be ignored.
 */
static bool cli_eol_pair(cli_struct_t *cli, int byte) {
  bool is_eol = (byte == ASCII_CR || byte == ASCII_LF);
  bool pair = (is_eol && cli->eol_prev != 0U && byte != (int)cli->eol_prev);

  cli->eol_prev = 0U;
  if (is_eol && !pair) {
    cli->eol_prev = (uint8_t)byte;
  }
  return pair;
}

/**
 * @brief Empty the line editor.
 *
 * While commands execute, the head of @c input[] holds the line(s) they run and their
 * @c argv strings point into it, so the bytes are left alone then: the editor only
 * forgets the line. The executing line is cleared once it has finished
 * (@c cli_submit_line(), @c cli_exec_area_run()).
 *
 * A partly typed password or enable secret is erased, not just forgotten (a restart,
 * a new login or Ctrl-U while it is typed). It always occupies @c input[0..input_len):
 * lines run by @c cli_exec() are placed after it.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_reset_input(cli_struct_t *cli) {
  if (cli != NULL) {
#if CLI_ENABLE_AUTH
    if (cli_auth_secret_input(cli)) {
      volatile char *p = cli->input;
      for (cli_len_t i = 0; i < cli->input_len; i++) {
        p[i] = '\0';
      }
    }
#endif
    if (cli->exec_depth == 0U) {
      cli->input[0] = '\0';
    }
    cli->input_len = 0;
    cli->cursor = 0;
  }
}

/**
 * @brief Return every per-session state to its initial value (shared by
 *        @c cli_start() and @c cli_restart_session()).
 *
 * Configuration (commands, users, callbacks, policies) is kept.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_session_reset(cli_struct_t *cli) {
  cli_nav_reset(cli, CLI_MODE_EXEC);
  cli_set_privilege(cli, CLI_PRIV_USER);
  cli_escape_reset(cli);
  cli_reset_input(cli);
#if CLI_ENABLE_IDLE_TIMEOUT
  cli->idle_armed = False; /* nothing to reset until the user types */
#endif
#if CLI_ENABLE_HISTORY
  /* A restarted session may belong to a different user: do not expose old commands. */
  (void)cli_clear_history(cli);
#if CLI_HISTORY_INDEX_SELECTION
  cli->history_replay = (cli_history_idx_t)-1;
#endif
#endif
  if (cli->exec_depth == 0U) {
    /* While a command runs (it restarted the session), the output state is its own:
     * cli_command_end() delivers the rest, applies the filter and resets it. */
#if CLI_ENABLE_PIPE_FILTER
    cli_filter_reset(cli);
#endif
#if CLI_HAS_LINE_BUFFER
    cli->filter_line_buf_len = 0;
#endif
    cli->out_open = False;
  }
#if CLI_ENABLE_AUTH
  /* A lockout that is still running belongs to the line, not to the session: a new session
   * (a reconnect, a terminal that reopens the port) must not end it early, or every
   * restart would allow a fresh round of password guesses. The new session waits it out
   * (see the session start); its identity starts empty all the same. */
  if (cli->auth_state == CLI_AUTH_LOCKOUT && !cli_auth_lockout_expired(cli)) {
    /* Kept: auth_state and auth_lockout_started_ts. */
  } else {
    cli->auth_state = CLI_AUTH_NONE;
    cli->auth_lockout_started_ts = 0UL;
  }
  cli->auth_attempts = 0;
  cli->enable_attempts = 0;
  cli_auth_reset_work(cli);
#endif
}

/**
 * @brief Note the session and login state before a callback runs.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return The mark to compare with @c cli_session_kept() afterwards.
 */
static cli_session_mark_struct_t cli_session_mark(const cli_struct_t *cli) {
  cli_session_mark_struct_t mark;

  mark.session_state = cli->session_state;
#if CLI_ENABLE_AUTH
  mark.auth_state = cli->auth_state;
#endif

  return mark;
}

/**
 * @brief Test whether a callback kept the session and login it ran in.
 *
 * A callback that restarted or stopped the session, asked for a new login or started a
 * password prompt has replaced them: what the finished command would still do (enter a
 * submenu, raise the privilege) belongs to the old ones.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] mark  State noted by @c cli_session_mark() before the callback.
 *
 * @return @c true when nothing was replaced.
 */
static bool cli_session_kept(const cli_struct_t *cli, const cli_session_mark_struct_t *mark) {
  bool kept = (cli->session_state == mark->session_state);

#if CLI_ENABLE_AUTH
  kept = kept && (cli->auth_state == mark->auth_state);
#endif

  return kept;
}

/**
 * @brief Enter privileged exec: the result of 'enable'.
 *
 * The mode is entered before privilege is raised so the saved navigation level is the
 * unprivileged one that a later 'exit' returns to. The privilege is not raised when the
 * mode-change callback replaced the session or the login: it was granted to this user,
 * not to the next one.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c CLI_OK, or the @c cli_set_mode() error when the navigation depth is reached.
 */
static int8_t cli_enable_enter(cli_struct_t *cli) {
  cli_session_mark_struct_t mark = cli_session_mark(cli);
  int8_t rc = cli_set_mode(cli, CLI_MODE_ENABLE);

  if (rc != CLI_OK) {
    CLI_DIAG(cli, "% Navigation depth limit reached.");
  } else if (cli_session_kept(cli, &mark) && cli->privilege < CLI_PRIV_PRIVILEGED) {
    cli_set_privilege(cli, CLI_PRIV_PRIVILEGED); /* raised to it, never lowered */
  } else {
    /* Already privileged, or the mode-change callback replaced the session / login. */
  }

  return rc;
}

/**
 * @brief Test whether input bytes currently belong to a login / password prompt
 *        (or a lockout) rather than the command line editor.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true while credentials are being collected or input is locked out.
 */
static bool cli_state_is_auth_input(const cli_struct_t *cli) {
#if CLI_ENABLE_AUTH
  return (cli != NULL) &&
         (cli->auth_state == CLI_AUTH_USERNAME || cli->auth_state == CLI_AUTH_PASSWORD ||
          cli->auth_state == CLI_AUTH_ENABLE_MODE_PASSWORD || cli->auth_state == CLI_AUTH_LOCKOUT);
#else
  (void)cli;
  return False;
#endif
}

/* Navigation (mode / submenu context) --------------------------------------------------*/

/**
 * @brief Test whether @p h refers to a live command node of @p cli.
 *
 * Rejects @c CLI_CMD_INVALID, @c CLI_CMD_ROOT and every other negative value,
 * out-of-range indices, and unused slots.
 *
 * @param[in] cli  CLI session (may be @c NULL).
 * @param[in] h    Handle to check.
 *
 * @return @c true when @c cli->cmd_pool[h] is an in-use node.
 */
static bool cli_handle_valid(const cli_struct_t *cli, cli_cmd_handle_t h) {
  return (cli != NULL && cli->cmd_pool != NULL && h >= 0 && h < cli->cmd_pool_size &&
          CLI_CMD_IS_IN_USE(&cli->cmd_pool[h]));
}

/**
 * @brief Invoke the mode / privilege change callback, if one is registered.
 * @param[in] cli  Active CLI session.
 */
static void cli_notify_mode_change(cli_struct_t *cli) {
  if (cli->on_mode_change != NULL) {
    cli->on_mode_change(cli, cli->mode, cli->privilege);
  }
}

/**
 * @brief Save the current mode and submenu context as a navigation level.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c CLI_OK, or @c CLI_ERR_NOMEM when @c CLI_MAX_CONTEXT_DEPTH levels
 *         are already saved.
 */
static int8_t cli_nav_push(cli_struct_t *cli) {
  int8_t rc = CLI_ERR_NOMEM;

  if (cli->nav_depth < (uint8_t)CLI_MAX_CONTEXT_DEPTH) {
    cli->nav_stack[cli->nav_depth].mode = cli->mode;
    cli->nav_stack[cli->nav_depth].context = cli->context;
    cli->nav_stack[cli->nav_depth].privilege = cli->privilege;
    cli->nav_depth++;
    rc = CLI_OK;
  }

  return rc;
}

/**
 * @brief Number of @c nav_floor entries in use: one per running command.
 *
 * Login / enable-secret callbacks also count as running (@c cli_auth_run_callback()) without
 * going through the @c CLI_MAX_EXEC_DEPTH check of @c cli_exec(), so the count is bounded
 * by the size of the arrays as well.
 *
 * @param[in] cli  Active CLI session.
 * @return Entries to update.
 */
static uint8_t cli_nav_floors_active(const cli_struct_t *cli) {
  return (cli->exec_depth < (uint8_t)CLI_MAX_EXEC_DEPTH) ? cli->exec_depth
                                                         : (uint8_t)CLI_MAX_EXEC_DEPTH;
}

/**
 * @brief Return to the saved navigation level @p level, discarding it and every
 *        level above it.
 *
 * Mode, submenu context and privilege are restored from the level's frame; the
 * mode-change callback fires once if mode or privilege changed.
 *
 * @param[in] cli    Active CLI session.
 * @param[in] level  Index of the frame to return to (< @c nav_depth).
 */
static void cli_nav_return(cli_struct_t *cli, uint8_t level) {
  const cli_nav_frame_struct_t *frame = &cli->nav_stack[level];
  bool changed = (frame->mode != cli->mode || frame->privilege != cli->privilege);

  for (uint8_t k = 0U; k < cli_nav_floors_active(cli); k++) {
    if (level < cli->nav_floor[k]) {
      /* A running command returned to an enclosing level (see cli_context_enter()). */
      cli->nav_floor[k] = level;
      cli->nav_floor_priv[k] = frame->privilege;
    }
  }
  cli->nav_depth = level;
  cli->mode = frame->mode;
  cli->context = frame->context;
  cli->privilege = frame->privilege;
  if (changed) {
    cli_notify_mode_change(cli);
  }
}

/**
 * @brief Drop all saved navigation levels: @p mode at the root becomes the login floor.
 *
 * The callers that return to user exec then set @c CLI_PRIV_USER; a login keeps the
 * privilege it granted, with privileged exec as the floor of a privileged one.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] mode  Floor mode: @c CLI_MODE_EXEC, or @c CLI_MODE_ENABLE for a privileged login.
 */
static void cli_nav_reset(cli_struct_t *cli, cli_mode_t mode) {
  cli_mode_t old_mode = cli->mode;

  for (uint8_t k = 0U; k < (uint8_t)CLI_MAX_EXEC_DEPTH; k++) {
    cli->nav_floor[k] = 0U;
    cli->nav_floor_priv[k] = CLI_PRIV_USER;
  }
  cli->nav_depth = 0U;
  cli->context = CLI_CMD_ROOT;
  cli->mode = mode;
  if (cli->mode != old_mode) {
    cli_notify_mode_change(cli);
  }
}

/**
 * @brief Re-point the current context and every saved level that is @p removed, or a
 *        submenu below it, to @p replacement (used when a command node is deleted).
 *
 * @param[in] cli          Active CLI session.
 * @param[in] removed      Handle that is about to become invalid.
 * @param[in] replacement  Handle (or @c CLI_CMD_ROOT) to use instead.
 */
static void cli_nav_relocate(cli_struct_t *cli, cli_cmd_handle_t removed,
                             cli_cmd_handle_t replacement) {
  bool moved = False;

  if (cli_is_within(cli, cli->context, removed)) {
    cli->context = replacement;
    moved = True;
  }
  for (uint8_t i = 0U; i < cli->nav_depth; i++) {
    if (cli_is_within(cli, cli->nav_stack[i].context, removed)) {
      cli->nav_stack[i].context = replacement;
      moved = True;
    }
  }

  if (moved) {
    /* A level now identical to the level above it (or to the current state) records a
     * submenu that no longer exists: 'exit' would leave it without changing anything.
     * Such levels are dropped. */
    uint8_t kept = 0U;
    uint8_t dropped_below[CLI_MAX_EXEC_DEPTH] = {0U};
    for (uint8_t i = 0U; i < cli->nav_depth; i++) {
      const cli_nav_frame_struct_t *f = &cli->nav_stack[i];
      /* The level above: the next saved one, or the current state above the last. */
      cli_mode_t above_mode = cli->mode;
      cli_cmd_handle_t above_context = cli->context;
      cli_priv_t above_privilege = cli->privilege;

      if (i + 1U < cli->nav_depth) {
        above_mode = cli->nav_stack[i + 1U].mode;
        above_context = cli->nav_stack[i + 1U].context;
        above_privilege = cli->nav_stack[i + 1U].privilege;
      }

      if (f->mode != above_mode || f->context != above_context || f->privilege != above_privilege) {
        cli->nav_stack[kept] = *f;
        kept++;
      } else {
        for (uint8_t k = 0U; k < cli_nav_floors_active(cli); k++) {
          if (i < cli->nav_floor[k]) {
            dropped_below[k]++;
          }
        }
      }
    }
    cli->nav_depth = kept;
    /* The level each running command reached keeps its place among the remaining levels
     * (a command may remove a submenu that encloses the commands running it). */
    for (uint8_t k = 0U; k < cli_nav_floors_active(cli); k++) {
      cli->nav_floor[k] = (uint8_t)(cli->nav_floor[k] - dropped_below[k]);
    }
  }
}

/**
 * @brief Leave the built-in @p removed (about to be deleted): return to the level it was
 *        entered from, as @c exit would. Unlike other submenus it has no parent level.
 */
static void cli_nav_leave(cli_struct_t *cli, cli_cmd_handle_t removed) {
  uint8_t depth = cli->nav_depth;
  uint8_t inside = (uint8_t)(depth + 1U); /* lowest level inside it; none yet */

  for (uint8_t i = 0U; i < depth && inside > depth; i++) {
    if (cli_is_within(cli, cli->nav_stack[i].context, removed)) {
      inside = i;
    }
  }
  if (inside > depth && cli_is_within(cli, cli->context, removed)) {
    inside = depth; /* the current level */
  }

  if (inside == 0U) {
    /* Not reached: entering a submenu saves the level below it. */
    cli_nav_relocate(cli, removed, CLI_CMD_ROOT);
  } else if (inside <= depth) {
    cli_nav_return(cli, (uint8_t)(inside - 1U));
  } else {
    /* Not inside it. */
  }
}

/**
 * @brief Test whether @p node is @p ancestor or lies in its subtree.
 *
 * @param[in] cli       Active CLI session.
 * @param[in] node      Node to test (may be @c CLI_CMD_ROOT).
 * @param[in] ancestor  Subtree root.
 *
 * @return @c true if following parent links from @p node reaches @p ancestor.
 */
static bool cli_is_within(const cli_struct_t *cli, cli_cmd_handle_t node,
                          cli_cmd_handle_t ancestor) {
  bool within = False;

  /* Each step moves one level up; a tree cannot be deeper than the pool. */
  for (cli_poolsize_t steps = 0; steps <= cli->cmd_pool_size && !within; steps++) {
    if (node == ancestor) {
      within = True;
    } else if (cli_handle_valid(cli, node)) {
      node = cli->cmd_pool[node].parent;
    } else {
      break; /* reached the root or a detached node */
    }
  }

  return within;
}

#if CLI_ENABLE_MODE_NAMES
/**
 * @brief Look up the display name registered for @p mode.
 *
 * @param[in] cli   Active CLI session.
 * @param[in] mode  Mode value.
 *
 * @return The non-empty name, or @c NULL if the mode has none.
 */
static const char *cli_mode_name(const cli_struct_t *cli, cli_mode_t mode) {
  const char *name = NULL;

  for (int i = 0; i < (int)CLI_MAX_MODES && name == NULL; i++) {
    if (cli->mode_name_ids[i] == mode && mode != CLI_MODE_ANY && cli->mode_names[i][0] != '\0') {
      name = cli->mode_names[i];
    }
  }

  return name;
}
#endif

static int8_t cli_submit_line(cli_struct_t *cli) {
  int8_t rc = CLI_ERR;

  if (cli != NULL) {
#if CLI_ENABLE_HISTORY
    /* Browsing ends with every submitted line, also one that is not stored (empty, or the
     * same as the newest entry): the next Up starts again from the newest entry. */
    cli->history_nav = (cli_history_idx_t)0;
#if CLI_HISTORY_RESTORE_PREBROWSE_LINE
    cli->history_saved[0] = '\0';
#endif
#endif
    /* The typed line is executed in place; reserve it so cli_exec() calls made by the
     * command place their lines after it. */
    cli->exec_used = cli->input_len + 1;
    rc = cli_execute(cli, cli->input, True);
#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
    if (rc == CLI_EXEC_REPLAY_INPUT && cli_history_replay_load(cli)) {
      /* The recalled line is now in the editor, redrawn for editing. */
    } else
#endif
    {
      if (rc == CLI_EXEC_REPLAY_INPUT) {
        rc = CLI_OK;
      }
      cli_reset_input(cli);
    }
  }

  return rc;
}

#if CLI_ENABLE_HISTORY && CLI_HISTORY_INDEX_SELECTION
/**
 * @brief Load the entry selected by @c history N into the line editor.
 *
 * @param[in] cli  Active CLI session.
 *
 * @return @c true if an entry was pending and has been loaded (and redrawn).
 */
static bool cli_history_replay_load(cli_struct_t *cli) {
  bool loaded = False;

  if (cli->history_replay >= 0) {
    (void)cli_strlcpy(cli->input, &cli->history_buf[cli->history_off[cli->history_replay]],
                      CLI_MAX_INPUT_LEN);
    cli->input_len = (cli_len_t)strlen(cli->input);
    cli->cursor = cli->input_len;
    cli->history_replay = (cli_history_idx_t)-1;
    cli_redraw_line(cli);
    loaded = True;
  }

  return loaded;
}
#endif

#if CLI_ENABLE_AUTH
static void cli_auth_backspace(cli_struct_t *cli) {
  if (cli != NULL && cli->input_len > 0) {
    cli->input_len--;
    cli->input[cli->input_len] = '\0';
    cli->cursor = cli->input_len;
    if (cli_auth_secret_input(cli)) {
      /* Nothing typed is on screen. */
    }
#if CLI_ENABLE_LINE_WRAP
    else if (cli_wrap_aware(cli)) {
      cli_cursor_goto(cli, cli->input_len + 1, cli->input_len); /* also to the row above */
      CLI_WSTR(cli, "\x1b"
                    "[K");
    }
#endif
    else {
      CLI_WSTR(cli, "\x08"
                    " \x08");
    }
  }
}

static void cli_auth_clear_input(cli_struct_t *cli) {
  if (cli != NULL) {
    if (!cli_auth_secret_input(cli)) {
      while (cli->input_len > 0) {
        cli_auth_backspace(cli);
      }
    } else {
      cli_reset_input(cli);
    }
  }
}

static void cli_auth_insert_char(cli_struct_t *cli, char c) {
  if (cli != NULL) {
    if (cli->input_len < cli_auth_input_limit(cli)) {
      cli->input[cli->input_len++] = c;
      cli->input[cli->input_len] = '\0';
      cli->cursor = cli->input_len;
      if (!cli_auth_secret_input(cli)) {
        cli_write_char(cli, c);
#if CLI_ENABLE_LINE_WRAP
        cli_cursor_settle(cli, cli->input_len);
#endif
      }
    } else {
      cli_write_char(cli, ASCII_BELL);
    }
  }
}
#endif

/* Escape-Sequence State Machine --------------------------------------------------------*/

/**
 * @brief Feed one byte into the VT100 / ANSI escape-sequence state machine.
 *
 * Recognises Esc + key (@c handle_esc_key()), and @c ESC [ (CSI) and @c ESC O (SS3)
 * sequences following the ECMA-48 byte classes: parameter bytes 0x30-0x3F, intermediate bytes
 * 0x20-0x2F, final byte 0x40-0x7E. The first and the last numeric parameter are
 * kept; keys use the first, and extra parameters such as the @c ;5 modifier of
 * Ctrl+Arrow are ignored. The last is the column of the terminal's reply to a width
 * query (<tt>ESC [ row ; column R</tt>, @c cli_term_width_query()), which is taken
 * while that reply is awaited, also during credential input. Sequences with private
 * markers (@c < @c = @c > @c ?) or
 * intermediate bytes are consumed without action. An SS3 sequence may carry
 * modifier digits before its key code (@c ESC O 2 P); the Linux console's
 * F1-F5 (@c ESC [ [ A .. @c E) are consumed without action. A control byte
 * inside a sequence aborts it and is processed normally. After Ctrl+V or Esc Q a printable
 * key is inserted as is, when dispatching; any other key acts as usual.
 *
 * For example: Up Arrow sends: 0x1B (ESC), then [, then A often read as \033[A
 *
 * Only a completed sequence is a key the user pressed (@c CLI_ESC_KEY): the bytes before
 * its last one, and the terminal's own width reply, are not user activity.
 *
 * @param[in] cli       Active CLI session.
 * @param[in] b         Received byte.
 * @param[in] dispatch  @c true to act on completed key sequences; @c false to
 *                      only consume them (used while collecting credentials).
 *
 * @return @c CLI_ESC_NONE when the byte is not part of a sequence (the caller handles it),
 *         @c CLI_ESC_KEY when it completes a key's sequence, otherwise @c CLI_ESC_PART.
 */
static cli_esc_result_enum_t cli_process_escape(cli_struct_t *cli, int b, bool dispatch) {
  cli_esc_result_enum_t result = CLI_ESC_PART;
  bool is_param = (b >= 0x30 && b <= 0x3F);
  bool is_inter = (b >= 0x20 && b <= 0x2F);
  bool is_final = (b >= 0x40 && b <= 0x7E);

  switch (cli->esc_state) {
  case ESC_STATE_NORMAL:
  case ESC_STATE_QUOTE:
    if (b == ASCII_ESC) {
      cli->esc_state = ESC_STATE_ESC;
      cli->esc_param = 0;
#if CLI_ENABLE_LINE_WRAP
      cli->esc_param_last = 0;
#endif
    } else if (cli->esc_state == ESC_STATE_QUOTE && dispatch && b >= 0x20 && b < ASCII_DEL) {
      cli->esc_state = ESC_STATE_NORMAL;
      cli_insert_char(cli, (char)b); /* '?' included */
      result = CLI_ESC_KEY;
    } else {
      cli->esc_state = ESC_STATE_NORMAL;
      result = CLI_ESC_NONE; /* not an escape byte; any other key after Ctrl-V acts as usual */
    }
    break;

  case ESC_STATE_ESC:
    if (b == ASCII_LSBRACKET) {
      cli->esc_state = ESC_STATE_CSI;
    } else if (b == ASCII_CAP_O) {
      cli->esc_state = ESC_STATE_SS3;
    } else if (b == ASCII_ESC) {
      /* Repeated ESC: start over. */
    } else if (handle_esc_key(cli, b, dispatch)) {
      result = CLI_ESC_KEY; /* the key set the next state */
    } else {
      /* ESC + other key (e.g. Alt+key): drop the ESC, process the key normally. */
      cli->esc_state = ESC_STATE_NORMAL;
      result = CLI_ESC_NONE;
    }
    break;

  case ESC_STATE_CSI:
  case ESC_STATE_CSI_PARAM:
  case ESC_STATE_CSI_REST:
  case ESC_STATE_CSI_IGNORE:
    if (b == ASCII_LSBRACKET && cli->esc_state == ESC_STATE_CSI) {
      /* ESC [ [ A .. ESC [ [ E: F1-F5 of the Linux console. */
      cli->esc_state = ESC_STATE_CSI_FKEY;
    } else if (b >= ASCII_DIGIT_0 && b <= ASCII_DIGIT_9 &&
               (cli->esc_state == ESC_STATE_CSI || cli->esc_state == ESC_STATE_CSI_PARAM)) {
      int digit = b - ASCII_DIGIT_0;
      cli->esc_state = ESC_STATE_CSI_PARAM;
      /* Saturate before multiplying: 9999 * 10 does not fit a 16-bit int (AVR). */
      if (cli->esc_param <= (ESC_PARAM_MAX - digit) / 10) {
        cli->esc_param = cli->esc_param * 10 + digit;
      } else {
        cli->esc_param = ESC_PARAM_MAX;
      }
    } else if (is_param) {
      if (b == ASCII_SEMICOLON || b == ASCII_COLON) {
        if (cli->esc_state == ESC_STATE_CSI || cli->esc_state == ESC_STATE_CSI_PARAM) {
          cli->esc_state = ESC_STATE_CSI_REST; /* further parameters: only the last is kept */
        }
#if CLI_ENABLE_LINE_WRAP
        cli->esc_param_last = 0;
#endif
      } else if (b >= ASCII_LESS) {
        cli->esc_state = ESC_STATE_CSI_IGNORE; /* private marker: not a key we know */
      }
#if CLI_ENABLE_LINE_WRAP
      else if (cli->esc_state == ESC_STATE_CSI_REST) {
        /* A digit: the other parameter bytes are handled above. */
        int digit = b - ASCII_DIGIT_0;
        if (cli->esc_param_last <= (ESC_PARAM_MAX - digit) / 10) {
          cli->esc_param_last = cli->esc_param_last * 10 + digit;
        } else {
          cli->esc_param_last = ESC_PARAM_MAX;
        }
      }
#endif
      else {
        /* Digits of an ignored parameter. */
      }
    } else if (is_inter) {
      cli->esc_state = ESC_STATE_CSI_IGNORE;
    } else if (is_final) {
#if CLI_ENABLE_LINE_WRAP
      if (b == ASCII_CAP_R && cli->esc_state == ESC_STATE_CSI_REST && cli->term_width_query) {
        /* The reply to cli_term_width_query(): ESC [ row ; column R, taken at the far right.
         * Only while a reply is awaited: the same bytes are a modified F3 on some
         * terminals. */
        cli->term_width_query = False;
        if (cli->esc_param_last > 0) {
          cli_term_width_apply(cli, (uint16_t)cli->esc_param_last);
        }
      } else
#endif
      {
        if (dispatch && cli->esc_state != ESC_STATE_CSI_IGNORE) {
          handle_csi(cli, (char)b);
        } else {
          /* Consumed without action (credential input, an unknown sequence). */
        }
        result = CLI_ESC_KEY;
      }
      cli_escape_reset(cli);
    } else if (b == ASCII_ESC) {
      cli->esc_state = ESC_STATE_ESC; /* Abort and start a new sequence. */
      cli->esc_param = 0;
#if CLI_ENABLE_LINE_WRAP
      cli->esc_param_last = 0;
#endif
    } else {
      /* Control byte inside the sequence: abort it and let the caller handle the byte. */
      cli_escape_reset(cli);
      result = CLI_ESC_NONE;
    }
    break;

  case ESC_STATE_SS3:
  case ESC_STATE_CSI_FKEY:
    cli->esc_param = 0;
    if (is_param && cli->esc_state == ESC_STATE_SS3) {
      /* Modifier digits (ESC O 2 P: Shift+F1 on some terminals): ignored, the key follows. */
    } else if (is_final) {
      /* The Linux console's F1-F5 have no editing action. */
      if (dispatch && cli->esc_state == ESC_STATE_SS3) {
        handle_csi(cli, (char)b);
      }
      cli->esc_state = ESC_STATE_NORMAL;
      result = CLI_ESC_KEY;
    } else if (b == ASCII_ESC) {
      cli->esc_state = ESC_STATE_ESC; /* Abort and start a new sequence. */
    } else {
      cli->esc_state = ESC_STATE_NORMAL;
      /* Control bytes are processed normally; a malformed printable byte is dropped (a key
       * was pressed all the same). */
      result = (b >= 0x20 && b < ASCII_DEL) ? CLI_ESC_KEY : CLI_ESC_NONE;
    }
    break;

  default:
    cli->esc_state = ESC_STATE_NORMAL;
    result = CLI_ESC_NONE;
    break;
  }

  return result;
}

/**
 * @brief Return the escape-sequence parser to its initial state, dropping a sequence
 *        received in part.
 *
 * @param[in] cli  Active CLI session.
 */
static void cli_escape_reset(cli_struct_t *cli) {
  cli->esc_state = ESC_STATE_NORMAL;
  cli->esc_param = 0;
#if CLI_ENABLE_LINE_WRAP
  cli->esc_param_last = 0;
#endif
}

/**
 * @brief Esc + key (or Alt + key): B/F word left/right, D delete to the end of the word,
 *        C upper-case the character, L/U lower/upper-case to the end of the word, Q as
 *        Ctrl+V. Sets the parser's next state.
 *
 * @param[in] cli       Active CLI session.
 * @param[in] key       Byte after the ESC; either case.
 * @param[in] dispatch  @c true to act; @c false to only consume (credential input).
 *
 * @return @c true if @p key is one of these keys.
 */
static bool handle_esc_key(cli_struct_t *cli, int key, bool dispatch) {
  int k = (key >= 'A' && key <= 'Z') ? (key - 'A' + 'a') : key;
  bool known = (k == 'b' || k == 'f' || k == 'd' || k == 'c' || k == 'l' || k == 'u' || k == 'q');

  if (known) {
    cli->esc_state = ESC_STATE_NORMAL;
  }

  if (known && dispatch) {
    switch (k) {
    case 'b':
      cli_move_cursor(cli, cli_word_start(cli));
      break;

    case 'f':
      cli_move_cursor(cli, cli_word_end(cli));
      break;

    case 'd':
      cli_delete_range(cli, cli->cursor, cli_word_end(cli));
      break;

    case 'c':
      cli_change_case(cli, (cli->cursor < cli->input_len) ? cli->cursor + 1 : cli->cursor, True);
      break;

    case 'l':
      cli_change_case(cli, cli_word_end(cli), False);
      break;

    case 'u':
      cli_change_case(cli, cli_word_end(cli), True);
      break;

    default: /* 'q' */
      cli->esc_state = ESC_STATE_QUOTE;
      break;
    }
  }

  return known;
}

/**
 * @brief Dispatch a completed CSI (Control Sequence Introducer) final byte.
 *
 * Translates arrow keys, Home, End, and Delete VT sequences into line-editing
 * operations.
 *
 * @param[in] cli    Active CLI session.
 * @param[in] final  The final byte of the CSI sequence.
 */
static void handle_csi(cli_struct_t *cli, char final) {
  switch (final) {
  case 'A':
#if CLI_ENABLE_HISTORY
    cli_history_navigate(cli, CLI_HISTORY_NAV_PREV);
#endif
    break; /* Up    */

  case 'B':
#if CLI_ENABLE_HISTORY
    cli_history_navigate(cli, CLI_HISTORY_NAV_NEXT);
#endif
    break; /* Down  */

  case 'C':
    cli_move_cursor_delta(cli, 1);
    break; /* Right */

  case 'D':
    cli_move_cursor_delta(cli, -1);
    break; /* Left  */

  case 'H':
    cli_move_cursor(cli, 0);
    break; /* Home  */

  case 'F':
    cli_move_cursor_end(cli);
    break; /* End   */

  case '~':
    if (cli->esc_param == 1 || cli->esc_param == 7) {
      cli_move_cursor(cli, 0);
    } else if (cli->esc_param == 3) {
      cli_delete_char(cli);
    } else if (cli->esc_param == 4 || cli->esc_param == 8) {
      cli_move_cursor_end(cli);
    } else {
      /* To silence MISRA */
    }
    break;

  default:
    /* To silence MISRA */
    break;
  }
  cli->esc_state = ESC_STATE_NORMAL;
  cli->esc_param = 0;
}

/*################################### END OF FILE ######################################*/
