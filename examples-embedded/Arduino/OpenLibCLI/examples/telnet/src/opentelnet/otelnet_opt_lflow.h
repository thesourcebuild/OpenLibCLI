/**
 * @file otelnet_opt_lflow.h
 * @brief The TOGGLE-FLOW-CONTROL option (RFC 1372).
 *
 * - **The peer's side** (a server, the sender of DO): as soon as the peer's LFLOW turns on,
 *   RESTART-ANY or RESTART-XON goes out, so the restart rule starts in a known state (RFC
 *   1372; RESTART-ANY unless @c otelnet_lflow_set_restart() chose RESTART-XON).
 *   @c otelnet_lflow_send() sends OFF, ON, RESTART-ANY or RESTART-XON at any time.
 * - **Our side** (a client): flow control is on as soon as our LFLOW turns on (RFC 1372),
 *   which an @c OTELNET_EV_LFLOW event with mode ON says; each command received is an
 *   @c OTELNET_EV_LFLOW event. Applying them to the terminal is the application's.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_LFLOW_H
#define OTELNET_OPT_LFLOW_H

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

/** @brief LFLOW state, owned by the caller (optional: without it, RESTART-ANY). */
typedef struct {
  uint8_t restart; /**< @c OTELNET_LFLOW_RESTART_XON, or anything else for RESTART-ANY. */
} otelnet_lflow_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use() with an @c otelnet_lflow_t state or NULL. */
extern const otelnet_option_t otelnet_opt_lflow;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Send a flow control command to the peer, while the peer's LFLOW is on.
 * @param[in] mode  @c OTELNET_LFLOW_OFF, @c _ON, @c _RESTART_ANY or @c _RESTART_XON.
 * @return @c OTELNET_OK; @c OTELNET_ERR for another mode, unless the peer's LFLOW is on, or
 *         on a failed send.
 */
int8_t otelnet_lflow_send(otelnet_t *t, uint8_t mode);

/**
 * @brief Choose the restart rule sent when the peer's LFLOW turns on.
 * @param[in] mode  @c OTELNET_LFLOW_RESTART_ANY or @c OTELNET_LFLOW_RESTART_XON.
 * @return @c OTELNET_OK; @c OTELNET_ERR for another mode, or when LFLOW isn't registered
 *         with a state.
 */
int8_t otelnet_lflow_set_restart(otelnet_t *t, uint8_t mode);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_LFLOW_H */

/*################################### END OF FILE ######################################*/
