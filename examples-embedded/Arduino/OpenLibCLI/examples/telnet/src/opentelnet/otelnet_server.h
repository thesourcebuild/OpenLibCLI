/**
 * @file otelnet_server.h
 * @brief The server role: a line-editing server's options and their policies, the offer,
 *        the AYT answer, EC/EL mapping and end-of-record.
 *
 * @c otelnet_server_init() registers ECHO, SGA, NAWS, TIMING-MARK and STATUS:
 *
 * | Option      | The peer's DO (our side) | The peer's WILL (its side) | In the offer |
 * | ----------- | ------------------------ | -------------------------- | ------------ |
 * | ECHO        | accepted                 | refused                    | WILL ECHO    |
 * | SGA         | accepted                 | accepted                   | WILL SGA     |
 * | NAWS        | refused                  | accepted                   | DO NAWS      |
 * | TIMING-MARK | WILL for every DO        | only as our DO's answer    | -            |
 * | STATUS      | accepted, SEND answered  | refused                    | -            |
 *
 * Every other option is refused unless the application registers it (otelnet_use()). The
 * offer is one 9-byte send. AYT is answered with "\r\n[Yes]\r\n" unless changed; EC and EL
 * are @c OTELNET_EV_COMMAND events unless mapped to data bytes. GA is never sent.
 *
 * Core functions take the server's connection: @c &s->t.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_SERVER_H
#define OTELNET_SERVER_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include "otelnet_core.h"
#include "otelnet_opt_naws.h"

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @brief Option table entries the server's own options take. */
#define OTELNET_SERVER_SLOTS 5U

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

/** @brief A server connection. */
typedef struct {
  otelnet_t t;         /**< The connection (core functions take @c &s->t). */
  otelnet_naws_t naws; /**< NAWS state. */
} otelnet_server_t;

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Start a server connection: @c otelnet_init(), then the server's options, the
 *        default AYT answer and the server role.
 * @return @c OTELNET_OK; @c OTELNET_ERR for bad arguments, fewer than
 *         @c OTELNET_SERVER_SLOTS table entries, or a subnegotiation buffer below 5 bytes.
 */
int8_t otelnet_server_init(otelnet_server_t *s, const otelnet_io_t *io, const otelnet_mem_t *mem);

/**
 * @brief Send the offer once: WILL ECHO, WILL SGA, DO NAWS (9 bytes, one send and a flush).
 *        The requests count as pending once sent; a failed send leaves nothing pending.
 * @return @c OTELNET_OK or @c OTELNET_ERR.
 */
int8_t otelnet_server_negotiate(otelnet_server_t *s);

/**
 * @brief Set the AYT answer (kept by pointer), sent as data: 0xFF doubled and a bare CR as
 *        CR NUL, as otelnet_write() sends it. NULL or empty: AYT becomes an
 *        @c OTELNET_EV_COMMAND event.
 */
void otelnet_server_set_ayt_answer(otelnet_server_t *s, const uint8_t *answer, size_t len);

/** @brief Turn EC and EL into the data bytes @p ec and @p el: the keys the application's
 *         line editor takes for them (backspace 0x08 and Ctrl-U 0x15, say). */
void otelnet_server_map_ec_el(otelnet_server_t *s, uint8_t ec, uint8_t el);

/**
 * @brief Send IAC EOR, while our END-OF-RECORD is on (for example after a prompt).
 * @return @c OTELNET_OK; @c OTELNET_ERR while it is off, or on a failed send.
 */
int8_t otelnet_server_end_record(otelnet_server_t *s);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_SERVER_H */

/*################################### END OF FILE ######################################*/
