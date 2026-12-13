/**
 * @file otelnet_opt_charset.c
 * @brief The CHARSET option (see otelnet_opt_charset.h).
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
#include "otelnet_opt_charset.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief The separator of our REQUEST's list. */
#define OTELNET_CHARSET_SEP ((uint8_t)';')

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_charset_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_charset_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_charset_answer(otelnet_t *t, const otelnet_charset_t *cs,
                                   const uint8_t *data, size_t len);
static size_t otelnet_charset_list(const uint8_t *data, size_t len);
static bool otelnet_charset_next(const uint8_t *data, size_t len, uint8_t sep, size_t *pos,
                                 size_t *start, size_t *n);
static bool otelnet_charset_ours(const otelnet_charset_t *cs, const uint8_t *name, size_t len);
static uint8_t otelnet_charset_lower(uint8_t c);
static void otelnet_charset_done(otelnet_t *t, otelnet_charset_t *cs);

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The start of a REQUEST that offers translation tables. */
static const uint8_t s_ttable[] = {'[', 'T', 'T', 'A', 'B', 'L', 'E'};

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the lists' length has no limit; 32 is a working minimum. */
const otelnet_option_t otelnet_opt_charset = {
    OTELNET_OPT_CHARSET, 32U, otelnet_charset_on_change, otelnet_charset_on_sb,
    (uint8_t)(OTELNET_POLICY_LOCAL | OTELNET_POLICY_REMOTE)};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_charset_request(otelnet_t *t) {
  static const uint8_t sep = OTELNET_CHARSET_SEP;
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_CHARSET);

  if (slot != NULL && !t->ended && otelnet_local_enabled(t, OTELNET_OPT_CHARSET)) {
    otelnet_charset_t *cs = (otelnet_charset_t *)slot->state;

    if (!cs->requested && cs->names != NULL && cs->count > 0U) {
      otelnet_msg_t m;

      otelnet_i_msg_begin(&m, t, false);
      otelnet_i_msg_sb_begin(&m, OTELNET_OPT_CHARSET);
      otelnet_i_msg_put_byte(&m, OTELNET_CHARSET_REQUEST);
      for (size_t i = 0U; i < cs->count; i++) {
        otelnet_i_msg_put(&m, &sep, 1U);
        otelnet_i_msg_put_escaped(&m, (const uint8_t *)cs->names[i], strlen(cs->names[i]));
      }
      rc = otelnet_i_msg_sb_end(&m);
      if (rc == OTELNET_OK) {
        cs->requested = true;
      }
    }
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief Our side off: a request of ours can no longer be answered. */
static void otelnet_charset_on_change(otelnet_t *t, void *state, bool local, bool on) {
  (void)t;
  if (local && !on) {
    ((otelnet_charset_t *)state)->requested = false;
  }
}

/**
 * @brief The peer's REQUEST, or the answer to ours. A side that is on has a state (the
 *        option's @c state_needed), so the state is read only once one is.
 */
static void otelnet_charset_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  otelnet_charset_t *cs = (otelnet_charset_t *)state;
  uint8_t cmd = (len > 0U) ? data[0] : 0U;
  /* Our request waits for its answer: only while our side is on. A request needs our side
   * on, so a side only asked for (otelnet_set_sb_while_asked()) never has one waiting. */
  bool waiting = otelnet_local_enabled(t, OTELNET_OPT_CHARSET) && cs->requested;

  switch (cmd) {
  case OTELNET_CHARSET_REQUEST:
    if (otelnet_i_sb_remote(t, OTELNET_OPT_CHARSET)) {
      otelnet_charset_answer(t, cs, &data[1], len - 1U);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_CHARSET);
    }
    break;
  case OTELNET_CHARSET_ACCEPTED:
    if (!waiting) {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_CHARSET);
    } else if (len < 2U || !otelnet_charset_ours(cs, &data[1], len - 1U)) {
      /* Not one we asked for: malformed, and the request is over with nothing agreed, so
       * the handler hears of it as of a refusal. */
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_CHARSET);
      otelnet_charset_done(t, cs);
    } else {
      cs->requested = false;
      otelnet_i_text_event(t, OTELNET_EV_CHARSET, &data[1], len - 1U);
    }
    break;
  case OTELNET_CHARSET_REJECTED:
    if (!waiting) {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_CHARSET);
    } else if (len != 1U) {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_CHARSET);
    } else {
      otelnet_charset_done(t, cs);
    }
    break;
  case OTELNET_CHARSET_TTABLE_IS:
    if (waiting) {
      /* We offered no translation table: refuse it, which ends the request (RFC 2066). */
      (void)otelnet_i_send_sb(t, OTELNET_OPT_CHARSET, OTELNET_CHARSET_TTABLE_REJECTED, NULL, 0U,
                              true);
      otelnet_charset_done(t, cs);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_CHARSET);
    }
    break;
  case OTELNET_CHARSET_TTABLE_REJECTED:
  case OTELNET_CHARSET_TTABLE_ACK:
  case OTELNET_CHARSET_TTABLE_NAK:
    /* Answers to a TTABLE-IS, which OpenTelnet never sends. */
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_CHARSET);
    break;
  default:
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_CHARSET);
    break;
  }
}

/**
 * @brief Answer the peer's REQUEST (after the REQUEST byte): ACCEPTED with the first of its
 *        sets we list, or REJECTED; the server rejects a request that crossed its own.
 */
static void otelnet_charset_answer(otelnet_t *t, const otelnet_charset_t *cs,
                                   const uint8_t *data, size_t len) {
  size_t list = otelnet_charset_list(data, len);

  if (list >= len) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_CHARSET);
  } else {
    uint8_t sep = data[list];
    size_t pos = list + 1U;
    size_t start = 0U;
    size_t n = 0U;
    bool found = false;
    bool any = false;
    /* Crossing requests: the server side rejects the client's (RFC 2066). */
    bool reject = cs->requested && (t->role == OTELNET_ROLE_SERVER);

    while (!found && otelnet_charset_next(data, len, sep, &pos, &start, &n)) {
      any = true;
      found = !reject && otelnet_charset_ours(cs, &data[start], n);
    }
    if (found) {
      (void)otelnet_i_send_sb(t, OTELNET_OPT_CHARSET, OTELNET_CHARSET_ACCEPTED, &data[start], n,
                              true);
      otelnet_i_text_event(t, OTELNET_EV_CHARSET, &data[start], n);
    } else if (any) {
      (void)otelnet_i_send_sb(t, OTELNET_OPT_CHARSET, OTELNET_CHARSET_REJECTED, NULL, 0U, true);
    } else {
      /* A list with no set in it. */
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_CHARSET);
    }
  }
}

/**
 * @brief Where a REQUEST's list starts (its separator), past "[TTABLE]" or "[TTABLE ]" and
 *        its version, which must not be zero.
 * @return The separator's position, or @p len when the REQUEST is malformed.
 */
static size_t otelnet_charset_list(const uint8_t *data, size_t len) {
  size_t list = 0U;

  if (len >= sizeof(s_ttable) && memcmp(data, s_ttable, sizeof(s_ttable)) == 0) {
    size_t close = sizeof(s_ttable);

    if (close < len && data[close] == (uint8_t)' ') {
      close++;
    }
    if (close + 1U < len && data[close] == (uint8_t)']' && data[close + 1U] != 0U) {
      list = close + 2U;
    } else {
      list = len;
    }
  }

  return list;
}

/**
 * @brief The next non-empty set of a list, from @p *pos.
 * @return @c false when there is none.
 */
static bool otelnet_charset_next(const uint8_t *data, size_t len, uint8_t sep, size_t *pos,
                                 size_t *start, size_t *n) {
  bool found = false;

  while (!found && *pos < len) {
    size_t end = *pos;

    while (end < len && data[end] != sep) {
      end++;
    }
    if (end > *pos) {
      found = true;
      *start = *pos;
      *n = end - *pos;
    }
    *pos = end + 1U;
  }

  return found;
}

/** @brief Whether @p name is one of our sets; case does not matter (RFC 2066). */
static bool otelnet_charset_ours(const otelnet_charset_t *cs, const uint8_t *name, size_t len) {
  bool ours = false;

  for (size_t i = 0U; i < cs->count && cs->names != NULL && !ours; i++) {
    const char *set = cs->names[i];
    bool same = (strlen(set) == len);

    for (size_t k = 0U; k < len && same; k++) {
      same = otelnet_charset_lower(name[k]) == otelnet_charset_lower((uint8_t)set[k]);
    }
    ours = same;
  }

  return ours;
}

/** @brief ASCII lower case. */
static uint8_t otelnet_charset_lower(uint8_t c) {
  return ((c >= (uint8_t)'A') && (c <= (uint8_t)'Z')) ? (uint8_t)(c + 32U) : c;
}

/** @brief Our request was refused: it is over, and the handler hears of it (no text). */
static void otelnet_charset_done(otelnet_t *t, otelnet_charset_t *cs) {
  cs->requested = false;
  otelnet_i_text_event(t, OTELNET_EV_CHARSET, NULL, 0U);
}

/*################################### END OF FILE ######################################*/
