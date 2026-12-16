/**
 * @file otelnet_opt_gmcp.h
 * @brief GMCP, the Generic MUD Communication Protocol (option 201): messages
 *        "Package.Message <data>" both ways, beside the data stream, the data JSON. The MUD
 *        community's option, not in the IANA registry.
 *
 * The server offers it (registered with @c OTELNET_POLICY_LOCAL, then
 * otelnet_request_local()) and the client agrees (registered with
 * @c OTELNET_POLICY_REMOTE). Once it is on, on either side, both send: @c otelnet_gmcp_send(),
 * and each message received is an @c OTELNET_EV_GMCP event with its package and message
 * ("Core.Hello", which GMCP compares without regard to case) and the data after the space,
 * which may be empty. OpenTelnet doesn't read the JSON. A block that is empty, or starts with
 * a space, is @c OTELNET_WARN_SB_MALFORMED. A message must fit the subnegotiation buffer: a
 * room's or a character's can take kilobytes.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_GMCP_H
#define OTELNET_OPT_GMCP_H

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

/** @brief The option, for otelnet_use() (no state). */
extern const otelnet_option_t otelnet_opt_gmcp;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Send a message: IAC SB GMCP @p package, then a space and @p data when there is
 *        data, IAC SE.
 *
 * @param[in] package  The package and message ("Core.Hello", "Char.Vitals"): not empty, no
 *                     space.
 * @param[in] data     Its data, JSON (OpenTelnet sends it as it is), or NULL when @p len is 0.
 * @param[in] len      Its length; 0 for a message without data.
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR unless GMCP is on, on either side, for a package that
 *         is empty or holds a space, or when the send failed.
 */
int8_t otelnet_gmcp_send(otelnet_t *t, const char *package, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_GMCP_H */

/*################################### END OF FILE ######################################*/
