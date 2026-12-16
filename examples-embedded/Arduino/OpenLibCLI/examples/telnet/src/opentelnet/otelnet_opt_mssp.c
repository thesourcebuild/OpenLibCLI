/**
 * @file otelnet_opt_mssp.c
 * @brief MSSP, the MUD Server Status Protocol (see otelnet_opt_mssp.h).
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
#include "otelnet_opt_mssp.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_mssp_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_mssp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_mssp_send_table(otelnet_t *t, const otelnet_mssp_t *mssp);
static bool otelnet_mssp_valid(const uint8_t *data, size_t len, uint16_t *count);
static size_t otelnet_mssp_token_end(const uint8_t *data, size_t len, size_t start);
static void otelnet_mssp_events(otelnet_t *t, const uint8_t *data, size_t len, uint16_t count);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: a table has no limit; 32 is a working minimum. */
const otelnet_option_t otelnet_opt_mssp = {OTELNET_OPT_MSSP, 32U, otelnet_mssp_on_change,
                                           otelnet_mssp_on_sb, OTELNET_POLICY_LOCAL};

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief Our side on (the crawler's DO): send the table. */
static void otelnet_mssp_on_change(otelnet_t *t, void *state, bool local, bool on) {
  if (local && on) {
    otelnet_mssp_send_table(t, (const otelnet_mssp_t *)state);
  }
}

/** @brief The table as one subnegotiation, a name once for its consecutive values. */
static void otelnet_mssp_send_table(otelnet_t *t, const otelnet_mssp_t *mssp) {
  if (mssp != NULL && mssp->vars != NULL && mssp->count > 0U) {
    otelnet_msg_t m;
    const char *previous = NULL;

    otelnet_i_msg_begin(&m, t, true);
    otelnet_i_msg_sb_begin(&m, OTELNET_OPT_MSSP);
    for (size_t i = 0U; i < mssp->count; i++) {
      const char *name = (mssp->vars[i].name != NULL) ? mssp->vars[i].name : "";
      const char *value = (mssp->vars[i].value != NULL) ? mssp->vars[i].value : "";

      if (previous == NULL || strcmp(name, previous) != 0) {
        otelnet_i_msg_put_byte(&m, OTELNET_MSSP_VAR);
        otelnet_i_msg_put_escaped(&m, (const uint8_t *)name, strlen(name));
        previous = name;
      }
      otelnet_i_msg_put_byte(&m, OTELNET_MSSP_VAL);
      otelnet_i_msg_put_escaped(&m, (const uint8_t *)value, strlen(value));
    }
    (void)otelnet_i_msg_sb_end(&m);
  }
}

/** @brief A table, while the peer's side is on: checked whole, then its events. */
static void otelnet_mssp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  uint16_t count = 0U;

  (void)state;
  if (!otelnet_i_sb_remote(t, OTELNET_OPT_MSSP)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_MSSP);
  } else if (!otelnet_mssp_valid(data, len, &count)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_MSSP);
  } else {
    otelnet_mssp_events(t, data, len, count);
  }
}

/**
 * @brief Check a table: it starts with MSSP_VAR, every name is not empty, and it holds a
 *        value at least.
 *
 * @param[out] count  The number of values (at most UINT16_MAX).
 */
static bool otelnet_mssp_valid(const uint8_t *data, size_t len, uint16_t *count) {
  bool ok = (len > 0U) && (data[0] == OTELNET_MSSP_VAR);
  size_t values = 0U;
  size_t r = 0U;

  while (ok && r < len) {
    size_t end = otelnet_mssp_token_end(data, len, r + 1U);

    if (data[r] == OTELNET_MSSP_VAR) {
      ok = (end > r + 1U);
    } else {
      values++;
    }
    r = end;
  }
  ok = ok && (values > 0U) && (values <= UINT16_MAX);
  *count = ok ? (uint16_t)values : 0U;

  return ok;
}

/** @brief Where the token starting at @p start ends: the next MSSP_VAR or MSSP_VAL, or @p len. */
static size_t otelnet_mssp_token_end(const uint8_t *data, size_t len, size_t start) {
  size_t i = start;

  while (i < len && data[i] != OTELNET_MSSP_VAR && data[i] != OTELNET_MSSP_VAL) {
    i++;
  }

  return i;
}

/** @brief One @c OTELNET_EV_MSSP per value of a checked table. Stops if the handler ends the
 *         connection. */
static void otelnet_mssp_events(otelnet_t *t, const uint8_t *data, size_t len, uint16_t count) {
  otelnet_bytes_t name = {NULL, 0U};
  uint16_t index = 0U;
  size_t r = 0U;

  while (r < len && !t->ended) {
    size_t end = otelnet_mssp_token_end(data, len, r + 1U);

    if (data[r] == OTELNET_MSSP_VAR) {
      name.ptr = &data[r + 1U];
      name.len = end - (r + 1U);
    } else {
      otelnet_event_t ev;

      otelnet_i_event(&ev, OTELNET_EV_MSSP);
      ev.mssp.name = name;
      ev.mssp.value.ptr = &data[r + 1U];
      ev.mssp.value.len = end - (r + 1U);
      ev.mssp.index = index;
      ev.mssp.count = count;
      otelnet_i_emit(t, &ev);
      index++;
    }
    r = end;
  }
}

/*################################### END OF FILE ######################################*/
