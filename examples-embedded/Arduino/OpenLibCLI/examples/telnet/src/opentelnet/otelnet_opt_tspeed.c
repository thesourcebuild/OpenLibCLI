/**
 * @file otelnet_opt_tspeed.c
 * @brief The TERMINAL-SPEED option (see otelnet_opt_tspeed.h).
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
#include "otelnet_opt_tspeed.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief "4294967295,4294967295": the longest IS text. */
#define OTELNET_TSPEED_TEXT_MAX 21U

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_tspeed_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_tspeed_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static size_t otelnet_tspeed_put(uint8_t *out, uint32_t value);
static bool otelnet_tspeed_number(const uint8_t *text, size_t len, uint32_t *value);
static bool otelnet_tspeed_parse(const uint8_t *text, size_t len, uint32_t *tx, uint32_t *rx);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte, IS and "4294967295,4294967295". */
const otelnet_option_t otelnet_opt_tspeed = {OTELNET_OPT_TSPEED, 23U, otelnet_tspeed_on_change,
                                             otelnet_tspeed_on_sb, OTELNET_POLICY_LOCAL};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_tspeed_request(otelnet_t *t) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_TSPEED)) {
    rc = otelnet_i_send_sb(t, OTELNET_OPT_TSPEED, OTELNET_SB_SEND, NULL, 0U, false);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief The peer's side on: ask for its speeds. */
static void otelnet_tspeed_on_change(otelnet_t *t, void *state, bool local, bool on) {
  (void)state;
  if (!local && on) {
    (void)otelnet_i_send_sb(t, OTELNET_OPT_TSPEED, OTELNET_SB_SEND, NULL, 0U, true);
  }
}

/** @brief SEND (our side on) or IS (the peer's side on), whose speeds must parse. */
static void otelnet_tspeed_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  uint8_t what = otelnet_i_send_or_is(t, OTELNET_OPT_TSPEED, data, len, 1U);

  if (what == OTELNET_I_SB_SEND) {
    const otelnet_tspeed_t *speed = (const otelnet_tspeed_t *)state;
    uint8_t text[OTELNET_TSPEED_TEXT_MAX];
    size_t n = otelnet_tspeed_put(text, speed->tx);

    text[n] = (uint8_t)',';
    n++;
    n += otelnet_tspeed_put(&text[n], speed->rx);
    (void)otelnet_i_send_sb(t, OTELNET_OPT_TSPEED, OTELNET_SB_IS, text, n, true);
  } else if (what == OTELNET_I_SB_IS) {
    otelnet_event_t ev;

    otelnet_i_event(&ev, OTELNET_EV_TSPEED);
    if (otelnet_tspeed_parse(&data[1], len - 1U, &ev.tspeed.tx, &ev.tspeed.rx)) {
      otelnet_i_emit(t, &ev);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_TSPEED);
    }
  } else {
    /* Warned. */
  }
}

/** @brief Write @p value in decimal, no leading zeros. @return The digits written (1..10). */
static size_t otelnet_tspeed_put(uint8_t *out, uint32_t value) {
  uint8_t digits[10];
  size_t count = 0U;
  uint32_t rest = value;

  do {
    digits[count] = (uint8_t)('0' + (rest % 10U));
    count++;
    rest /= 10U;
  } while (rest > 0U);
  for (size_t i = 0U; i < count; i++) {
    out[i] = digits[count - 1U - i];
  }

  return count;
}

/** @brief One speed: 1 or more digits, no leading zero, at most 4294967295. */
static bool otelnet_tspeed_number(const uint8_t *text, size_t len, uint32_t *value) {
  bool ok = (len > 0U) && (len <= 10U) && (len == 1U || text[0] != (uint8_t)'0');
  uint32_t v = 0U;

  for (size_t i = 0U; i < len && ok; i++) {
    uint32_t digit = (uint32_t)text[i] - (uint32_t)'0';

    ok = (text[i] >= (uint8_t)'0') && (text[i] <= (uint8_t)'9') &&
         (v < 429496729U || (v == 429496729U && digit <= 5U));
    v = (v * 10U) + digit;
  }
  *value = v;

  return ok;
}

/** @brief "tx,rx" (RFC 1079): exactly one comma, nothing else. */
static bool otelnet_tspeed_parse(const uint8_t *text, size_t len, uint32_t *tx, uint32_t *rx) {
  size_t comma = len;

  for (size_t i = 0U; i < len && comma == len; i++) {
    if (text[i] == (uint8_t)',') {
      comma = i;
    }
  }

  return (comma < len) && otelnet_tspeed_number(text, comma, tx) &&
         otelnet_tspeed_number(&text[comma + 1U], len - comma - 1U, rx);
}

/*################################### END OF FILE ######################################*/
