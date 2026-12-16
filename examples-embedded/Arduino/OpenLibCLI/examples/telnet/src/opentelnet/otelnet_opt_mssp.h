/**
 * @file otelnet_opt_mssp.h
 * @brief MSSP, the MUD Server Status Protocol (option 70): a MUD server's status, for the
 *        crawlers of MUD listings. The MUD community's option, not in the IANA registry.
 *
 * - **Our side** (a server): registered with @c OTELNET_POLICY_LOCAL and an
 *   @c otelnet_mssp_t, and offered (otelnet_request_local()). When the peer agrees (DO), the
 *   table goes out at once in one subnegotiation: MSSP_VAR name MSSP_VAL value ... Consecutive
 *   entries with the same name are one variable with several values (an MSSP array). The
 *   table is read when it is sent, so values the server keeps current (PLAYERS, UPTIME) go out
 *   as they are then. An empty table sends nothing.
 * - **The peer's side** (a crawler): registered with @c OTELNET_POLICY_REMOTE, so the
 *   server's WILL is answered with DO. Its table comes as one @c OTELNET_EV_MSSP per value,
 *   the name repeated for each value of an array, numbered by @c index and @c count. A name
 *   with no value of its own is skipped. A block that doesn't start with MSSP_VAR, has an
 *   empty name, or holds no value at all is @c OTELNET_WARN_SB_MALFORMED. The table must fit
 *   the subnegotiation buffer: a busy server's can take a kilobyte or more.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_MSSP_H
#define OTELNET_OPT_MSSP_H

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

/** @brief One entry of our table: a variable and one of its values. Neither holds the bytes
 *         MSSP_VAR or MSSP_VAL (1, 2). */
typedef struct {
  const char *name;  /**< The variable ("NAME", "PLAYERS", "PORT"), not empty. */
  const char *value; /**< One value ("OpenTelnet", "3", "23"). */
} otelnet_mssp_var_t;

/** @brief MSSP state of a server, owned by the caller. */
typedef struct {
  const otelnet_mssp_var_t *vars; /**< The table (kept by pointer, read when it is sent). */
  size_t count;                   /**< Its length. */
} otelnet_mssp_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief The option, for otelnet_use(): an @c otelnet_mssp_t state is needed for our side
 *         (@c OTELNET_POLICY_LOCAL); the peer's side alone may pass NULL. */
extern const otelnet_option_t otelnet_opt_mssp;

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_MSSP_H */

/*################################### END OF FILE ######################################*/
