/**
 * @file otelnet_opt_sga.h
 * @brief The SGA option: Suppress Go Ahead (RFC 858).
 *
 * Negotiation only. OpenTelnet never sends GA, whatever this option's state, and ignores a
 * GA received.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_SGA_H
#define OTELNET_OPT_SGA_H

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
extern const otelnet_option_t otelnet_opt_sga;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_SGA_H */

/*################################### END OF FILE ######################################*/
