/**
 * @file otelnet_opt_binary.c
 * @brief The BINARY option (see otelnet_opt_binary.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

#include "otelnet_internal.h"
#include "otelnet_opt_binary.h"

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* It has no subnegotiation: every block is malformed. */
const otelnet_option_t otelnet_opt_binary = {OTELNET_OPT_BINARY, 1U, NULL, otelnet_i_sb_none,
                                             0U};

/*################################### END OF FILE ######################################*/
