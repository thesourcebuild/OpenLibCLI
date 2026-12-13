/**
 * @file otelnet_opt_echo.h
 * @brief The ECHO option: Echo (RFC 857).
 *
 * Negotiation only. OpenTelnet never echoes anything itself: the side whose ECHO is on
 * echoes in its application (a server while otelnet_local_enabled(t, OTELNET_OPT_ECHO)).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_ECHO_H
#define OTELNET_OPT_ECHO_H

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
extern const otelnet_option_t otelnet_opt_echo;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_ECHO_H */

/*################################### END OF FILE ######################################*/
