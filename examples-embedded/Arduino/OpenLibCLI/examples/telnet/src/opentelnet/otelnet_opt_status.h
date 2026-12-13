/**
 * @file otelnet_opt_status.h
 * @brief The STATUS option (RFC 859).
 *
 * - **Our side on** (we sent WILL STATUS): a SEND from the peer is answered with IS, built
 *   straight into the send calls with no buffer. It lists WILL x for each option on on our
 *   side and DO x for each option on on the peer's, so an option on on both sides gives
 *   both. Our IS has no SB entries. An option code 240 (SE) is doubled, as RFC 859 asks.
 *   Repeated SENDs in one decoding call get one IS.
 * - **The peer's side on**: @c otelnet_status_request() sends SEND. Every IS received while
 *   the peer's STATUS is on (RFC 859 lets its sender send it unasked) gives one
 *   @c OTELNET_EV_STATUS per entry, numbered by @c index and @c count, after the whole
 *   block has been checked; an empty IS gives one event with @c count 0. An SB entry's
 *   doubled SEs are undone in place.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_STATUS_H
#define OTELNET_OPT_STATUS_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include "otelnet_core.h"

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use() (no state: pass NULL). */
extern const otelnet_option_t otelnet_opt_status;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer for its status (IAC SB STATUS SEND IAC SE).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's STATUS is on, or the send failed.
 */
int8_t otelnet_status_request(otelnet_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_STATUS_H */

/*################################### END OF FILE ######################################*/
