/**
 * @file otelnet_opt_linemode.h
 * @brief The LINEMODE option (RFC 1184): line editing and signals on the client side.
 *
 * The side that sends DO LINEMODE is the server and the side that sends WILL is the client
 * (RFC 1184, 5.7), so a server registers LINEMODE for the peer's side
 * (@c OTELNET_POLICY_REMOTE) and a client for its own (@c OTELNET_POLICY_LOCAL). As
 * RFC 1184 asks, TOGGLE-FLOW-CONTROL is requested with it, when it is registered.
 *
 * - **MODE.** The server asks for a mode (@c otelnet_linemode_set_mode(), or the state's
 *   @c mode as LINEMODE turns on) and switches when the client acknowledges it. The client
 *   takes a new mode and acknowledges it, keeping EDIT and TRAPSIG as asked and dropping
 *   bits it doesn't know; it ignores acknowledgements (RFC 1184, 2.2). A client's own
 *   request is acknowledged by the server. Each change is an @c OTELNET_EV_LINEMODE event
 *   (MODE).
 * - **SLC, the special characters.** As LINEMODE turns on, the client sends all its
 *   characters, NOSUPPORT ones included, or asks for the server's when it has none of its own
 *   ("0 DEFAULT 0"). The server starts each function it has a character for at NOSUPPORT
 *   (RFC 1184, 3) until the client asks for it or sets it. Each side answers the other's by
 *   RFC 1184's rules (5.5, 5.9): it agrees, or offers its own value at a lower level; an
 *   acknowledgement is never answered, so nothing loops, and the client takes every one, so
 *   a change both sides make at once settles on the client's (5.5, rule 2). A function the
 *   application marks DEFAULT, or every function when @c slc is NULL, agrees to the other
 *   side's character, and a server answers an import with "DEFAULT" for it: RFC 1184's way
 *   for a server without that editing function (2.4, 5.5). NOSUPPORT refuses the function.
 *   SYNCH and AO are always NOSUPPORT, since OpenTelnet has no Synch. Each change is an event
 *   (SLC), after the answer has gone out.
 * - **FORWARDMASK.** The server sends one (@c otelnet_linemode_forwardmask()); the client
 *   agrees and keeps it; @c otelnet_linemode_forwards() tells when to send buffered input.
 *   Each change is an event (FORWARDMASK).
 * - **Signals.** With TRAPSIG, @c otelnet_linemode_trap() maps the client's characters for
 *   IP, BRK, AYT, ABORT, EOF and SUSP to their commands (RFC 1184, 2.2).
 *
 * The line editor itself is the application's.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_LINEMODE_H
#define OTELNET_OPT_LINEMODE_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include "otelnet_core.h"

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief The MODE bits OpenTelnet knows: EDIT, TRAPSIG, SOFT_TAB and LIT_ECHO. */
#define OTELNET_LM_MODE_KNOWN                                                                  \
  (OTELNET_LM_MODE_EDIT | OTELNET_LM_MODE_TRAPSIG | OTELNET_LM_MODE_SOFT_TAB |                 \
   OTELNET_LM_MODE_LIT_ECHO)

/** @brief Bytes in a FORWARDMASK (one bit per character, 0..255). */
#define OTELNET_LM_FORWARDMASK_SIZE 32U

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief One special character. */
typedef struct {
  uint8_t flags; /**< Its level (@c OTELNET_SLC_NOSUPPORT .. @c _DEFAULT) and
                      @c OTELNET_SLC_FLUSHIN / @c _FLUSHOUT. */
  uint8_t value; /**< The character. */
} otelnet_slc_t;

/** @brief LINEMODE state, owned by the caller: fill @c mode and @c slc before otelnet_use(). */
typedef struct {
  uint8_t mode;             /**< Server: the mode asked for as LINEMODE turns on. */
  const otelnet_slc_t *slc; /**< Our characters, @c OTELNET_SLC_COUNT entries (function 1
                                 first), or NULL: none of our own. */
  uint8_t current;          /**< Internal: the mode in effect. */
  bool forward;             /**< Internal: a forward mask is in use. */
  uint8_t forwardmask[OTELNET_LM_FORWARDMASK_SIZE]; /**< Internal: the client's mask. */
  otelnet_slc_t table[OTELNET_SLC_COUNT];           /**< Internal: the characters in effect. */
} otelnet_linemode_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use() with an @c otelnet_linemode_t state (needed). */
extern const otelnet_option_t otelnet_opt_linemode;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask for a mode: the server asks the client (and keeps it for when LINEMODE turns
 *        on); the client asks the server, and switches at once (RFC 1184, 2.2).
 * @param[in] mode  @c OTELNET_LM_MODE_KNOWN bits.
 * @return @c OTELNET_OK; @c OTELNET_ERR for other bits, when LINEMODE isn't registered, or
 *         on a failed send.
 */
int8_t otelnet_linemode_set_mode(otelnet_t *t, uint8_t mode);

/** @brief The mode in effect (0 while LINEMODE is off). */
uint8_t otelnet_linemode_mode(const otelnet_t *t);

/**
 * @brief Set one of our special characters and tell the peer, while LINEMODE is on.
 * @return @c OTELNET_OK; @c OTELNET_ERR for a function outside 1..30, the ACK flag, SYNCH or
 *         AO above NOSUPPORT, while LINEMODE is off, or on a failed send.
 */
int8_t otelnet_linemode_set_slc(otelnet_t *t, uint8_t function, uint8_t flags, uint8_t value);

/**
 * @brief A special character in effect.
 * @return @c OTELNET_OK; @c OTELNET_ERR for a function outside 1..30 or while LINEMODE is off.
 */
int8_t otelnet_linemode_get_slc(const otelnet_t *t, uint8_t function, uint8_t *flags,
                                uint8_t *value);

/**
 * @brief Client: ask for the server's characters, its defaults ("0 DEFAULT 0") or those in
 *        effect ("0 VALUE 0").
 * @return @c OTELNET_OK; @c OTELNET_ERR unless our LINEMODE is on, or on a failed send.
 */
int8_t otelnet_linemode_import(otelnet_t *t, bool defaults);

/**
 * @brief Server: send a forward mask of @p len bytes (1..32: DO FORWARDMASK), or stop the
 *        client using one (0: DONT FORWARDMASK).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's LINEMODE is on, for @p len above
 *         32, or on a failed send.
 */
int8_t otelnet_linemode_forwardmask(otelnet_t *t, const uint8_t *mask, size_t len);

/**
 * @brief Client: whether @p ch should send the buffered input now: it is in the forward mask
 *        (only 0..127 while our BINARY is off) or is the FORW1 or FORW2 character. A line end
 *        or a signal sends it too; that is the line editor's.
 */
bool otelnet_linemode_forwards(const otelnet_t *t, uint8_t ch);

/**
 * @brief Client with TRAPSIG: the command for @p key when it is the character of IP, BRK,
 *        AYT, ABORT, EOF or SUSP.
 * @param[out] flags  That character's flags (FLUSHIN, FLUSHOUT), or NULL.
 * @return @c OTELNET_CMD_IP, ..., or 0 when @p key is not trapped.
 */
uint8_t otelnet_linemode_trap(const otelnet_t *t, uint8_t key, uint8_t *flags);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_LINEMODE_H */

/*################################### END OF FILE ######################################*/
