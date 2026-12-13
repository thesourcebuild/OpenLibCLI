/**
 * @file otelnet_client.c
 * @brief The client role (see otelnet_client.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

#include "otelnet_client.h"
#include "otelnet_internal.h"
#include "otelnet_opt_echo.h"
#include "otelnet_opt_linemode.h"
#include "otelnet_opt_naws.h"
#include "otelnet_opt_sga.h"
#include "otelnet_opt_status.h"
#include "otelnet_opt_tm.h"

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The options that carry our values, offered with WILL in this order. */
static const uint8_t s_values[] = {
    OTELNET_OPT_NAWS,        OTELNET_OPT_TTYPE,    OTELNET_OPT_TSPEED,
    OTELNET_OPT_XDISPLOC,    OTELNET_OPT_NEW_ENVIRON, OTELNET_OPT_LINEMODE,
    OTELNET_OPT_LFLOW,       OTELNET_OPT_COM_PORT,
};

/** @brief CR LF, the end of a line. */
static const uint8_t s_crlf[2] = {OTELNET_NVT_CR, OTELNET_NVT_LF};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_client_init(otelnet_client_t *c, const otelnet_io_t *io, const otelnet_mem_t *mem) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL && mem != NULL && mem->slot_count >= OTELNET_CLIENT_SLOTS &&
      otelnet_init(&c->t, io, mem) == OTELNET_OK) {
    otelnet_t *t = &c->t;
    uint8_t both = (uint8_t)(OTELNET_POLICY_LOCAL | OTELNET_POLICY_REMOTE);

    if (otelnet_use(t, &otelnet_opt_echo, NULL, OTELNET_POLICY_REMOTE) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_sga, NULL, both) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_tm, NULL, OTELNET_POLICY_ONE_SHOT) == OTELNET_OK &&
        otelnet_use(t, &otelnet_opt_status, NULL, both) == OTELNET_OK) {
      otelnet_i_set_role(t, OTELNET_ROLE_CLIENT);
      rc = OTELNET_OK;
    }
  }

  return rc;
}

int8_t otelnet_client_negotiate(otelnet_client_t *c) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL && !c->t.ended) {
    uint8_t pairs[2U * OTELNET_I_OFFER_MAX];
    size_t n = 0U;
    const otelnet_slot_t *sga = otelnet_i_find(&c->t, OTELNET_OPT_SGA);

    /* Only sides still off: one the server already asked for is being answered. */
    for (size_t i = 0U; i < sizeof(s_values); i++) {
      const otelnet_slot_t *slot = otelnet_i_find(&c->t, s_values[i]);

      if (slot != NULL && (slot->policy & OTELNET_POLICY_LOCAL) != 0U &&
          (slot->us & OTELNET_Q_STATE) == OTELNET_Q_NO) {
        pairs[2U * n] = OTELNET_CMD_WILL;
        pairs[(2U * n) + 1U] = s_values[i];
        n++;
      }
    }
    if (sga != NULL && (sga->him & OTELNET_Q_STATE) == OTELNET_Q_NO) {
      pairs[2U * n] = OTELNET_CMD_DO;
      pairs[(2U * n) + 1U] = OTELNET_OPT_SGA;
      n++;
    }
    rc = (n > 0U) ? otelnet_i_offer(&c->t, pairs, n) : OTELNET_OK;
  }

  return rc;
}

bool otelnet_client_local_echo(const otelnet_client_t *c) {
  return (c != NULL) && !otelnet_remote_enabled(&c->t, OTELNET_OPT_ECHO);
}

bool otelnet_client_line_mode(const otelnet_client_t *c) {
  bool line = false;

  if (c != NULL) {
    if (otelnet_local_enabled(&c->t, OTELNET_OPT_LINEMODE)) {
      line = (otelnet_linemode_mode(&c->t) & OTELNET_LM_MODE_EDIT) != 0U;
    } else {
      line = !otelnet_remote_enabled(&c->t, OTELNET_OPT_SGA);
    }
  }

  return line;
}

int8_t otelnet_client_set_window(otelnet_client_t *c, uint16_t width, uint16_t height) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL) {
    rc = otelnet_naws_set_window(&c->t, width, height);
  }

  return rc;
}

int8_t otelnet_client_send_line(otelnet_client_t *c, const uint8_t *line, size_t len) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL && otelnet_write(&c->t, line, len) == (int32_t)len &&
      otelnet_write(&c->t, s_crlf, sizeof(s_crlf)) == (int32_t)sizeof(s_crlf)) {
    rc = otelnet_flush(&c->t);
  }

  return rc;
}

int8_t otelnet_client_send_key(otelnet_client_t *c, uint8_t key) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL) {
    uint8_t flags = 0U;
    uint8_t cmd = otelnet_linemode_trap(&c->t, key, &flags);

    if (cmd != 0U) {
      rc = otelnet_send_command(&c->t, cmd);
      if (rc == OTELNET_OK && (flags & OTELNET_SLC_FLUSHOUT) != 0U) {
        rc = otelnet_send_timing_mark(&c->t);
      }
    } else if (otelnet_write(&c->t, &key, 1U) == 1) {
      rc = otelnet_flush(&c->t);
    } else {
      /* The write failed. */
    }
  }

  return rc;
}

int8_t otelnet_client_send_command(otelnet_client_t *c, uint8_t cmd) {
  int8_t rc = OTELNET_ERR;

  if (c != NULL) {
    rc = otelnet_send_command(&c->t, cmd);
  }

  return rc;
}

/*################################### END OF FILE ######################################*/
