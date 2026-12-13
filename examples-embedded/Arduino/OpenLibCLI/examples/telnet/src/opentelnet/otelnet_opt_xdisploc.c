/**
 * @file otelnet_opt_xdisploc.c
 * @brief The X-DISPLAY-LOCATION option (see otelnet_opt_xdisploc.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <string.h>

#include "otelnet_internal.h"
#include "otelnet_opt_xdisploc.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_xdisploc_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_xdisploc_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the display's length has no limit; 32 is a working minimum. */
const otelnet_option_t otelnet_opt_xdisploc = {OTELNET_OPT_XDISPLOC, 32U,
                                               otelnet_xdisploc_on_change, otelnet_xdisploc_on_sb,
                                               OTELNET_POLICY_LOCAL};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_xdisploc_request(otelnet_t *t) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_XDISPLOC)) {
    rc = otelnet_i_send_sb(t, OTELNET_OPT_XDISPLOC, OTELNET_SB_SEND, NULL, 0U, false);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief The peer's side on: ask for its display. */
static void otelnet_xdisploc_on_change(otelnet_t *t, void *state, bool local, bool on) {
  (void)state;
  if (!local && on) {
    (void)otelnet_i_send_sb(t, OTELNET_OPT_XDISPLOC, OTELNET_SB_SEND, NULL, 0U, true);
  }
}

/** @brief SEND (our side on) or IS (the peer's side on); an IS with no display is malformed. */
static void otelnet_xdisploc_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  uint8_t what = otelnet_i_send_or_is(t, OTELNET_OPT_XDISPLOC, data, len, 2U);

  if (what == OTELNET_I_SB_SEND) {
    const char *display = ((const otelnet_xdisploc_t *)state)->display;
    size_t n = (display != NULL) ? strlen(display) : 0U;

    (void)otelnet_i_send_sb(t, OTELNET_OPT_XDISPLOC, OTELNET_SB_IS, (const uint8_t *)display, n,
                            true);
  } else if (what == OTELNET_I_SB_IS) {
    otelnet_i_text_event(t, OTELNET_EV_XDISPLOC, &data[1], len - 1U);
  } else {
    /* Warned. */
  }
}

/*################################### END OF FILE ######################################*/
