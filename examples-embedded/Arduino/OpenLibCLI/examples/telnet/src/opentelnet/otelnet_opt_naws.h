/**
 * @file otelnet_opt_naws.h
 * @brief The NAWS option: Negotiate About Window Size (RFC 1073).
 *
 * - **The peer's side** (a server): each report while the peer's NAWS is on is an
 *   @c OTELNET_EV_WINDOW event with the width and height. A payload of 4 or more bytes
 *   uses its first 4; a shorter one is malformed.
 * - **Our side** (a client): @c otelnet_naws_set_window() keeps the size, and it is sent as
 *   soon as our NAWS turns on (RFC 1073's example), then on each change.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_NAWS_H
#define OTELNET_OPT_NAWS_H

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

/** @brief NAWS state (the size our side reports), owned by the caller. */
typedef struct {
  uint16_t width;  /**< Columns to report. */
  uint16_t height; /**< Rows to report. */
  bool have_size;  /**< A size has been set. */
} otelnet_naws_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use() with an @c otelnet_naws_t as its state (needed for
 *         our side, @c OTELNET_POLICY_LOCAL; the peer's side alone may pass NULL). */
extern const otelnet_option_t otelnet_opt_naws;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Set the window size our side reports, and send it now if our NAWS is on.
 * @return @c OTELNET_OK; @c OTELNET_ERR when NAWS isn't registered or the send failed.
 */
int8_t otelnet_naws_set_window(otelnet_t *t, uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_NAWS_H */

/*################################### END OF FILE ######################################*/
