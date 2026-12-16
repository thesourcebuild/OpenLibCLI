/**
 * @file otelnet_core.h
 * @brief The Telnet protocol engine (RFC 854 without Synch, RFC 1143 negotiation): one
 *        connection's decoder, option negotiation, subnegotiation framing and output.
 *
 * OpenTelnet does no I/O itself: a port gives each connection its I/O (@c otelnet_io_t),
 * and the caller gives it all its memory (@c otelnet_mem_t). There is no heap, no
 * recursion, no global or static mutable state, so a program runs as many connections as
 * its memory allows. One connection must not be used from two tasks at once.
 *
 * **Reading.** Decoding is lazy: @c otelnet_available() decodes the received bytes only up
 * to the next data byte, and @c otelnet_read() takes it. @c otelnet_read_into() copies many
 * data bytes, and stops before a control sequence (it handles the ones waiting at the front
 * first). So every event and every automatic reply comes after the data sent before it has
 * been returned to the application (RFC 860 asks this of TIMING-MARK).
 *
 * **Events.** One handler per connection (@c otelnet_set_handler()) gets every event, in
 * stream order, from inside the decoding calls. The handler may write, flush, send
 * commands and subnegotiations, request options, register options and end the connection.
 * It must not call @c otelnet_available(), @c otelnet_read(), @c otelnet_read_into() or
 * @c otelnet_init(): the first three would run the decoder inside itself (recursion), so
 * they return @c OTELNET_ERR there; @c otelnet_init() is covered by this rule only.
 *
 * **Not here:** TCP Urgent and the Synch (DM is a no-op), and GA, which OpenTelnet never
 * sends.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_CORE_H
#define OTELNET_CORE_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "otelnet_opcodes.h"

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief Operation succeeded. */
#define OTELNET_OK (0)

/** @brief Operation failed, is not allowed now, or the connection has ended. */
#define OTELNET_ERR (-1)

/** @defgroup OTelnet_Policy Option policies (given to otelnet_use())
 *  @{
 */
#define OTELNET_POLICY_LOCAL    0x01U /**< We accept the peer's DO: our side may turn on. */
#define OTELNET_POLICY_REMOTE   0x02U /**< We accept the peer's WILL: its side may turn on. */
#define OTELNET_POLICY_ONE_SHOT 0x04U /**< Never on: every DO is answered (TIMING-MARK). */
/** @} */

/** @defgroup OTelnet_Role Connection roles
 *  @{
 */
#define OTELNET_ROLE_NONE   0U /**< A bare connection: client rules where a rule needs a role. */
#define OTELNET_ROLE_SERVER 1U /**< Set by otelnet_server_init(). */
#define OTELNET_ROLE_CLIENT 2U /**< Set by otelnet_client_init(). */
/** @} */

/** @brief The default bound on a subnegotiation that never ends (raised to the buffer size). */
#define OTELNET_SB_GIVE_UP_DEFAULT 1024U

/**
 * @brief The connection's output buffer, in bytes: each message, and each otelnet_write(),
 *        goes to the port's send in pieces of this size, the rest at its end. One message
 *        never nests in another, so one buffer per connection serves them all.
 */
#define OTELNET_MSG_BUF 128U

/**
 * @brief Declare a connection's memory: the receive buffer, the subnegotiation buffer and
 *        the option table, as static arrays, and the @c otelnet_mem_t that names them.
 *
 * @param name     Name of the @c otelnet_mem_t declared.
 * @param rx_n     Receive buffer, in bytes (bytes taken from the port per read).
 * @param sb_n     Subnegotiation buffer, in bytes (the longest block kept, option included).
 * @param slots_n  Option table entries (the most options the connection can register).
 */
#define OTELNET_MEM_STATIC(name, rx_n, sb_n, slots_n)                                          \
  static uint8_t name##_rx[(rx_n)];                                                            \
  static uint8_t name##_sb[(sb_n)];                                                            \
  static otelnet_slot_t name##_slots[(slots_n)];                                               \
  static const otelnet_mem_t name = {name##_rx, (rx_n), name##_sb, (sb_n), name##_slots,     \
                                     (slots_n)}

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief One connection's protocol state (fields are internal). */
typedef struct otelnet_s otelnet_t;

/**
 * @brief A port's I/O for one connection; @c ctx is passed back to each call.
 */
typedef struct {
  /** Opaque port context (a socket, a connection record). */
  void *ctx;
  /** Take up to @p max received bytes without waiting: returns how many (>0), 0 when none
   *  is waiting, or <0 when the connection is gone (closed, reset, failed). */
  int32_t (*recv)(void *ctx, uint8_t *buf, size_t max);
  /** Send all @p len bytes, giving up after the port's send deadline: returns @p len, or
   *  <0 on failure. Called with up to @c OTELNET_MSG_BUF bytes of gathered output at a
   *  time, or with a long stretch of the application's data straight from its buffer. */
  int32_t (*send)(void *ctx, const uint8_t *buf, size_t len);
  /** Push out what @c send queued, for a port that queues (lwIP raw); NULL when @c send
   *  already transmits. Returns 0, or <0 on failure. */
  int32_t (*flush)(void *ctx);
} otelnet_io_t;

/**
 * @brief An option's behaviour: OpenTelnet's own option code (otelnet_opt_*), or an
 *        application's own option, which has no functions.
 *
 * An application's own option is negotiated (RFC 1143), and each of its subnegotiations
 * goes to the handler raw (@c OTELNET_EV_SB) while it is on on either side.
 */
typedef struct {
  uint8_t code;    /**< Option code. */
  uint16_t min_sb; /**< Smallest subnegotiation buffer the option works with, option byte
                        included (every fixed-size message fits). */
  /** Called on the receive path when a side turns on or off; may send. NULL for none. */
  void (*on_change)(otelnet_t *t, void *state, bool local, bool on);
  /** Called with a complete subnegotiation's payload (after the option byte), in
   *  OpenTelnet's subnegotiation buffer, which it may rewrite in place (to remove an
   *  escaping). It applies its RFC's direction rule. NULL: the application's own option
   *  (raw events). */
  void (*on_sb)(otelnet_t *t, void *state, uint8_t *data, size_t len);
  /** The @c OTELNET_POLICY_* sides that need a state: otelnet_use() refuses NULL for them
   *  (0 for an application's own option). */
  uint8_t state_needed;
} otelnet_option_t;

/** @brief One option table entry (fields are internal). */
typedef struct {
  const otelnet_option_t *option; /**< The option. */
  void *state;                    /**< Its state, owned by the caller (may be NULL). */
  uint8_t policy;                 /**< @c OTELNET_POLICY_* bits. */
  uint8_t us;                     /**< RFC 1143 state of our side (and the queue bit). */
  uint8_t him;                    /**< RFC 1143 state of the peer's side. */
} otelnet_slot_t;

/** @brief A connection's memory, all of it the caller's. */
typedef struct {
  uint8_t *rx;           /**< Receive buffer. */
  size_t rx_size;        /**< Its size (1 or more). */
  uint8_t *sb;           /**< Subnegotiation buffer (option byte, then payload). */
  size_t sb_size;        /**< Its size (1 or more; the options' min_sb may need more). */
  otelnet_slot_t *slots; /**< Option table. */
  size_t slot_count;     /**< Its length. */
} otelnet_mem_t;

/** @brief Event types (the member of @c otelnet_event_t that each one fills). */
typedef enum {
  OTELNET_EV_NONE = 0,     /**< Not an event. */
  OTELNET_EV_WINDOW,       /**< NAWS: @c window. */
  OTELNET_EV_TTYPE,        /**< A terminal type: @c text. */
  OTELNET_EV_XDISPLOC,     /**< An X display location: @c text. */
  OTELNET_EV_CHARSET,      /**< The character set agreed: @c text. */
  OTELNET_EV_TSPEED,       /**< Terminal speeds: @c tspeed. */
  OTELNET_EV_ENVIRON,      /**< One environment variable: @c env. */
  OTELNET_EV_COMMAND,      /**< A command: @c command. */
  OTELNET_EV_OPTION,       /**< An option's state settled: @c option. */
  OTELNET_EV_COMPORT,      /**< A COM-PORT request or notification: @c comport. */
  OTELNET_EV_LINEMODE,     /**< A LINEMODE change: @c linemode. */
  OTELNET_EV_LFLOW,        /**< Flow control: @c lflow. */
  OTELNET_EV_EOR,          /**< End of record (no members). */
  OTELNET_EV_TIMING_MARK,  /**< The answer to our DO TIMING-MARK: @c timing_mark. */
  OTELNET_EV_STATUS,       /**< One entry of a STATUS IS: @c status. */
  OTELNET_EV_SB,           /**< A subnegotiation of the application's own option: @c sb. */
  OTELNET_EV_WARNING,      /**< Something dropped: @c warning. */
  OTELNET_EV_MSSP,         /**< One value of a server's MSSP table: @c mssp. */
  OTELNET_EV_GMCP,         /**< A GMCP message: @c gmcp. */
  OTELNET_EV_ZMP           /**< A ZMP command: @c zmp. */
} otelnet_event_type_t;

/** @brief Warning codes (@c OTELNET_EV_WARNING). */
typedef enum {
  OTELNET_WARN_NONE = 0,         /**< Not a warning. */
  OTELNET_WARN_NEGOTIATION,      /**< The peer broke RFC 1143 (DONT answered by WILL...). */
  OTELNET_WARN_SB_TOO_LONG,      /**< A block longer than the buffer, dropped at IAC SE. */
  OTELNET_WARN_SB_GIVEN_UP,      /**< No IAC SE within give_up: the rest taken as data. */
  OTELNET_WARN_SB_CUT,           /**< IAC + command inside SB ended the block. */
  OTELNET_WARN_SB_NOT_ON,        /**< A block for an option not on, or not registered. */
  OTELNET_WARN_SB_MALFORMED,     /**< A payload its RFC doesn't allow. */
  OTELNET_WARN_UNKNOWN_COMMAND,  /**< IAC followed by an unassigned byte (0..235). */
  OTELNET_WARN_OUT_OF_TURN       /**< A command or answer the option's state doesn't allow. */
} otelnet_warning_t;

/** @brief A run of bytes inside OpenTelnet's buffers, valid only during the handler call. */
typedef struct {
  const uint8_t *ptr; /**< First byte (may be NULL when @c len is 0). */
  size_t len;         /**< Number of bytes. */
} otelnet_bytes_t;

/**
 * @brief An event. Only the member named by @c type is filled. A plain struct, not a
 *        union (MISRA C:2012 Rule 19.2), built on the stack for the handler call.
 */
typedef struct {
  otelnet_event_type_t type; /**< What happened. */
  struct {
    uint16_t width;  /**< Columns (0: unknown, RFC 1073). */
    uint16_t height; /**< Rows (0: unknown). */
  } window;          /**< @c OTELNET_EV_WINDOW. */
  otelnet_bytes_t text; /**< @c OTELNET_EV_TTYPE, @c _XDISPLOC, @c _CHARSET. */
  struct {
    uint32_t tx; /**< Transmit speed. */
    uint32_t rx; /**< Receive speed. */
  } tspeed;      /**< @c OTELNET_EV_TSPEED. */
  struct {
    uint8_t option;        /**< @c OTELNET_OPT_NEW_ENVIRON, or the old @c OTELNET_OPT_ENVIRON. */
    uint8_t cmd;           /**< @c OTELNET_SB_IS or @c OTELNET_SB_INFO. */
    uint8_t kind;          /**< @c OTELNET_ENV_VAR or @c OTELNET_ENV_USERVAR. */
    otelnet_bytes_t name;  /**< The variable's name (ESC removed). */
    bool has_value;        /**< false: "undefined" (no VALUE); true: @c value, maybe empty. */
    otelnet_bytes_t value; /**< The value (ESC removed). */
    uint16_t index;        /**< This variable's place in its IS or INFO (0 first). */
    uint16_t count;        /**< Variables in it: 0 for an empty one, which gives one event. */
  } env;                   /**< @c OTELNET_EV_ENVIRON. */
  uint8_t command;         /**< @c OTELNET_EV_COMMAND: an @c OTELNET_CMD_* code. */
  struct {
    uint8_t code; /**< Option code. */
    bool local;   /**< Our side (true) or the peer's (false). */
    bool on;      /**< Its state now. */
    bool refused; /**< Our request for it was refused (rather than turned off). */
  } option;       /**< @c OTELNET_EV_OPTION. */
  struct {
    uint8_t command;      /**< @c OTELNET_CPC_* (the client's code). */
    uint32_t value;       /**< The value. */
    bool query;           /**< A request for the current setting. */
    otelnet_bytes_t text; /**< SIGNATURE's text. */
  } comport;              /**< @c OTELNET_EV_COMPORT. */
  struct {
    uint8_t what;     /**< @c OTELNET_LM_MODE, @c _FORWARDMASK or @c _SLC. */
    uint8_t mode;     /**< MODE: the mode now in effect. */
    bool forward;     /**< FORWARDMASK: a forward mask is in use now. */
    uint8_t function; /**< SLC: the function. */
    uint8_t flags;    /**< SLC: its level and flags now. */
    uint8_t value;    /**< SLC: its character now. */
  } linemode;         /**< @c OTELNET_EV_LINEMODE. */
  struct {
    uint8_t mode; /**< @c OTELNET_LFLOW_*: ON as LFLOW turns on, then each command received. */
  } lflow;        /**< @c OTELNET_EV_LFLOW. */
  struct {
    bool will; /**< WILL: "I have handled everything up to here"; false: WONT. */
  } timing_mark; /**< @c OTELNET_EV_TIMING_MARK. */
  struct {
    uint8_t verb;       /**< @c OTELNET_CMD_WILL, @c _DO or @c _SB. */
    uint8_t option;     /**< Option code. */
    otelnet_bytes_t sb; /**< An SB entry's parameters (SE doubling undone). */
    uint16_t index;     /**< This entry's place in its IS (0 first). */
    uint16_t count;     /**< Entries in it: 0 for an empty IS, which gives one event. */
  } status;             /**< @c OTELNET_EV_STATUS. */
  struct {
    uint8_t option;       /**< Option code. */
    otelnet_bytes_t data; /**< Payload after the option byte. */
  } sb;                   /**< @c OTELNET_EV_SB. */
  struct {
    otelnet_bytes_t name;  /**< The variable. */
    otelnet_bytes_t value; /**< One of its values. */
    uint16_t index;        /**< This value's place in the table (0 first). */
    uint16_t count;        /**< Values in the table. */
  } mssp;                  /**< @c OTELNET_EV_MSSP. */
  struct {
    otelnet_bytes_t package; /**< The package and message ("Core.Hello"). */
    otelnet_bytes_t data;    /**< Its data after the space, JSON; empty when there is none. */
  } gmcp;                    /**< @c OTELNET_EV_GMCP. */
  struct {
    otelnet_bytes_t data; /**< The command and its arguments, each ending in NUL
                               (otelnet_zmp_arg() finds one). */
    uint16_t argc;        /**< How many strings: the command and its arguments. */
  } zmp;                  /**< @c OTELNET_EV_ZMP. */
  struct {
    uint8_t code;    /**< @c otelnet_warning_t. */
    uint8_t option;  /**< The option concerned (0 when @c has_option is false). */
    bool has_option; /**< The warning names an option (BINARY's code is 0 too). */
  } warning;         /**< @c OTELNET_EV_WARNING. */
} otelnet_event_t;

/** @brief The connection's event handler (see the file's description for its rule). */
typedef void (*otelnet_handler_fn)(otelnet_t *t, const otelnet_event_t *ev, void *ctx);

/** @brief One connection's protocol state. Declare one per connection; fields are internal. */
struct otelnet_s {
  otelnet_io_t io;            /**< The port's I/O. */
  otelnet_mem_t mem;          /**< The caller's memory. */
  size_t slots_used;          /**< Options registered. */
  size_t rx_len;              /**< Bytes in the receive buffer. */
  size_t rx_pos;              /**< Next raw byte to decode. */
  int16_t data;               /**< Data byte found by otelnet_available(), or -1. */
  uint8_t state;              /**< Parser state. */
  uint8_t verb;               /**< WILL / WONT / DO / DONT awaiting its option. */
  size_t sb_len;              /**< Bytes kept in the subnegotiation buffer. */
  size_t sb_count;            /**< Bytes counted towards give_up (option and payload). */
  bool sb_overflow;           /**< The block didn't fit the buffer. */
  size_t give_up;             /**< The bound on a block that never ends. */
  bool received;              /**< recv was called in the current decoding call. */
  bool ayt_done;              /**< AYT was answered in the current decoding call. */
  bool status_done;           /**< STATUS IS was sent in the current decoding call. */
  bool bin_tx;                /**< Our BINARY is on: output is not NVT-mapped. */
  bool bin_rx;                /**< The peer's BINARY is on: input is not NVT-mapped. */
  const uint8_t *ayt;         /**< The AYT answer, or NULL (AYT is an event). */
  size_t ayt_len;             /**< Its length. */
  bool ec_el_mapped;          /**< EC and EL become data bytes. */
  uint8_t ec_byte;            /**< EC's byte. */
  uint8_t el_byte;            /**< EL's byte. */
  uint8_t role;               /**< @c OTELNET_ROLE_*. */
  uint16_t tm_outstanding;    /**< Our DO TIMING-MARKs not yet answered. */
  otelnet_handler_fn handler; /**< Event handler, or NULL. */
  void *handler_ctx;          /**< Its context. */
  bool in_handler;            /**< The handler is running. */
  bool ended;                 /**< otelnet_end() was called, or the connection is gone. */
  bool sb_while_asked;        /**< otelnet_set_sb_while_asked(): BSD's subnegotiation rule. */
  bool text_input;            /**< otelnet_set_text_input(): each end of line read as LF. */
  bool after_cr;              /**< Text input: the last data byte was a CR (read as LF). */
  size_t tx_len;              /**< Output bytes gathered in tx (0 between calls). */
  uint8_t tx[OTELNET_MSG_BUF]; /**< The output being gathered for one send. */
};

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Start a connection from a clean state: the decoder, an empty option table, no
 *        handler, no AYT answer, EC/EL unmapped, no TIMING-MARK outstanding.
 *
 * @param[out] t    The connection.
 * @param[in]  io   The port's I/O (@c recv and @c send required); copied.
 * @param[in]  mem  The caller's memory; copied (the buffers stay the caller's).
 *
 * @return @c OTELNET_OK, or @c OTELNET_ERR for a missing argument, function or buffer.
 */
int8_t otelnet_init(otelnet_t *t, const otelnet_io_t *io, const otelnet_mem_t *mem);

/**
 * @brief Register an option with the policy this connection gives it.
 *
 * @param[in,out] t       The connection.
 * @param[in]     option  The option (kept by pointer: it must outlive the connection).
 * @param[in]     state   Its state (kept by pointer), or NULL.
 * @param[in]     policy  @c OTELNET_POLICY_* bits.
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR when the table is full, the option is already
 *         registered, the subnegotiation buffer is smaller than its @c min_sb, or
 *         @p state is NULL for a side that needs one (@c state_needed).
 */
int8_t otelnet_use(otelnet_t *t, const otelnet_option_t *option, void *state, uint8_t policy);

/**
 * @brief Set the connection's event handler (NULL: no events). From inside the handler it
 *        takes effect from the next event.
 */
void otelnet_set_handler(otelnet_t *t, otelnet_handler_fn fn, void *ctx);

/**
 * @brief Decode received bytes up to the next data byte, raising the events and sending the
 *        replies of the control sequences before it.
 *
 * @return 1 when a data byte is ready for @c otelnet_read(), 0 when none is (it does not
 *         wait), or @c OTELNET_ERR when the connection has ended or is gone, or from
 *         inside the handler.
 */
int32_t otelnet_available(otelnet_t *t);

/**
 * @brief Take the data byte @c otelnet_available() found (decodes nothing).
 *
 * @return The byte (0..255), or @c OTELNET_ERR when none is waiting, or from inside the
 *         handler.
 */
int32_t otelnet_read(otelnet_t *t);

/**
 * @brief Copy up to @p n data bytes into @p buf: first the control sequences waiting at the
 *        front are handled (events, replies), then data is copied up to the next control
 *        sequence, which is left for the next call.
 *
 * @return The number of bytes copied (0 when none is waiting), or @c OTELNET_ERR when the
 *         connection has ended or is gone, or from inside the handler.
 */
int32_t otelnet_read_into(otelnet_t *t, uint8_t *buf, size_t n);

/**
 * @brief Send data: 0xFF is doubled, and while our BINARY is off a CR that no LF follows
 *        within this write goes out as CR NUL (RFC 854). Never flushes.
 *
 * The output is gathered in the connection's buffer (@c OTELNET_MSG_BUF bytes) and sent each
 * time it fills, so escapes don't cut it into tiny sends. A stretch of @c OTELNET_MSG_BUF
 * bytes or more with nothing to escape isn't copied into the buffer: it is sent straight
 * from @p buf in one send, so a long write stays one send instead of many buffer-sized ones.
 *
 * @return @p len, or @c OTELNET_ERR.
 */
int32_t otelnet_write(otelnet_t *t, const uint8_t *buf, size_t len);

/**
 * @brief Send text: as @c otelnet_write(), and a LF that no CR comes before within this
 *        write goes out as CR LF, the Telnet end of line, so a C string's newline starts a
 *        new line on the peer's terminal. Never flushes.
 *
 * The LF is turned into CR LF whether our BINARY is on or off: a terminal needs both to start
 * a new line either way. A CR LF already in @p buf stays as it is. Raw bytes, with no LF
 * turned into anything, go through @c otelnet_write().
 *
 * @return @p len, or @c OTELNET_ERR.
 */
int32_t otelnet_write_text(otelnet_t *t, const uint8_t *buf, size_t len);

/** @brief Push out the port's queued output. @return @c OTELNET_OK or @c OTELNET_ERR. */
int8_t otelnet_flush(otelnet_t *t);

/**
 * @brief Send a command: NOP, BRK, IP, AO, AYT, EC, EL, EOF, SUSP, ABORT, and EOR while our
 *        END-OF-RECORD is on. One send and a flush.
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR for any other command (GA is never sent, DM has no
 *         Synch, SE..DONT and IAC have their own functions) or a failed send.
 */
int8_t otelnet_send_command(otelnet_t *t, uint8_t cmd);

/**
 * @brief Send IAC SB @p option @p data IAC SE, with IAC doubled. One flush at the end.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_send_sb(otelnet_t *t, uint8_t option, const uint8_t *data, size_t len);

/**
 * @brief Whether the next decoding call can make progress: a data byte is waiting, or raw
 *        bytes not yet decoded. A loop that skips waiting while this is true never spins.
 */
bool otelnet_pending(const otelnet_t *t);

/**
 * @brief End the connection: the decoder stops after the element it is on, raises no more
 *        events, and every later call returns @c OTELNET_ERR until @c otelnet_init(). Only
 *        sets state, so it is safe inside the handler. The ports' close functions call it.
 */
void otelnet_end(otelnet_t *t);

/**
 * @brief Ask for our side of a registered option to be on or off (RFC 1143). Never calls
 *        an option's functions. A failed send leaves the state unchanged.
 * @return @c OTELNET_OK; @c OTELNET_ERR for an unregistered or one-shot option, or a failed send.
 */
int8_t otelnet_request_local(otelnet_t *t, uint8_t opt, bool on);

/** @brief The same for the peer's side (DO / DONT). */
int8_t otelnet_request_remote(otelnet_t *t, uint8_t opt, bool on);

/** @brief Whether our side of @p opt is on. */
bool otelnet_local_enabled(const otelnet_t *t, uint8_t opt);

/** @brief Whether the peer's side of @p opt is on. */
bool otelnet_remote_enabled(const otelnet_t *t, uint8_t opt);

/**
 * @brief Send DO TIMING-MARK ("tell me when you've caught up"); the answer is an
 *        @c OTELNET_EV_TIMING_MARK event.
 * @return @c OTELNET_OK; @c OTELNET_ERR when TIMING-MARK isn't registered or the send failed.
 */
int8_t otelnet_send_timing_mark(otelnet_t *t);

/**
 * @brief Bound a subnegotiation that never ends: past @p n bytes (option and payload, an
 *        escaped 0xFF counting once) the byte that crosses it is swallowed, the block is
 *        given up, and the rest is data. A value below the buffer size is raised to it.
 */
void otelnet_set_sb_give_up(otelnet_t *t, size_t n);

/**
 * @brief Choose how a subnegotiation is taken for an option side we have asked for but the
 *        peer hasn't agreed to yet (our WILL or DO sent, its DO or WILL not received).
 *
 * Off (the default, on every connection and in both roles): only a side that is on counts,
 * as RFC 854 and RFC 1143 have it; the block is ignored with @c OTELNET_WARN_SB_NOT_ON.
 *
 * On: a side we asked to turn on, whose answer is awaited and which we haven't asked to turn
 * off meanwhile, counts as on for the option's direction rule, so the block is taken (a SEND
 * answered, an IS raised), as BSD's telnet client does (its suboption() checks the state it
 * wants, not the one agreed). For a peer that sends its SEND without ever answering an
 * offered WILL with DO (telnetlib3's server). The negotiation state
 * is not changed: the side stays waiting until the peer's DO or WILL comes,
 * otelnet_local_enabled() / otelnet_remote_enabled() still say off, and no
 * @c OTELNET_EV_OPTION is raised. Requests the application makes (a SEND of ours, ...) still
 * need the side on.
 */
void otelnet_set_sb_while_asked(otelnet_t *t, bool on);

/**
 * @brief Choose how the peer's data is read: as bytes (off, the default), or as text read in
 *        lines (on).
 *
 * Off: each data byte as it comes. While the peer's BINARY is off CR LF stays CR LF, and CR
 * NUL is read as CR (NUL is a no-operation in RFC 854).
 *
 * On: each end of line is read as one LF, a C string's newline, at once, whatever the peer
 * sends for it: CR LF or CR NUL (RFC 854), or a CR or a LF alone (clients with BINARY on, and
 * clients that break the rule). A CR is read as LF when it comes, and the LF right after it,
 * the rest of a CR LF, is dropped. NUL is dropped: text has none, and in CR NUL it only marks
 * the CR as a CR alone. A line ends in one byte, and nothing waits for the byte after a CR,
 * so a client's Enter is seen when it comes.
 *
 * It applies with the peer's BINARY on too: BINARY makes the stream 8-bit clean, and text in
 * it still ends its lines so. Leave it off for data that isn't text (a COM-PORT bridge, a
 * file), and in a client that shows the server's output on a terminal, which needs a CR LF
 * and a CR alone as they are.
 */
void otelnet_set_text_input(otelnet_t *t, bool on);

/** @brief A warning code's name ("SB_TOO_LONG", ...), or @c OTELNET_UNASSIGNED. */
const char *otelnet_warning_name(uint8_t code);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_CORE_H */

/*################################### END OF FILE ######################################*/
