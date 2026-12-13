/**
 * @file otelnet_opt_tspeed.h
 * @brief The TERMINAL-SPEED option (RFC 1079).
 *
 * - **The peer's side** (the sender of DO): as soon as the peer's TSPEED turns on, SEND goes
 *   out; each IS is an @c OTELNET_EV_TSPEED event with the two speeds. The IS must be
 *   "tx,rx": decimal digits with no leading zeros (RFC 1079), each at most 4294967295;
 *   anything else is @c OTELNET_WARN_SB_MALFORMED. @c otelnet_tspeed_request() asks again.
 * - **Our side**: each SEND is answered with IS "tx,rx" from the state.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_TSPEED_H
#define OTELNET_OPT_TSPEED_H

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

/** @brief TSPEED state, owned by the caller: our speeds, in bits per second. */
typedef struct {
  uint32_t tx; /**< Transmit speed. */
  uint32_t rx; /**< Receive speed. */
} otelnet_tspeed_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use(): an @c otelnet_tspeed_t state is needed for our
 *         side (@c OTELNET_POLICY_LOCAL); the peer's side alone may pass NULL. */
extern const otelnet_option_t otelnet_opt_tspeed;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer for its terminal speed (IAC SB TSPEED SEND IAC SE).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's TSPEED is on, or the send failed.
 */
int8_t otelnet_tspeed_request(otelnet_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_TSPEED_H */

/*################################### END OF FILE ######################################*/
