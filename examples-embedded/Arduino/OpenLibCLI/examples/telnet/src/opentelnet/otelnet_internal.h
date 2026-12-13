/**
 * @file otelnet_internal.h
 * @brief What OpenTelnet's option and role modules share with the core. Not for
 *        applications: the API is otelnet_core.h and the option and role headers.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_INTERNAL_H
#define OTELNET_INTERNAL_H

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

/** @defgroup OTelnet_Q RFC 1143 states, kept in otelnet_slot_t::us and ::him
 *  @{
 */
#define OTELNET_Q_NO       0U    /**< Off. */
#define OTELNET_Q_YES      1U    /**< On. */
#define OTELNET_Q_WANTNO   2U    /**< We asked for off and wait for the answer. */
#define OTELNET_Q_WANTYES  3U    /**< We asked for on and wait for the answer. */
#define OTELNET_Q_STATE    0x0FU /**< Mask of the state. */
#define OTELNET_Q_STARTED  0x20U /**< The option's code was last told "on" (its on_change). */
#define OTELNET_Q_REPORTED 0x40U /**< The handler was last told "on". */
#define OTELNET_Q_OPPOSITE 0x80U /**< The queue bit: the opposite was asked meanwhile. */
/** @} */

/** @defgroup OTelnet_SendIs What otelnet_i_send_or_is() found
 *  @{
 */
#define OTELNET_I_SB_NONE 0U /**< Nothing to act on: a warning was raised. */
#define OTELNET_I_SB_SEND 1U /**< A SEND while our side is on: answer it with IS. */
#define OTELNET_I_SB_IS   2U /**< An IS while the peer's side is on: report it. */
/** @} */

/** @brief The most requests one offer may hold (the client's longest has nine: eight WILLs
 *         and DO SGA). */
#define OTELNET_I_OFFER_MAX 16U

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief A message built from several pieces: gathered in the connection's output buffer,
 *         sent each time it fills (@c OTELNET_MSG_BUF bytes) and at the end, then pushed
 *         out with one flush. */
typedef struct {
  otelnet_t *t;  /**< The connection. */
  bool ok;       /**< Every send so far succeeded. */
  bool decoder;  /**< Sent from the decoder (a failure ends the connection). */
} otelnet_msg_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/** @brief The slot of a registered option, or NULL. */
otelnet_slot_t *otelnet_i_find(const otelnet_t *t, uint8_t code);

/** @brief A cleared event of @p type. */
void otelnet_i_event(otelnet_event_t *ev, otelnet_event_type_t type);

/** @brief Give an event to the handler (none once the connection has ended). */
void otelnet_i_emit(otelnet_t *t, const otelnet_event_t *ev);

/** @brief Raise @c OTELNET_EV_WARNING about @p option. */
void otelnet_i_warn(otelnet_t *t, otelnet_warning_t code, uint8_t option);

/** @brief Start a message. @p decoder: sent by the decoder, so a failure ends the connection. */
void otelnet_i_msg_begin(otelnet_msg_t *m, otelnet_t *t, bool decoder);

/** @brief Add bytes to a message as they are. */
void otelnet_i_msg_put(otelnet_msg_t *m, const uint8_t *buf, size_t len);

/** @brief Add bytes to a message with every 0xFF doubled (subnegotiation payload). */
void otelnet_i_msg_put_escaped(otelnet_msg_t *m, const uint8_t *buf, size_t len);

/** @brief Add one byte to a message, 0xFF doubled (a subnegotiation's command, say). */
void otelnet_i_msg_put_byte(otelnet_msg_t *m, uint8_t byte);

/** @brief Start a subnegotiation in a message: IAC SB @p opt (the option escaped). */
void otelnet_i_msg_sb_begin(otelnet_msg_t *m, uint8_t opt);

/** @brief End a subnegotiation and its message: IAC SE, then otelnet_i_msg_end(). */
int8_t otelnet_i_msg_sb_end(otelnet_msg_t *m);

/**
 * @brief Finish a message: one flush. A failure from the decoder ends the connection.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_i_msg_end(otelnet_msg_t *m);

/** @brief Send a short message (one send) and flush it. */
int8_t otelnet_i_send_message(otelnet_t *t, const uint8_t *buf, size_t len, bool decoder);

/** @brief @c on_sb of an option that has no subnegotiation: every block is malformed. */
void otelnet_i_sb_none(otelnet_t *t, void *state, uint8_t *data, size_t len);

/**
 * @brief Send IAC SB @p opt @p cmd @p body IAC SE, IAC doubled, as one flushed message.
 * @param[in] decoder  Sent by the decoder (a failure ends the connection).
 */
int8_t otelnet_i_send_sb(otelnet_t *t, uint8_t opt, uint8_t cmd, const uint8_t *body, size_t len,
                         bool decoder);

/**
 * @brief otelnet_request_local() / _remote() made by an option's code on the receive path:
 *        a failed send ends the connection.
 */
int8_t otelnet_i_request(otelnet_t *t, uint8_t opt, bool local, bool on);

/**
 * @brief Whether our side of @p opt takes a subnegotiation received: on, or, with
 *        otelnet_set_sb_while_asked(), asked for (WANTYES, with no opposite request queued).
 *        Every option's direction rule on the receive path asks this, not
 *        otelnet_local_enabled(), and asks it before reading the side's state.
 *
 * An asked-for side is started for the option's code the first time: its on_change is told
 * "on" before the block is handled, as when the side turns on, so the side's state is set
 * up (TTYPE's place in the list, LINEMODE's characters) and its opening is sent. When the
 * side then turns on, the option's code isn't told again; when it is refused, it is told
 * "off". The Q state, otelnet_local_enabled() and the handler's events don't change.
 */
bool otelnet_i_sb_local(otelnet_t *t, uint8_t opt);

/** @brief The same for the peer's side (in place of otelnet_remote_enabled()). */
bool otelnet_i_sb_remote(otelnet_t *t, uint8_t opt);

/**
 * @brief Sort out a block of a SEND / IS option (TTYPE, TSPEED, XDISPLOC): a SEND alone,
 *        while our side counts as on (otelnet_i_sb_local()), or an IS of at least @p is_min
 *        bytes (its command included), while the peer's side counts as on
 *        (otelnet_i_sb_remote()). Anything else raises its warning (SB_NOT_ON for a side
 *        that is off, SB_MALFORMED otherwise).
 * @return @c OTELNET_I_SB_SEND, @c OTELNET_I_SB_IS, or @c OTELNET_I_SB_NONE.
 */
uint8_t otelnet_i_send_or_is(otelnet_t *t, uint8_t opt, const uint8_t *data, size_t len,
                             size_t is_min);

/** @brief Raise an event whose member is @c text (TTYPE, XDISPLOC, CHARSET). */
void otelnet_i_text_event(otelnet_t *t, otelnet_event_type_t type, const uint8_t *text,
                          size_t len);

/**
 * @brief Send several requests as one message (@p pairs: verb, option, ...; at most
 *        @c OTELNET_I_OFFER_MAX) and mark each pending. Every named side must be off and
 *        registered with a policy allowing it. A failed send leaves every state unchanged.
 */
int8_t otelnet_i_offer(otelnet_t *t, const uint8_t *pairs, size_t count);

/** @brief Whether a STATUS IS may be sent in this decoding call (one per call), marking it. */
bool otelnet_i_status_due(otelnet_t *t);

/** @brief Set the AYT answer (NULL or empty: AYT is an event). */
void otelnet_i_set_ayt_answer(otelnet_t *t, const uint8_t *answer, size_t len);

/** @brief Map EC and EL to data bytes. */
void otelnet_i_map_ec_el(otelnet_t *t, uint8_t ec, uint8_t el);

/** @brief Set the connection's role (@c OTELNET_ROLE_*). */
void otelnet_i_set_role(otelnet_t *t, uint8_t role);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_INTERNAL_H */

/*################################### END OF FILE ######################################*/
