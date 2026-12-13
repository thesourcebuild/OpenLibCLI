/**
 * @file otelnet_opt_binary.h
 * @brief The BINARY option: Binary Transmission (RFC 856).
 *
 * Negotiation only. While our side is on, our output isn't NVT-mapped (no CR NUL); while
 * the peer's is on, its input isn't (NUL is data). The core keeps those two flags in step
 * with every state change, the first negotiation included.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_BINARY_H
#define OTELNET_OPT_BINARY_H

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
extern const otelnet_option_t otelnet_opt_binary;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_BINARY_H */

/*################################### END OF FILE ######################################*/
