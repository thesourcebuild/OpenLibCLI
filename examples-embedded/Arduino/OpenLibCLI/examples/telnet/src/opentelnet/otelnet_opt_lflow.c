/**
 * @file otelnet_opt_lflow.c
 * @brief The TOGGLE-FLOW-CONTROL option (see otelnet_opt_lflow.h).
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
#include "otelnet_opt_lflow.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_lflow_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_lflow_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_lflow_event(otelnet_t *t, uint8_t mode);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte and a command. */
const otelnet_option_t otelnet_opt_lflow = {OTELNET_OPT_LFLOW, 2U, otelnet_lflow_on_change,
                                            otelnet_lflow_on_sb, 0U};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_lflow_send(otelnet_t *t, uint8_t mode) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && mode <= OTELNET_LFLOW_RESTART_XON &&
      otelnet_remote_enabled(t, OTELNET_OPT_LFLOW)) {
    rc = otelnet_i_send_sb(t, OTELNET_OPT_LFLOW, mode, NULL, 0U, false);
  }

  return rc;
}

int8_t otelnet_lflow_set_restart(otelnet_t *t, uint8_t mode) {
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_LFLOW);

  if (slot != NULL && slot->state != NULL &&
      (mode == OTELNET_LFLOW_RESTART_ANY || mode == OTELNET_LFLOW_RESTART_XON)) {
    ((otelnet_lflow_t *)slot->state)->restart = mode;
    rc = OTELNET_OK;
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief The peer's side on: put its restart rule in a known state. Our side on: flow
 *        control is on (RFC 1372).
 */
static void otelnet_lflow_on_change(otelnet_t *t, void *state, bool local, bool on) {
  if (!local && on) {
    const otelnet_lflow_t *lflow = (const otelnet_lflow_t *)state;
    uint8_t mode = OTELNET_LFLOW_RESTART_ANY;

    if (lflow != NULL && lflow->restart == OTELNET_LFLOW_RESTART_XON) {
      mode = OTELNET_LFLOW_RESTART_XON;
    }
    (void)otelnet_i_send_sb(t, OTELNET_OPT_LFLOW, mode, NULL, 0U, true);
  } else if (local && on) {
    otelnet_lflow_event(t, OTELNET_LFLOW_ON);
  } else {
    /* Off: flow control reverts to the application's default (RFC 1372). */
  }
}

/** @brief A command from the sender of DO, while our side is on. */
static void otelnet_lflow_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  if (!otelnet_i_sb_local(t, OTELNET_OPT_LFLOW)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_LFLOW);
  } else if (len != 1U || data[0] > OTELNET_LFLOW_RESTART_XON) {
    /* RFC 1372: other commands are ignored. */
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LFLOW);
  } else {
    otelnet_lflow_event(t, data[0]);
  }
}

/** @brief Raise @c OTELNET_EV_LFLOW. */
static void otelnet_lflow_event(otelnet_t *t, uint8_t mode) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_LFLOW);
  ev.lflow.mode = mode;
  otelnet_i_emit(t, &ev);
}

/*################################### END OF FILE ######################################*/
