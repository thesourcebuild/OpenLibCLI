/**
 * @file otelnet_opt_zmp.h
 * @brief ZMP, the Zenith MUD Protocol (option 93): commands with arguments both ways, beside
 *        the data stream. The MUD community's option, not in the IANA registry.
 *
 * The server offers it (registered with @c OTELNET_POLICY_LOCAL, then
 * otelnet_request_local()) and the client agrees (registered with
 * @c OTELNET_POLICY_REMOTE). Once it is on, on either side, both send: @c otelnet_zmp_send(),
 * and each command received is an @c OTELNET_EV_ZMP event: @c argc strings, the command first
 * ("zmp.ping", "color.define"), each ending in NUL in @c data, where @c otelnet_zmp_arg()
 * finds one. A block that doesn't end in NUL, or whose command is empty, is
 * @c OTELNET_WARN_SB_MALFORMED.
 *
 * ZMP has every implementation answer its zmp package (zmp.ping with zmp.time, zmp.check with
 * zmp.support or zmp.no-support, zmp.ident): the application does, since it knows the time
 * and the packages it supports.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_ZMP_H
#define OTELNET_OPT_ZMP_H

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
extern const otelnet_option_t otelnet_opt_zmp;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Send a command: IAC SB ZMP, each of @p argv and a NUL, IAC SE.
 *
 * @param[in] argv  The command ("zmp.time"), not empty, then its arguments, which may be.
 * @param[in] argc  How many (1 or more).
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR unless ZMP is on, on either side, for no command or
 *         an empty one, a NULL string, or when the send failed.
 */
int8_t otelnet_zmp_send(otelnet_t *t, const char *const *argv, size_t argc);

/**
 * @brief One string of an @c OTELNET_EV_ZMP event: the command (@p index 0) or an argument,
 *        without its NUL, in the event's buffer (valid during the handler call).
 *
 * @return @c true and @p arg set; @c false when @p ev isn't a ZMP event or @p index is past
 *         its @c argc.
 */
bool otelnet_zmp_arg(const otelnet_event_t *ev, size_t index, otelnet_bytes_t *arg);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_ZMP_H */

/*################################### END OF FILE ######################################*/
