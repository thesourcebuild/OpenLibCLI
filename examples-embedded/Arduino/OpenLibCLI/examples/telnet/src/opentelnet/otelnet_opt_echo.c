/**
 * @file otelnet_opt_echo.c
 * @brief The ECHO option (see otelnet_opt_echo.h).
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
#include "otelnet_opt_echo.h"

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* It has no subnegotiation: every block is malformed. */
const otelnet_option_t otelnet_opt_echo = {OTELNET_OPT_ECHO, 1U, NULL, otelnet_i_sb_none,
                                           0U};

/*################################### END OF FILE ######################################*/
