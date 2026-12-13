/**
 * @file otelnet_opt_naws.c
 * @brief The NAWS option (see otelnet_opt_naws.h).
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
#include "otelnet_opt_naws.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_naws_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_naws_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static int8_t otelnet_naws_send(otelnet_t *t, const otelnet_naws_t *naws, bool decoder);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte and the 4 size bytes. */
const otelnet_option_t otelnet_opt_naws = {OTELNET_OPT_NAWS, 5U, otelnet_naws_on_change,
                                           otelnet_naws_on_sb, OTELNET_POLICY_LOCAL};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_naws_set_window(otelnet_t *t, uint16_t width, uint16_t height) {
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_NAWS);

  if (slot != NULL && slot->state != NULL && !t->ended) {
    otelnet_naws_t *naws = (otelnet_naws_t *)slot->state;

    naws->width = width;
    naws->height = height;
    naws->have_size = true;
    rc = OTELNET_OK;
    if (otelnet_local_enabled(t, OTELNET_OPT_NAWS)) {
      rc = otelnet_naws_send(t, naws, false);
    }
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief Our side on: report the size at once (RFC 1073), when one is set. */
static void otelnet_naws_on_change(otelnet_t *t, void *state, bool local, bool on) {
  const otelnet_naws_t *naws = (const otelnet_naws_t *)state;

  if (local && on && naws != NULL && naws->have_size) {
    (void)otelnet_naws_send(t, naws, true);
  }
}

/** @brief A report from the peer, while its NAWS is on. */
static void otelnet_naws_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  if (!otelnet_i_sb_remote(t, OTELNET_OPT_NAWS)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_NAWS);
  } else if (len < 4U) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_NAWS);
  } else {
    otelnet_event_t ev;

    otelnet_i_event(&ev, OTELNET_EV_WINDOW);
    ev.window.width = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    ev.window.height = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
    otelnet_i_emit(t, &ev);
  }
}

/** @brief IAC SB NAWS width height IAC SE, 16 bits each, most significant byte first. */
static int8_t otelnet_naws_send(otelnet_t *t, const otelnet_naws_t *naws, bool decoder) {
  uint8_t size[4];
  otelnet_msg_t m;

  size[0] = (uint8_t)(naws->width >> 8);
  size[1] = (uint8_t)(naws->width & 0xFFU);
  size[2] = (uint8_t)(naws->height >> 8);
  size[3] = (uint8_t)(naws->height & 0xFFU);
  otelnet_i_msg_begin(&m, t, decoder);
  otelnet_i_msg_sb_begin(&m, OTELNET_OPT_NAWS);
  otelnet_i_msg_put_escaped(&m, size, sizeof(size));
  return otelnet_i_msg_sb_end(&m);
}

/*################################### END OF FILE ######################################*/
