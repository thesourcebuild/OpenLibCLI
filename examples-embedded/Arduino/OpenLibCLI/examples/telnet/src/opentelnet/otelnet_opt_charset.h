/**
 * @file otelnet_opt_charset.h
 * @brief The CHARSET option (RFC 2066), without translation tables.
 *
 * - **A REQUEST from the peer** (its side on: it sent WILL and received DO) is answered with
 *   ACCEPTED and the first of its character sets that the state lists (case does not
 *   matter), which is then an @c OTELNET_EV_CHARSET event, or with REJECTED. Its offer of a
 *   translation table ("[TTABLE]") is passed over: OpenTelnet never sends one.
 * - **Our REQUEST** (@c otelnet_charset_request(), while our side is on) lists the state's
 *   character sets, most preferred first, separated by ';'. The peer's ACCEPTED is an
 *   @c OTELNET_EV_CHARSET event with the set; its REJECTED, or a translation table, which
 *   gets TTABLE-REJECTED, is one with no text.
 * - **Requests that cross** (RFC 2066): the server rejects the client's, and the client
 *   answers the server's. A bare connection follows the client's rule.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_CHARSET_H
#define OTELNET_OPT_CHARSET_H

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

/** @brief CHARSET state, owned by the caller: fill @c names and @c count before otelnet_use(). */
typedef struct {
  const char *const *names; /**< The character sets we can use, most preferred first (7-bit
                                 printable ASCII, no ';'). */
  size_t count;             /**< Their number. */
  bool requested;           /**< Internal: our REQUEST waits for its answer. */
} otelnet_charset_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use() with an @c otelnet_charset_t state (needed). */
extern const otelnet_option_t otelnet_opt_charset;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer to use one of our character sets (IAC SB CHARSET REQUEST ;a;b IAC SE).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless our CHARSET is on, the state lists a set and
 *         no request of ours is waiting, or on a failed send.
 */
int8_t otelnet_charset_request(otelnet_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_CHARSET_H */

/*################################### END OF FILE ######################################*/
