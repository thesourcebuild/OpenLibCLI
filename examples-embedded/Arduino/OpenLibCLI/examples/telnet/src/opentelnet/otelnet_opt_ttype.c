/**
 * @file otelnet_opt_ttype.c
 * @brief The TERMINAL-TYPE option (see otelnet_opt_ttype.h).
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
#include "otelnet_opt_ttype.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_ttype_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_ttype_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_ttype_send_is(otelnet_t *t, otelnet_ttype_t *ttype);

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The name sent for an empty list (RFC 1091, section 6). */
static const uint8_t s_unknown[] = {'U', 'N', 'K', 'N', 'O', 'W', 'N'};

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte, IS and RFC 1091's longest name (40). */
const otelnet_option_t otelnet_opt_ttype = {OTELNET_OPT_TTYPE, 42U, otelnet_ttype_on_change,
                                            otelnet_ttype_on_sb, OTELNET_POLICY_LOCAL};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_ttype_request(otelnet_t *t) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_TTYPE)) {
    rc = otelnet_i_send_sb(t, OTELNET_OPT_TTYPE, OTELNET_SB_SEND, NULL, 0U, false);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief Our side on: the list starts from the top. The peer's side on: ask for its name. */
static void otelnet_ttype_on_change(otelnet_t *t, void *state, bool local, bool on) {
  if (local && on) {
    ((otelnet_ttype_t *)state)->next = 0U;
  } else if (!local && on) {
    (void)otelnet_i_send_sb(t, OTELNET_OPT_TTYPE, OTELNET_SB_SEND, NULL, 0U, true);
  } else {
    /* Off: nothing to do. */
  }
}

/** @brief SEND (our side on) or IS (the peer's side on); an IS with no name is malformed. */
static void otelnet_ttype_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  uint8_t what = otelnet_i_send_or_is(t, OTELNET_OPT_TTYPE, data, len, 2U);

  if (what == OTELNET_I_SB_SEND) {
    otelnet_ttype_send_is(t, (otelnet_ttype_t *)state);
  } else if (what == OTELNET_I_SB_IS) {
    otelnet_i_text_event(t, OTELNET_EV_TTYPE, &data[1], len - 1U);
  } else {
    /* Warned. */
  }
}

/**
 * @brief IS with the next name: the list in order, then its last name once more, then the
 *        top again (RFC 1091).
 */
static void otelnet_ttype_send_is(otelnet_t *t, otelnet_ttype_t *ttype) {
  const uint8_t *name = s_unknown;
  size_t len = sizeof(s_unknown);

  if (ttype->names != NULL && ttype->count > 0U) {
    size_t i = ttype->count - 1U;

    if (ttype->next < ttype->count) {
      i = ttype->next;
      ttype->next++;
    } else {
      /* The last name was sent twice: the end of the list. The next SEND starts over. */
      ttype->next = 0U;
    }
    name = (const uint8_t *)ttype->names[i];
    len = strlen(ttype->names[i]);
  }
  (void)otelnet_i_send_sb(t, OTELNET_OPT_TTYPE, OTELNET_SB_IS, name, len, true);
}

/*################################### END OF FILE ######################################*/
