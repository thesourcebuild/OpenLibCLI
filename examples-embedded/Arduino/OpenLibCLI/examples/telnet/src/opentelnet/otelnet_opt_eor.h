/**
 * @file otelnet_opt_eor.h
 * @brief The EOR option: End of Record (RFC 885).
 *
 * Negotiation only. While the peer's side is on, IAC EOR received is an OTELNET_EV_EOR
 * event (otherwise a warning); while ours is on, otelnet_send_command(t, OTELNET_CMD_EOR)
 * sends one.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_EOR_H
#define OTELNET_OPT_EOR_H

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
extern const otelnet_option_t otelnet_opt_eor;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_EOR_H */

/*################################### END OF FILE ######################################*/
