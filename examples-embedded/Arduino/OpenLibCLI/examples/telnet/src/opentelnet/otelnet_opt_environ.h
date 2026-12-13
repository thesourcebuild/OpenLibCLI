/**
 * @file otelnet_opt_environ.h
 * @brief The NEW-ENVIRON option (RFC 1572), and the old ENVIRON option (RFC 1408) it
 *        replaced, with RFC 1571's rules for peers that swap VAR and VALUE.
 *
 * Both options share this code; @c opt names which one a call is for. Each needs a state of
 * its own (the two may share @c vars): an IS sent for one doesn't open INFO for the other,
 * and RFC 1571's swapped VAR and VALUE are the old ENVIRON's alone.
 *
 * - **The peer's side** (a server, the sender of DO): as soon as the peer's side turns on,
 *   SEND goes out asking for everything (no list; the old ENVIRON only while the peer's
 *   NEW-ENVIRON is off, as BSD telnetd does). @c otelnet_environ_request() asks for named
 *   variables, all VARs or all USERVARs. Each IS or INFO is checked whole, then gives one
 *   @c OTELNET_EV_ENVIRON per variable, numbered by @c index and @c count, with ESC removed
 *   in place; an empty one gives one event with @c count 0. @c has_value tells RFC 1572's
 *   "undefined" (no VALUE) from "defined but empty".
 * - **Our side** (a client): the state lists our variables. A SEND is answered with IS in
 *   the order it asks: no list is everything, a type with no name is all of that type, and a
 *   named variable we don't have goes back as its type and name with no VALUE (RFC 1572).
 *   @c otelnet_environ_info() sends a change, only after an IS has gone out (RFC 1572:
 *   INFO is not for initial information). Names and values may hold any byte: 0..3 are
 *   ESC-escaped, and 255 is doubled.
 * - **The old ENVIRON** (RFC 1571): as a client, a SEND holding a VALUE means the server
 *   swaps VAR and VALUE, and from then on both its SENDs and our IS and INFO use the
 *   swapped codes. As a server, each IS or INFO goes through RFC 1571's tests in order (the
 *   first type, two VARs or two VALUEs in a row, an empty VAR or VALUE, their counts, the
 *   well-known names); once a client is found to swap them, it is taken to swap them from
 *   then on.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPT_ENVIRON_H
#define OTELNET_OPT_ENVIRON_H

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

/** @brief One environment variable (ours, or one named in a request). */
typedef struct {
  uint8_t kind;          /**< @c OTELNET_ENV_USERVAR, or anything else for @c OTELNET_ENV_VAR. */
  otelnet_bytes_t name;  /**< Its name (in a request: empty for all of its kind). */
  otelnet_bytes_t value; /**< Its value (not used in a request). */
  bool undefined;        /**< Sent with no VALUE: "undefined"; in an INFO, it is gone. */
} otelnet_env_var_t;

/** @brief Environment state, owned by the caller: fill @c vars and @c count before
 *         otelnet_use(). */
typedef struct {
  const otelnet_env_var_t *vars; /**< Our variables, in the order an IS lists them. */
  size_t count;                  /**< Their number. */
  bool is_sent;                  /**< Internal: an IS has gone out, so INFO may follow. */
  bool reversed;                 /**< Internal (old ENVIRON): the peer swaps VAR and VALUE. */
} otelnet_environ_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/** @brief NEW-ENVIRON (39), for otelnet_use(): an @c otelnet_environ_t state is needed for
 *         our side (@c OTELNET_POLICY_LOCAL); the peer's side alone may pass NULL. */
extern const otelnet_option_t otelnet_opt_new_environ;

/** @brief The old ENVIRON (36), for otelnet_use(): an @c otelnet_environ_t state is needed
 *         for either side (it keeps RFC 1571's finding). */
extern const otelnet_option_t otelnet_opt_environ;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Ask the peer for variables (IAC SB opt SEND list IAC SE).
 *
 * @param[in] opt    @c OTELNET_OPT_NEW_ENVIRON or @c OTELNET_OPT_ENVIRON.
 * @param[in] list   The variables asked for (each one's @c kind and @c name; an empty name
 *                   asks for all of that kind), or NULL.
 * @param[in] count  Their number; 0 asks for everything.
 *
 * @return @c OTELNET_OK; @c OTELNET_ERR unless the peer's side of @p opt is on, or the send
 *         failed.
 */
int8_t otelnet_environ_request(otelnet_t *t, uint8_t opt, const otelnet_env_var_t *list,
                               size_t count);

/**
 * @brief Tell the peer one of our variables changed (IAC SB opt INFO var IAC SE); with
 *        @c undefined set, that it is gone.
 * @return @c OTELNET_OK; @c OTELNET_ERR unless our side of @p opt is on and an IS has gone
 *         out, or the send failed.
 */
int8_t otelnet_environ_info(otelnet_t *t, uint8_t opt, const otelnet_env_var_t *var);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPT_ENVIRON_H */

/*################################### END OF FILE ######################################*/
