/**
 * @file otelnet_opt_comport.h
 * @brief The COM-PORT-OPTION (RFC 2217): a serial port controlled over Telnet.
 *
 * The client controls the port and sends WILL; the access server, which has the port, sends
 * DO (RFC 2217, section 1). So the client registers COM-PORT for its own side
 * (@c OTELNET_POLICY_LOCAL), and the access server for the peer's (@c OTELNET_POLICY_REMOTE).
 *
 * - **COM-PORT needs BINARY.** Without it the NVT rules drop every NUL and add one after a
 *   CR, so serial data would change. Register BINARY for both sides too: as soon as
 *   COM-PORT turns on, both directions are requested. Until BINARY is on in a direction,
 *   hold that direction's serial data back.
 * - **The access server** gets each of the client's commands as an @c OTELNET_EV_COMPORT
 *   event, applies it to its port, and answers with @c otelnet_comport_confirm() and the
 *   port's real setting (RFC 2217: the answer says what is in use). A value 0 of
 *   SET-BAUDRATE, -DATASIZE, -PARITY, -STOPSIZE and SET-CONTROL's request values ask for
 *   the current setting (@c query). A value outside the RFC's range is passed as a query of
 *   value 0, with @c OTELNET_WARN_SB_MALFORMED, so a port is never set to an undefined size,
 *   parity or stop size; a PURGE-DATA value other than 1..3 is dropped with that warning.
 *   @c otelnet_comport_notify() reports line and modem state changes through the client's
 *   masks (RFC 2217: line state 0 and modem state 255 at first).
 * - **The client** sends commands with @c otelnet_comport_send(); each answer and
 *   notification is an @c OTELNET_EV_COMPORT event with the client's command code.
 * - **Both**: @c otelnet_comport_flow() suspends or resumes the peer's sending;
 *   @c otelnet_comport_signature() sends a signature, or with no text asks for the peer's.
 *   SIGNATURE uses the codes 0 (client) and 100 (server), as pyserial does: RFC 2217's table
 *   gives "text" for it.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_COMPORT_H
#define OTELNET_OPT_COMPORT_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include "otelnet_core.h"

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief COM-PORT state of an access server (internal fields). */
typedef struct {
  uint8_t linestate_mask;  /**< The client's NOTIFY-LINESTATE mask, as confirmed. */
  uint8_t modemstate_mask; /**< The client's NOTIFY-MODEMSTATE mask, as confirmed. */
} otelnet_comport_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use(): an @c otelnet_comport_t state is needed for the
 *         access server (@c OTELNET_POLICY_REMOTE); a client may pass NULL. */
extern const otelnet_option_t otelnet_opt_comport;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Client: send a command, while our COM-PORT is on.
 *
 * @param[in] command  @c OTELNET_CPC_SET_BAUDRATE (4-byte value), @c _SET_DATASIZE,
 *                     @c _SET_PARITY, @c _SET_STOPSIZE, @c _SET_CONTROL,
 *                     @c _SET_LINESTATE_MASK, @c _SET_MODEMSTATE_MASK or @c _PURGE_DATA
 *                     (1-byte value).
 * @param[in] value    The value; 0 asks for the current setting of the SET commands.
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR for another command, a 1-byte value above 255,
 *         unless our COM-PORT is on, or on a failed send.
 */
int8_t otelnet_comport_send(otelnet_t *t, uint8_t command, uint32_t value);

/**
 * @brief Access server: answer a client's command with the setting now in use (command +
 *        100). Confirming SET-LINESTATE-MASK or SET-MODEMSTATE-MASK makes it the mask
 *        @c otelnet_comport_notify() applies.
 * @return @c OTELNET_OK; @c OTELNET_ERR for a command @c otelnet_comport_send() can't send,
 *         unless the peer's COM-PORT is on, or on a failed send.
 */
int8_t otelnet_comport_confirm(otelnet_t *t, uint8_t command, uint32_t value);

/**
 * @brief Access server: report a line state (@c OTELNET_CPC_NOTIFY_LINESTATE) or a modem
 *        state (@c OTELNET_CPC_NOTIFY_MODEMSTATE). Only the bits in the client's mask go
 *        out, and nothing when none is left.
 * @return @c OTELNET_OK; @c OTELNET_ERR for another command, unless the peer's COM-PORT is
 *         on, or on a failed send.
 */
int8_t otelnet_comport_notify(otelnet_t *t, uint8_t command, uint8_t state);

/**
 * @brief Ask the peer to suspend (true) or resume (false) sending data and commands
 *        (FLOWCONTROL-SUSPEND / -RESUME), as the client or the access server.
 * @return @c OTELNET_OK; @c OTELNET_ERR while COM-PORT is off, or on a failed send.
 */
int8_t otelnet_comport_flow(otelnet_t *t, bool suspend);

/**
 * @brief Send our signature, or with @p len 0 ask for the peer's, as the client or the
 *        access server.
 * @return @c OTELNET_OK; @c OTELNET_ERR while COM-PORT is off, or on a failed send.
 */
int8_t otelnet_comport_signature(otelnet_t *t, const uint8_t *text, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_COMPORT_H */

/*################################### END OF FILE ######################################*/
