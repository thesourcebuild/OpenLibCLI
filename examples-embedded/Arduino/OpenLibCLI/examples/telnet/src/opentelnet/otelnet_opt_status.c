/**
 * @file otelnet_opt_status.c
 * @brief The STATUS option (see otelnet_opt_status.h).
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
#include "otelnet_opt_status.h"

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_status_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_status_send_is(otelnet_t *t);
static void otelnet_status_put_code(otelnet_msg_t *m, uint8_t code);
static bool otelnet_status_code(const uint8_t *data, size_t len, size_t *i, uint8_t *code);
static bool otelnet_status_valid(const uint8_t *data, size_t len, uint16_t *count);
static void otelnet_status_entries(otelnet_t *t, uint8_t *data, size_t len, uint16_t count);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte and SEND. */
const otelnet_option_t otelnet_opt_status = {OTELNET_OPT_STATUS, 2U, NULL, otelnet_status_on_sb,
                                             0U};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_status_request(otelnet_t *t) {
  static const uint8_t send[6] = {OTELNET_CMD_IAC, OTELNET_CMD_SB, OTELNET_OPT_STATUS,
                                  OTELNET_SB_SEND, OTELNET_CMD_IAC, OTELNET_CMD_SE};
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_STATUS)) {
    rc = otelnet_i_send_message(t, send, sizeof(send), false);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief SEND (our side on) or IS (the peer's side on). */
static void otelnet_status_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  if (len == 1U && data[0] == OTELNET_SB_SEND) {
    if (!otelnet_i_sb_local(t, OTELNET_OPT_STATUS)) {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_STATUS);
    } else if (otelnet_i_status_due(t)) {
      otelnet_status_send_is(t);
    } else {
      /* One IS per decoding call: the next would be the same. */
    }
  } else if (len >= 1U && data[0] == OTELNET_SB_IS) {
    uint16_t count = 0U;

    if (!otelnet_i_sb_remote(t, OTELNET_OPT_STATUS)) {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_STATUS);
    } else if (!otelnet_status_valid(&data[1], len - 1U, &count)) {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_STATUS);
    } else {
      otelnet_status_entries(t, &data[1], len - 1U, count);
    }
  } else {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_STATUS);
  }
}

/** @brief IAC SB STATUS IS {WILL x | DO x} IAC SE, from the decoder. */
static void otelnet_status_send_is(otelnet_t *t) {
  static const uint8_t will = OTELNET_CMD_WILL;
  static const uint8_t do_verb = OTELNET_CMD_DO;
  otelnet_msg_t m;

  otelnet_i_msg_begin(&m, t, true);
  otelnet_i_msg_sb_begin(&m, OTELNET_OPT_STATUS);
  otelnet_i_msg_put_byte(&m, OTELNET_SB_IS);
  for (size_t i = 0U; i < t->slots_used; i++) {
    const otelnet_slot_t *slot = &t->mem.slots[i];

    if ((slot->us & OTELNET_Q_STATE) == OTELNET_Q_YES) {
      otelnet_i_msg_put(&m, &will, 1U);
      otelnet_status_put_code(&m, slot->option->code);
    }
    if ((slot->him & OTELNET_Q_STATE) == OTELNET_Q_YES) {
      otelnet_i_msg_put(&m, &do_verb, 1U);
      otelnet_status_put_code(&m, slot->option->code);
    }
  }
  (void)otelnet_i_msg_sb_end(&m);
}

/** @brief An option code in an IS: 255 is doubled as any SB byte is, and 240 (SE) too. */
static void otelnet_status_put_code(otelnet_msg_t *m, uint8_t code) {
  const uint8_t byte = code;

  otelnet_i_msg_put_escaped(m, &byte, 1U);
  if (code == OTELNET_CMD_SE) {
    otelnet_i_msg_put(m, &byte, 1U);
  }
}

/**
 * @brief Read one option code of an IS at @p *i, undoing the SE doubling.
 * @return @c false when the IS ends there or an SE isn't doubled.
 */
static bool otelnet_status_code(const uint8_t *data, size_t len, size_t *i, uint8_t *code) {
  bool ok = (*i < len);

  if (ok) {
    *code = data[*i];
    if (*code == OTELNET_CMD_SE) {
      ok = (*i + 1U < len) && (data[*i + 1U] == OTELNET_CMD_SE);
      *i += 2U;
    } else {
      *i += 1U;
    }
  }

  return ok;
}

/**
 * @brief Check a whole IS (after the IS byte) before any of its events: entries WILL x,
 *        DO x, or SB x params SE, with every SE in a code or a parameter doubled.
 *
 * @param[out] count  The number of entries (at most UINT16_MAX).
 */
static bool otelnet_status_valid(const uint8_t *data, size_t len, uint16_t *count) {
  bool ok = true;
  size_t i = 0U;

  *count = 0U;
  while (ok && i < len) {
    uint8_t verb = data[i];
    uint8_t code = 0U;

    i++;
    ok = (*count < UINT16_MAX);
    (*count)++;
    if (!ok) {
      /* More entries than an event can number. */
    } else if (verb == OTELNET_CMD_WILL || verb == OTELNET_CMD_DO) {
      ok = otelnet_status_code(data, len, &i, &code);
    } else if (verb == OTELNET_CMD_SB) {
      bool found = false;

      ok = otelnet_status_code(data, len, &i, &code);
      while (ok && !found && i < len) {
        if (data[i] != OTELNET_CMD_SE) {
          i++;
        } else if (i + 1U < len && data[i + 1U] == OTELNET_CMD_SE) {
          i += 2U;
        } else {
          found = true;
          i++;
        }
      }
      ok = ok && found;
    } else {
      ok = false;
    }
  }

  return ok;
}

/**
 * @brief One @c OTELNET_EV_STATUS per entry of a checked IS, or one with @c count 0 for an
 *        empty IS. Stops if the handler ends the connection.
 */
static void otelnet_status_entries(otelnet_t *t, uint8_t *data, size_t len, uint16_t count) {
  size_t i = 0U;
  uint16_t index = 0U;

  if (count == 0U) {
    otelnet_event_t ev;

    otelnet_i_event(&ev, OTELNET_EV_STATUS);
    otelnet_i_emit(t, &ev);
  }
  while (i < len && !t->ended) {
    otelnet_event_t ev;
    uint8_t verb = data[i];

    i++;
    otelnet_i_event(&ev, OTELNET_EV_STATUS);
    ev.status.verb = verb;
    ev.status.index = index;
    ev.status.count = count;
    index++;
    (void)otelnet_status_code(data, len, &i, &ev.status.option);
    if (verb == OTELNET_CMD_SB) {
      size_t start = i;
      size_t w = i;
      bool found = false;

      /* The parameters, their doubled SEs undone in place, up to the single SE. */
      while (!found && i < len) {
        if (data[i] != OTELNET_CMD_SE) {
          data[w] = data[i];
          w++;
          i++;
        } else if (i + 1U < len && data[i + 1U] == OTELNET_CMD_SE) {
          data[w] = OTELNET_CMD_SE;
          w++;
          i += 2U;
        } else {
          found = true;
          i++;
        }
      }
      ev.status.sb.ptr = &data[start];
      ev.status.sb.len = w - start;
    }
    otelnet_i_emit(t, &ev);
  }
}

/*################################### END OF FILE ######################################*/
