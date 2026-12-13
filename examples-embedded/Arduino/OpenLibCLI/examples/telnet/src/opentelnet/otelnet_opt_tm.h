/**
 * @file otelnet_opt_tm.h
 * @brief The TM option: Timing Mark (RFC 860).
 *
 * A question, not a mode: registered with OTELNET_POLICY_ONE_SHOT, every DO TIMING-MARK
 * is answered WILL, after the data before it has been returned; otelnet_send_timing_mark()
 * asks the peer, whose answer is an OTELNET_EV_TIMING_MARK event.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_TM_H
#define OTELNET_OPT_TM_H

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
extern const otelnet_option_t otelnet_opt_tm;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_TM_H */

/*################################### END OF FILE ######################################*/
