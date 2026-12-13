/**
 * @file otelnet_client.h
 * @brief The client role: a terminal's options and their policies, the offer, local echo
 *        and line mode, and the keys, lines and commands it sends.
 *
 * @c otelnet_client_init() registers ECHO, SGA, TIMING-MARK and STATUS:
 *
 * | Option      | The peer's DO (our side) | The peer's WILL (its side)           |
 * | ----------- | ------------------------ | ------------------------------------ |
 * | ECHO        | refused                  | accepted: the server echoes          |
 * | SGA         | accepted                 | accepted                             |
 * | TIMING-MARK | WILL for every DO        | only as our DO's answer              |
 * | STATUS      | accepted, SEND answered  | accepted, so we may request its IS   |
 *
 * The application registers the options that carry its values, for our side
 * (@c OTELNET_POLICY_LOCAL), each with its state: NAWS, TTYPE, TSPEED, XDISPLOC,
 * NEW-ENVIRON (and the old ENVIRON), LINEMODE, LFLOW, COM-PORT; and CHARSET for either
 * side. Every other option is refused. AYT, EC and EL from the server are
 * @c OTELNET_EV_COMMAND events: a client never answers AYT, since the answer would be typed
 * into the server's input. GA is never sent.
 *
 * Core and option functions take the client's connection: @c &c->t.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_CLIENT_H
#define OTELNET_CLIENT_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include "otelnet_core.h"

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief Option table entries the client's own options take. */
#define OTELNET_CLIENT_SLOTS 4U

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief A client connection. */
typedef struct {
  otelnet_t t; /**< The connection (core and option functions take @c &c->t). */
} otelnet_client_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Start a client connection: @c otelnet_init(), then the client's options and the
 *        client role.
 * @return @c OTELNET_OK; @c OTELNET_ERR for bad arguments, fewer than
 *         @c OTELNET_CLIENT_SLOTS table entries, or a subnegotiation buffer below 2 bytes.
 */
int8_t otelnet_client_init(otelnet_client_t *c, const otelnet_io_t *io, const otelnet_mem_t *mem);

/**
 * @brief Send the offer once, as one send and a flush: WILL for each option registered for
 *        our side that carries a value (NAWS, TTYPE, TSPEED, XDISPLOC, NEW-ENVIRON, LINEMODE,
 *        LFLOW, COM-PORT, in that order), then DO SGA, as BSD telnet and PuTTY do. The old
 *        ENVIRON and CHARSET wait for the server. The requests count as pending once sent.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_client_negotiate(otelnet_client_t *c);

/** @brief Whether the client echoes what is typed: while the server's ECHO is off. */
bool otelnet_client_local_echo(const otelnet_client_t *c);

/**
 * @brief Whether the client sends whole lines: with LINEMODE on, while its MODE has EDIT;
 *        otherwise while the server's SGA is off (BSD telnet's rule).
 */
bool otelnet_client_line_mode(const otelnet_client_t *c);

/**
 * @brief Set the window size NAWS reports, and send it now if our NAWS is on.
 * @return @c OTELNET_OK; @c OTELNET_ERR when NAWS isn't registered or the send failed.
 */
int8_t otelnet_client_set_window(otelnet_client_t *c, uint16_t width, uint16_t height);

/**
 * @brief Send a line and CR LF (RFC 854's end of line; RFC 1184 5.2 in EDIT mode), then flush.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_client_send_line(otelnet_client_t *c, const uint8_t *line, size_t len);

/**
 * @brief Send one key, then flush. With LINEMODE's TRAPSIG, the character of IP, BRK, AYT,
 *        ABORT, EOF or SUSP goes as its command, followed by DO TIMING-MARK when its FLUSHOUT
 *        flag is set (RFC 1184, 5.8: output may be dropped until the answer). Any other key
 *        goes as data: a lone CR as CR NUL (RFC 854), 255 doubled.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_client_send_key(otelnet_client_t *c, uint8_t key);

/**
 * @brief Send a command: @c otelnet_send_command() (IP, AO, AYT, BRK, EC, EL, and EOF, SUSP
 *        and ABORT, RFC 1184's).
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_client_send_command(otelnet_client_t *c, uint8_t cmd);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_CLIENT_H */

/*################################### END OF FILE ######################################*/
