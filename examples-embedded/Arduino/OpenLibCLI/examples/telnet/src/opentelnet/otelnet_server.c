/**
 * @file otelnet_server.c
 * @brief The server role (see otelnet_server.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

#include "otelnet_internal.h"
#include "otelnet_opt_echo.h"
#include "otelnet_opt_sga.h"
#include "otelnet_opt_status.h"
#include "otelnet_opt_tm.h"
#include "otelnet_server.h"

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The default AYT answer: printable evidence (RFC 854). */
static const uint8_t s_ayt_answer[] = {'\r', '\n', '[', 'Y', 'e', 's', ']', '\r', '\n'};

/** @brief The offer: WILL ECHO, WILL SGA, DO NAWS. */
static const uint8_t s_offer[] = {
    OTELNET_CMD_WILL, OTELNET_OPT_ECHO, OTELNET_CMD_WILL, OTELNET_OPT_SGA,
    OTELNET_CMD_DO,   OTELNET_OPT_NAWS,
};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_server_init(otelnet_server_t *s, const otelnet_io_t *io, const otelnet_mem_t *mem) {
  int8_t rc = OTELNET_ERR;

  if (s != NULL && mem != NULL && mem->slot_count >= OTELNET_SERVER_SLOTS &&
      otelnet_init(&s->t, io, mem) == OTELNET_OK) {
    otelnet_t *t = &s->t;

    s->naws.width = 0U;
    s->naws.height = 0U;
    s->naws.have_size = false;
    if (otelnet_use(t, &otelnet_opt_echo, NULL, OTELNET_POLICY_LOCAL) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_sga, NULL,
                    (uint8_t)(OTELNET_POLICY_LOCAL | OTELNET_POLICY_REMOTE)) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_naws, &s->naws, OTELNET_POLICY_REMOTE) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_tm, NULL, OTELNET_POLICY_ONE_SHOT) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_status, NULL, OTELNET_POLICY_LOCAL) == OTELNET_OK) {
      otelnet_i_set_ayt_answer(t, s_ayt_answer, sizeof(s_ayt_answer));
      otelnet_i_set_role(t, OTELNET_ROLE_SERVER);
      rc = OTELNET_OK;
    }
  }

  return rc;
}

int8_t otelnet_server_negotiate(otelnet_server_t *s) {
  int8_t rc = OTELNET_ERR;

  if (s != NULL) {
    rc = otelnet_i_offer(&s->t, s_offer, sizeof(s_offer) / 2U);
  }

  return rc;
}

void otelnet_server_set_ayt_answer(otelnet_server_t *s, const uint8_t *answer, size_t len) {
  if (s != NULL) {
    otelnet_i_set_ayt_answer(&s->t, answer, len);
  }
}

void otelnet_server_map_ec_el(otelnet_server_t *s, uint8_t ec, uint8_t el) {
  if (s != NULL) {
    otelnet_i_map_ec_el(&s->t, ec, el);
  }
}

int8_t otelnet_server_end_record(otelnet_server_t *s) {
  int8_t rc = OTELNET_ERR;

  if (s != NULL) {
    rc = otelnet_send_command(&s->t, OTELNET_CMD_EOR);
  }

  return rc;
}

/*################################### END OF FILE ######################################*/
