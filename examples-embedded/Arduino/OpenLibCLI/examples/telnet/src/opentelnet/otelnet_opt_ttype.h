/**
 * @file otelnet_opt_ttype.h
 * @brief The TERMINAL-TYPE option (RFC 1091).
 *
 * - **The peer's side** (a server, the sender of DO): as soon as the peer's TTYPE turns on,
 *   SEND goes out; each IS is an @c OTELNET_EV_TTYPE event with the name. Nothing is
 *   stored. @c otelnet_ttype_request() asks for the next name; the peer has given all its
 *   names when the same one comes twice in a row (RFC 1091), and the next request starts
 *   its list again from the top.
 * - **Our side** (a client): each SEND is answered with the next name of the list, in order;
 *   at its end the last name goes once more, and the next SEND starts again from the top
 *   (RFC 1091). The list starts from the top each time our TTYPE turns on. An empty list
 *   answers "UNKNOWN" (RFC 1091, section 6).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_TTYPE_H
#define OTELNET_OPT_TTYPE_H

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

/** @brief TTYPE state, owned by the caller: fill @c names and @c count before otelnet_use(). */
typedef struct {
  const char *const *names; /**< Our terminal types, most specific first (RFC 1091: NVT ASCII,
                                 at most 40 characters each). */
  size_t count;             /**< Their number (0: "UNKNOWN"). */
  size_t next;              /**< Internal: the next one to send. */
} otelnet_ttype_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use(): an @c otelnet_ttype_t state is needed for our side
 *         (@c OTELNET_POLICY_LOCAL); the peer's side alone may pass NULL. */
extern const otelnet_option_t otelnet_opt_ttype;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer for its (next) terminal type (IAC SB TTYPE SEND IAC SE).
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's TTYPE is on, or the send failed.
 */
int8_t otelnet_ttype_request(otelnet_t *t);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_TTYPE_H */

/*################################### END OF FILE ######################################*/
