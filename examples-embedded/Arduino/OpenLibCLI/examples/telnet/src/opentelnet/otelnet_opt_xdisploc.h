/**
 * @file otelnet_opt_xdisploc.h
 * @brief The X-DISPLAY-LOCATION option (RFC 1096).
 *
 * - **The peer's side** (the sender of DO): as soon as the peer's XDISPLOC turns on, SEND
 *   goes out; each IS is an @c OTELNET_EV_XDISPLOC event with the display ("host:0.0"). An
 *   IS with no text is @c OTELNET_WARN_SB_MALFORMED. @c otelnet_xdisploc_request() asks
 *   again.
 * - **Our side**: each SEND is answered with IS and the state's display.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_XDISPLOC_H
#define OTELNET_OPT_XDISPLOC_H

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

/** @brief XDISPLOC state, owned by the caller. */
typedef struct {
  const char *display; /**< Our X display, "<host>:<dispnum>[.<screennum>]" (RFC 1096): set,
                            not empty, since an IS without one is malformed. A terminal with
                            no X display doesn't register XDISPLOC for our side. */
} otelnet_xdisploc_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use(): an @c otelnet_xdisploc_t state is needed for our
 *         side (@c OTELNET_POLICY_LOCAL); the peer's side alone may pass NULL. */
extern const otelnet_option_t otelnet_opt_xdisploc;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer for its X display location (IAC SB XDISPLOC SEND IAC SE).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's XDISPLOC is on, or the send failed.
 */
int8_t otelnet_xdisploc_request(otelnet_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_XDISPLOC_H */

/*################################### END OF FILE ######################################*/
