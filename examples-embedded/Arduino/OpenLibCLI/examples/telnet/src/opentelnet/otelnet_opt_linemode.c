/**
 * @file otelnet_opt_linemode.c
 * @brief The LINEMODE option (see otelnet_opt_linemode.h).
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
#include "otelnet_opt_linemode.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief The modifier bits a character keeps: its level and flags, without ACK. */
#define OTELNET_SLC_SETTING ((uint8_t)(OTELNET_SLC_LEVELBITS | OTELNET_SLC_FLUSHIN | \
                                       OTELNET_SLC_FLUSHOUT))

/*=======================================================================================
 * Private Types
 *=======================================================================================*/

/** @brief A trapped signal: its SLC function and its command. */
typedef struct {
  uint8_t function;
  uint8_t command;
} otelnet_lm_trap_t;

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_linemode_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_linemode_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_linemode_open(otelnet_t *t, otelnet_linemode_t *lm);
static void otelnet_linemode_mode_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                     const uint8_t *data, size_t len);
static void otelnet_linemode_slc_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                    uint8_t *data, size_t len);
static bool otelnet_linemode_slc_one(otelnet_linemode_t *lm, bool client, uint8_t *triplet);
static void otelnet_linemode_forward_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                        const uint8_t *data, size_t len);
static otelnet_slc_t otelnet_linemode_cap(const otelnet_linemode_t *lm, uint8_t function);
static bool otelnet_linemode_slc_ok(uint8_t function, uint8_t flags);
static int8_t otelnet_linemode_send_mode(otelnet_t *t, uint8_t mode, bool decoder);
static int8_t otelnet_linemode_send_slc(otelnet_t *t, const uint8_t *triplets, size_t len,
                                        const otelnet_linemode_t *all, bool decoder);
static void otelnet_linemode_mode_event(otelnet_t *t, uint8_t mode);
static void otelnet_linemode_forward_event(otelnet_t *t, bool forward);
static otelnet_linemode_t *otelnet_linemode_state(const otelnet_t *t);

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief The signals TRAPSIG maps (RFC 1184, 2.2). */
static const otelnet_lm_trap_t s_traps[] = {
    {OTELNET_SLC_IP, OTELNET_CMD_IP},       {OTELNET_SLC_BRK, OTELNET_CMD_BRK},
    {OTELNET_SLC_AYT, OTELNET_CMD_AYT},     {OTELNET_SLC_ABORT, OTELNET_CMD_ABORT},
    {OTELNET_SLC_EOF, OTELNET_CMD_EOF},     {OTELNET_SLC_SUSP, OTELNET_CMD_SUSP},
};

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte, SLC and a triplet for each of the 30 functions. */
const otelnet_option_t otelnet_opt_linemode = {
    OTELNET_OPT_LINEMODE, 2U + (3U * OTELNET_SLC_COUNT), otelnet_linemode_on_change,
    otelnet_linemode_on_sb, (uint8_t)(OTELNET_POLICY_LOCAL | OTELNET_POLICY_REMOTE)};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_linemode_set_mode(otelnet_t *t, uint8_t mode) {
  int8_t rc = OTELNET_ERR;
  otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && !t->ended && (mode & OTELNET_LM_MODE_KNOWN) == mode) {
    rc = OTELNET_OK;
    if (otelnet_local_enabled(t, OTELNET_OPT_LINEMODE)) {
      /* The client switches as it asks: the server's acknowledgement is then the mode in
       * effect, which the client ignores (RFC 1184, 2.2). */
      rc = otelnet_linemode_send_mode(t, mode, false);
      if (rc == OTELNET_OK) {
        lm->current = mode;
      }
    } else {
      lm->mode = mode;
      if (otelnet_remote_enabled(t, OTELNET_OPT_LINEMODE) && mode != lm->current) {
        rc = otelnet_linemode_send_mode(t, mode, false);
      }
    }
  }

  return rc;
}

uint8_t otelnet_linemode_mode(const otelnet_t *t) {
  uint8_t mode = 0U;
  const otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && (otelnet_local_enabled(t, OTELNET_OPT_LINEMODE) ||
                     otelnet_remote_enabled(t, OTELNET_OPT_LINEMODE))) {
    mode = lm->current;
  }

  return mode;
}

int8_t otelnet_linemode_set_slc(otelnet_t *t, uint8_t function, uint8_t flags, uint8_t value) {
  int8_t rc = OTELNET_ERR;
  otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && !t->ended && function >= 1U && function <= OTELNET_SLC_COUNT &&
      (flags & OTELNET_SLC_SETTING) == flags && otelnet_linemode_slc_ok(function, flags) &&
      (otelnet_local_enabled(t, OTELNET_OPT_LINEMODE) ||
       otelnet_remote_enabled(t, OTELNET_OPT_LINEMODE))) {
    uint8_t triplet[3];

    triplet[0] = function;
    triplet[1] = flags;
    triplet[2] = value;
    rc = otelnet_linemode_send_slc(t, triplet, sizeof(triplet), NULL, false);
    if (rc == OTELNET_OK) {
      lm->table[function - 1U].flags = flags;
      lm->table[function - 1U].value = value;
    }
  }

  return rc;
}

int8_t otelnet_linemode_get_slc(const otelnet_t *t, uint8_t function, uint8_t *flags,
                                uint8_t *value) {
  int8_t rc = OTELNET_ERR;
  const otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && flags != NULL && value != NULL && function >= 1U &&
      function <= OTELNET_SLC_COUNT &&
      (otelnet_local_enabled(t, OTELNET_OPT_LINEMODE) ||
       otelnet_remote_enabled(t, OTELNET_OPT_LINEMODE))) {
    *flags = lm->table[function - 1U].flags;
    *value = lm->table[function - 1U].value;
    rc = OTELNET_OK;
  }

  return rc;
}

int8_t otelnet_linemode_import(otelnet_t *t, bool defaults) {
  int8_t rc = OTELNET_ERR;

  if (otelnet_linemode_state(t) != NULL && !t->ended &&
      otelnet_local_enabled(t, OTELNET_OPT_LINEMODE)) {
    uint8_t triplet[3];

    triplet[0] = 0U;
    triplet[1] = defaults ? OTELNET_SLC_DEFAULT : OTELNET_SLC_VALUE;
    triplet[2] = 0U;
    rc = otelnet_linemode_send_slc(t, triplet, sizeof(triplet), NULL, false);
  }

  return rc;
}

int8_t otelnet_linemode_forwardmask(otelnet_t *t, const uint8_t *mask, size_t len) {
  int8_t rc = OTELNET_ERR;
  otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_LINEMODE) &&
      len <= OTELNET_LM_FORWARDMASK_SIZE && (mask != NULL || len == 0U)) {
    uint8_t head[2];

    head[0] = (len > 0U) ? OTELNET_CMD_DO : OTELNET_CMD_DONT;
    head[1] = OTELNET_LM_FORWARDMASK;
    if (len > 0U) {
      uint8_t body[1U + OTELNET_LM_FORWARDMASK_SIZE];

      body[0] = OTELNET_LM_FORWARDMASK;
      (void)memcpy(&body[1], mask, len);
      rc = otelnet_i_send_sb(t, OTELNET_OPT_LINEMODE, head[0], body, 1U + len, false);
    } else {
      rc = otelnet_i_send_sb(t, OTELNET_OPT_LINEMODE, head[0], &head[1], 1U, false);
      if (rc == OTELNET_OK) {
        lm->forward = false;
      }
    }
  }

  return rc;
}

bool otelnet_linemode_forwards(const otelnet_t *t, uint8_t ch) {
  bool forward = false;
  const otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && otelnet_local_enabled(t, OTELNET_OPT_LINEMODE)) {
    if (lm->forward && (ch < 128U || t->bin_tx)) {
      forward = (lm->forwardmask[ch / 8U] & (uint8_t)(0x80U >> (ch % 8U))) != 0U;
    }
    for (uint8_t f = OTELNET_SLC_FORW1; f <= OTELNET_SLC_FORW2 && !forward; f++) {
      uint8_t level = (uint8_t)(lm->table[f - 1U].flags & OTELNET_SLC_LEVELBITS);

      forward = (level == OTELNET_SLC_VALUE || level == OTELNET_SLC_CANTCHANGE) &&
                lm->table[f - 1U].value == ch;
    }
  }

  return forward;
}

uint8_t otelnet_linemode_trap(const otelnet_t *t, uint8_t key, uint8_t *flags) {
  uint8_t command = 0U;
  const otelnet_linemode_t *lm = otelnet_linemode_state(t);

  if (lm != NULL && otelnet_local_enabled(t, OTELNET_OPT_LINEMODE) &&
      (lm->current & OTELNET_LM_MODE_TRAPSIG) != 0U) {
    for (size_t i = 0U; i < (sizeof(s_traps) / sizeof(s_traps[0])) && command == 0U; i++) {
      const otelnet_slc_t *slc = &lm->table[s_traps[i].function - 1U];
      uint8_t level = (uint8_t)(slc->flags & OTELNET_SLC_LEVELBITS);

      if ((level == OTELNET_SLC_VALUE || level == OTELNET_SLC_CANTCHANGE) && slc->value == key) {
        command = s_traps[i].command;
        if (flags != NULL) {
          *flags = slc->flags;
        }
      }
    }
  }

  return command;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief A side on: start from RFC 1184's defaults (MODE 0, no forward mask), ask for
 *        TOGGLE-FLOW-CONTROL with it, and open: the client sends its characters, the server
 *        its mode. The client starts from its own characters, which it exports. The server
 *        starts each function it has a character for at NOSUPPORT, the default (RFC 1184, 3),
 *        until the client asks for its characters or sets one: a client that leaves a
 *        function out of its export doesn't have it, so the server mustn't claim it either.
 */
static void otelnet_linemode_on_change(otelnet_t *t, void *state, bool local, bool on) {
  otelnet_linemode_t *lm = (otelnet_linemode_t *)state;

  if (on) {
    lm->current = 0U;
    lm->forward = false;
    (void)memset(lm->forwardmask, 0, sizeof(lm->forwardmask));
    for (uint8_t f = 1U; f <= OTELNET_SLC_COUNT; f++) {
      otelnet_slc_t cap = otelnet_linemode_cap(lm, f);

      if (!local && (cap.flags & OTELNET_SLC_LEVELBITS) != OTELNET_SLC_DEFAULT) {
        cap.flags = OTELNET_SLC_NOSUPPORT;
        cap.value = 0U;
      }
      lm->table[f - 1U] = cap;
    }
    (void)otelnet_i_request(t, OTELNET_OPT_LFLOW, local, true);
    if (local) {
      otelnet_linemode_open(t, lm);
    } else if (lm->mode != 0U) {
      (void)otelnet_linemode_send_mode(t, lm->mode, true);
    } else {
      /* MODE 0 is already the default. */
    }
  }
}

/**
 * @brief The client's opening: export its characters, every function with NOSUPPORT ones
 *        included ("what all the special characters should be set to", 2.4), so the server
 *        keeps none we don't have; or import the server's (5.5).
 */
static void otelnet_linemode_open(otelnet_t *t, otelnet_linemode_t *lm) {
  uint8_t triplets[3U * OTELNET_SLC_COUNT];
  size_t n = 0U;

  if (lm->slc != NULL) {
    for (uint8_t f = 1U; f <= OTELNET_SLC_COUNT; f++) {
      const otelnet_slc_t *slc = &lm->table[f - 1U];

      triplets[n] = f;
      triplets[n + 1U] = slc->flags;
      triplets[n + 2U] = slc->value;
      n += 3U;
    }
  }
  if (n == 0U) {
    /* Nothing of our own: 0 SLC_DEFAULT 0, the server's defaults. */
    triplets[0] = 0U;
    triplets[1] = OTELNET_SLC_DEFAULT;
    triplets[2] = 0U;
    n = 3U;
  }
  if (!t->ended) {
    (void)otelnet_linemode_send_slc(t, triplets, n, NULL, true);
  }
}

/** @brief MODE, SLC or FORWARDMASK, by the side we are (the client: our side is on). */
static void otelnet_linemode_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  otelnet_linemode_t *lm = (otelnet_linemode_t *)state;
  bool client = otelnet_i_sb_local(t, OTELNET_OPT_LINEMODE);
  bool server = false;
  uint8_t what = (len > 0U) ? data[0] : 0U;

  if (!client) {
    server = otelnet_i_sb_remote(t, OTELNET_OPT_LINEMODE);
  }
  if (!client && !server) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_LINEMODE);
  } else if (what == OTELNET_LM_MODE) {
    otelnet_linemode_mode_in(t, lm, client, data, len);
  } else if (what == OTELNET_LM_SLC) {
    otelnet_linemode_slc_in(t, lm, client, &data[1], len - 1U);
  } else if (what >= OTELNET_CMD_WILL && what <= OTELNET_CMD_DONT) {
    otelnet_linemode_forward_in(t, lm, client, data, len);
  } else {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
  }
}

/**
 * @brief MODE (RFC 1184, 2.2). A mode in effect is ignored. The client takes a new one,
 *        acknowledges it (dropping bits it doesn't know) and ignores acknowledgements; the
 *        server agrees to the client's request and switches on its acknowledgement.
 */
static void otelnet_linemode_mode_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                     const uint8_t *data, size_t len) {
  if (len != 2U) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
  } else {
    bool ack = (data[1] & OTELNET_LM_MODE_ACK) != 0U;
    /* The mode asked for, ACK aside (lm->current never holds ACK). */
    bool in_effect = (uint8_t)(data[1] | OTELNET_LM_MODE_ACK) ==
                     (uint8_t)(lm->current | OTELNET_LM_MODE_ACK);
    uint8_t mode = (uint8_t)(data[1] & OTELNET_LM_MODE_KNOWN);
    bool changed = (mode != lm->current);

    if (in_effect || (ack && client)) {
      /* Already in effect; or an acknowledgement, which the client ignores. */
    } else if (ack) {
      /* The client's acknowledgement: the server switches. */
      if (changed) {
        lm->current = mode;
        otelnet_linemode_mode_event(t, mode);
      }
    } else {
      lm->current = mode;
      (void)otelnet_linemode_send_mode(t, (uint8_t)(mode | OTELNET_LM_MODE_ACK), true);
      if (changed) {
        otelnet_linemode_mode_event(t, mode);
      }
    }
  }
}

/**
 * @brief SLC (after the SLC byte): every triplet decided, the answers written in place over
 *        the triplets already read and sent as one SLC, then an event for each character
 *        that changed.
 */
static void otelnet_linemode_slc_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                    uint8_t *data, size_t len) {
  if ((len % 3U) != 0U) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
  } else {
    otelnet_slc_t before[OTELNET_SLC_COUNT];
    size_t w = 0U;
    bool all = false;
    bool bad = false;

    (void)memcpy(before, lm->table, sizeof(before));
    for (size_t i = 0U; i < len; i += 3U) {
      uint8_t level = (uint8_t)(data[i + 1U] & OTELNET_SLC_LEVELBITS);

      if (data[i] != 0U) {
        if (otelnet_linemode_slc_one(lm, client, &data[i])) {
          (void)memmove(&data[w], &data[i], 3U);
          w += 3U;
        }
      } else if (client || (data[i + 1U] & OTELNET_SLC_ACK) != 0U ||
                 (level != OTELNET_SLC_DEFAULT && level != OTELNET_SLC_VALUE)) {
        /* Only the client asks for the server's characters (RFC 1184, 2.4). */
        bad = true;
      } else {
        if (level == OTELNET_SLC_DEFAULT) {
          for (uint8_t f = 1U; f <= OTELNET_SLC_COUNT; f++) {
            lm->table[f - 1U] = otelnet_linemode_cap(lm, f);
          }
        }
        all = true;
      }
    }
    if (w > 0U || all) {
      (void)otelnet_linemode_send_slc(t, data, w, all ? lm : NULL, true);
    }
    if (bad) {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
    }
    for (uint8_t f = 1U; f <= OTELNET_SLC_COUNT && !t->ended; f++) {
      const otelnet_slc_t *now = &lm->table[f - 1U];

      if (now->flags != before[f - 1U].flags || now->value != before[f - 1U].value) {
        otelnet_event_t ev;

        otelnet_i_event(&ev, OTELNET_EV_LINEMODE);
        ev.linemode.what = OTELNET_LM_SLC;
        ev.linemode.function = f;
        ev.linemode.flags = now->flags;
        ev.linemode.value = now->value;
        otelnet_i_emit(t, &ev);
      }
    }
  }
}

/**
 * @brief Decide one triplet (function 1..255) by RFC 1184's rules (5.5 and the table of
 *        5.9), rewriting it in place as the answer.
 *
 * - The setting in effect is ignored (rule 1). An acknowledgement is never answered; the
 *   client takes it, at any level, and the server ignores it (rule 2): when both change a
 *   character at once, they "settle on the clients requested value", which the server's
 *   acknowledgement carries.
 * - Otherwise we agree (the same, with ACK), or answer what we can do at a lower level:
 *   our own value, or NOSUPPORT (rules 3 and 4). A function above 30 is NOSUPPORT.
 *
 * @return @c true when @p triplet now holds an answer to send.
 */
static bool otelnet_linemode_slc_one(otelnet_linemode_t *lm, bool client, uint8_t *triplet) {
  bool answer = false;
  uint8_t f = triplet[0];
  uint8_t setting = (uint8_t)(triplet[1] & OTELNET_SLC_SETTING);
  uint8_t level = (uint8_t)(triplet[1] & OTELNET_SLC_LEVELBITS);
  bool ack = (triplet[1] & OTELNET_SLC_ACK) != 0U;
  uint8_t value = triplet[2];

  if (f > OTELNET_SLC_COUNT) {
    if (!ack && level != OTELNET_SLC_NOSUPPORT) {
      triplet[1] = OTELNET_SLC_NOSUPPORT;
      triplet[2] = 0U;
      answer = true;
    }
  } else {
    otelnet_slc_t *now = &lm->table[f - 1U];
    bool any_value = (level == OTELNET_SLC_NOSUPPORT || level == OTELNET_SLC_DEFAULT);

    if (now->flags == setting && (any_value || now->value == value)) {
      /* Rule 1: the setting in effect. */
    } else if (ack) {
      if (client) {
        now->flags = setting;
        now->value = value;
      }
    } else {
      otelnet_slc_t cap = otelnet_linemode_cap(lm, f);
      uint8_t ours = (uint8_t)(cap.flags & OTELNET_SLC_LEVELBITS);
      bool open = (ours == OTELNET_SLC_VALUE || ours == OTELNET_SLC_DEFAULT);
      bool agree = false;
      bool own = false;

      if (level == OTELNET_SLC_NOSUPPORT) {
        agree = true;
      } else if (level == OTELNET_SLC_DEFAULT) {
        /* "Use your default": ours, or NOSUPPORT when we have none. */
        own = (ours != OTELNET_SLC_DEFAULT);
      } else if (open) {
        agree = true;
      } else if (ours == OTELNET_SLC_CANTCHANGE) {
        agree = (cap.value == value);
        own = !agree && (level == OTELNET_SLC_VALUE);
      } else {
        /* We don't support it: NOSUPPORT. */
      }
      if (agree) {
        now->flags = setting;
        now->value = value;
        triplet[1] = (uint8_t)(setting | OTELNET_SLC_ACK);
      } else if (own) {
        *now = cap;
        triplet[1] = cap.flags;
        triplet[2] = cap.value;
      } else {
        now->flags = OTELNET_SLC_NOSUPPORT;
        now->value = 0U;
        triplet[1] = OTELNET_SLC_NOSUPPORT;
        triplet[2] = 0U;
      }
      answer = true;
    }
  }

  return answer;
}

/**
 * @brief DO / DONT FORWARDMASK (to the client) or WILL / WONT FORWARDMASK (to the server;
 *        RFC 1184, 2.3 and 5.7). The client agrees to every mask.
 */
static void otelnet_linemode_forward_in(otelnet_t *t, otelnet_linemode_t *lm, bool client,
                                        const uint8_t *data, size_t len) {
  static const uint8_t will[1] = {OTELNET_LM_FORWARDMASK};
  uint8_t verb = data[0];
  bool to_client = (verb == OTELNET_CMD_DO || verb == OTELNET_CMD_DONT);

  if (len < 2U || data[1] != OTELNET_LM_FORWARDMASK) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
  } else if (to_client != client) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_LINEMODE);
  } else if (verb == OTELNET_CMD_DO) {
    if (len - 2U > OTELNET_LM_FORWARDMASK_SIZE) {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
    } else {
      (void)memset(lm->forwardmask, 0, sizeof(lm->forwardmask));
      (void)memcpy(lm->forwardmask, &data[2], len - 2U);
      lm->forward = true;
      (void)otelnet_i_send_sb(t, OTELNET_OPT_LINEMODE, OTELNET_CMD_WILL, will, sizeof(will),
                              true);
      otelnet_linemode_forward_event(t, true);
    }
  } else if (len != 2U) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_LINEMODE);
  } else if (verb == OTELNET_CMD_DONT) {
    (void)memset(lm->forwardmask, 0, sizeof(lm->forwardmask));
    lm->forward = false;
    otelnet_linemode_forward_event(t, false);
  } else {
    lm->forward = (verb == OTELNET_CMD_WILL);
    otelnet_linemode_forward_event(t, lm->forward);
  }
}

/**
 * @brief What we can do for a function: SYNCH and AO never (they need the Synch), else our
 *        own character, or DEFAULT (we agree to the peer's) when we have none.
 */
static otelnet_slc_t otelnet_linemode_cap(const otelnet_linemode_t *lm, uint8_t function) {
  otelnet_slc_t cap;

  cap.flags = OTELNET_SLC_DEFAULT;
  cap.value = 0U;
  if (!otelnet_linemode_slc_ok(function, OTELNET_SLC_DEFAULT)) {
    cap.flags = OTELNET_SLC_NOSUPPORT;
  } else if (lm->slc != NULL) {
    cap.flags = (uint8_t)(lm->slc[function - 1U].flags & OTELNET_SLC_SETTING);
    cap.value = lm->slc[function - 1U].value;
  } else {
    /* None of our own. */
  }

  return cap;
}

/** @brief Whether a character may be set at @p flags' level: SYNCH and AO only NOSUPPORT. */
static bool otelnet_linemode_slc_ok(uint8_t function, uint8_t flags) {
  return ((function != OTELNET_SLC_SYNCH) && (function != OTELNET_SLC_AO)) ||
         ((flags & OTELNET_SLC_LEVELBITS) == OTELNET_SLC_NOSUPPORT);
}

/** @brief IAC SB LINEMODE MODE mode IAC SE. */
static int8_t otelnet_linemode_send_mode(otelnet_t *t, uint8_t mode, bool decoder) {
  return otelnet_i_send_sb(t, OTELNET_OPT_LINEMODE, OTELNET_LM_MODE, &mode, 1U, decoder);
}

/**
 * @brief IAC SB LINEMODE SLC triplets IAC SE; with @p all, every character of its table
 *        after them.
 */
static int8_t otelnet_linemode_send_slc(otelnet_t *t, const uint8_t *triplets, size_t len,
                                        const otelnet_linemode_t *all, bool decoder) {
  otelnet_msg_t m;

  otelnet_i_msg_begin(&m, t, decoder);
  otelnet_i_msg_sb_begin(&m, OTELNET_OPT_LINEMODE);
  otelnet_i_msg_put_byte(&m, OTELNET_LM_SLC);
  otelnet_i_msg_put_escaped(&m, triplets, len);
  for (uint8_t f = 1U; all != NULL && f <= OTELNET_SLC_COUNT; f++) {
    uint8_t triplet[3];

    triplet[0] = f;
    triplet[1] = all->table[f - 1U].flags;
    triplet[2] = all->table[f - 1U].value;
    otelnet_i_msg_put_escaped(&m, triplet, sizeof(triplet));
  }
  return otelnet_i_msg_sb_end(&m);
}

/** @brief Raise @c OTELNET_EV_LINEMODE (MODE). */
static void otelnet_linemode_mode_event(otelnet_t *t, uint8_t mode) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_LINEMODE);
  ev.linemode.what = OTELNET_LM_MODE;
  ev.linemode.mode = mode;
  otelnet_i_emit(t, &ev);
}

/** @brief Raise @c OTELNET_EV_LINEMODE (FORWARDMASK). */
static void otelnet_linemode_forward_event(otelnet_t *t, bool forward) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_LINEMODE);
  ev.linemode.what = OTELNET_LM_FORWARDMASK;
  ev.linemode.forward = forward;
  otelnet_i_emit(t, &ev);
}

/** @brief The LINEMODE state of a connection that registered it, or NULL. */
static otelnet_linemode_t *otelnet_linemode_state(const otelnet_t *t) {
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_LINEMODE);

  return (slot != NULL) ? (otelnet_linemode_t *)slot->state : NULL;
}

/*################################### END OF FILE ######################################*/
