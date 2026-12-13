/**
 * @file otelnet_opt_environ.c
 * @brief The NEW-ENVIRON and old ENVIRON options (see otelnet_opt_environ.h).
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
#include "otelnet_opt_environ.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

#define OTELNET_ENV_ALL     0xFFU /**< put_all(): variables of both kinds. */
#define OTELNET_ENV_NONE    0xFFU /**< detect(): no type seen yet. */
#define OTELNET_ENV_UNKNOWN 0U    /**< detect(): not decided yet. */
#define OTELNET_ENV_OK      1U    /**< detect(): the peer uses RFC 1408's codes. */
#define OTELNET_ENV_SWAPPED 2U    /**< detect(): the peer swaps VAR and VALUE. */

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_new_environ_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_old_environ_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_new_environ_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_old_environ_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_environ_on_change(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                      bool local, bool on);
static void otelnet_environ_on_sb(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                  uint8_t *data, size_t len);
static void otelnet_environ_answer(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                   uint8_t *data, size_t len);
static void otelnet_environ_receive(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                    uint8_t cmd, uint8_t *data, size_t len);
static void otelnet_environ_events(otelnet_t *t, uint8_t opt, uint8_t cmd, uint8_t *data,
                                   size_t len, bool reversed, uint16_t count);
static bool otelnet_environ_valid(const uint8_t *data, size_t len, bool reversed, bool send,
                                  uint16_t *count);
static bool otelnet_environ_has_value_code(const uint8_t *data, size_t len);
static bool otelnet_environ_detect(const uint8_t *data, size_t len);
static bool otelnet_environ_well_known(const uint8_t *text, size_t len);
static size_t otelnet_environ_unescape(uint8_t *data, size_t len, size_t *r, size_t w);
static uint8_t otelnet_environ_swap(uint8_t code, bool reversed);
static uint8_t otelnet_environ_kind(const otelnet_env_var_t *var);
static bool otelnet_environ_is_type(uint8_t byte);
static const otelnet_env_var_t *otelnet_environ_find(const otelnet_environ_t *env, uint8_t kind,
                                                     const uint8_t *name, size_t len);
static void otelnet_environ_start(otelnet_msg_t *m, uint8_t opt, uint8_t cmd);
static void otelnet_environ_put_all(otelnet_msg_t *m, const otelnet_environ_t *env,
                                    uint8_t kind, bool reversed);
static void otelnet_environ_put_var(otelnet_msg_t *m, const otelnet_env_var_t *var,
                                    bool reversed);
static void otelnet_environ_put_text(otelnet_msg_t *m, const otelnet_bytes_t *text);

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief RFC 1572's well-known variables, which RFC 1571's last test looks for. */
static const char *const s_well_known[] = {"USER", "JOB", "ACCT", "PRINTER", "SYSTEMTYPE",
                                           "DISPLAY"};

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the variables' length has no limit; 32 is a working minimum. */
const otelnet_option_t otelnet_opt_new_environ = {
    OTELNET_OPT_NEW_ENVIRON, 32U, otelnet_new_environ_on_change, otelnet_new_environ_on_sb,
    OTELNET_POLICY_LOCAL};

const otelnet_option_t otelnet_opt_environ = {
    OTELNET_OPT_ENVIRON, 32U, otelnet_old_environ_on_change, otelnet_old_environ_on_sb,
    (uint8_t)(OTELNET_POLICY_LOCAL | OTELNET_POLICY_REMOTE)};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_environ_request(otelnet_t *t, uint8_t opt, const otelnet_env_var_t *list,
                               size_t count) {
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, opt);

  if (slot != NULL && (opt == OTELNET_OPT_NEW_ENVIRON || opt == OTELNET_OPT_ENVIRON) &&
      !t->ended && otelnet_remote_enabled(t, opt) && (list != NULL || count == 0U)) {
    const otelnet_environ_t *env = (const otelnet_environ_t *)slot->state;
    bool reversed = (opt == OTELNET_OPT_ENVIRON) && (env != NULL) && env->reversed;
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_environ_start(&m, opt, OTELNET_SB_SEND);
    for (size_t i = 0U; i < count; i++) {
      uint8_t kind = otelnet_environ_swap(otelnet_environ_kind(&list[i]), reversed);

      otelnet_i_msg_put(&m, &kind, 1U);
      otelnet_environ_put_text(&m, &list[i].name);
    }
    rc = otelnet_i_msg_sb_end(&m);
  }

  return rc;
}

int8_t otelnet_environ_info(otelnet_t *t, uint8_t opt, const otelnet_env_var_t *var) {
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, opt);

  if (slot != NULL && (opt == OTELNET_OPT_NEW_ENVIRON || opt == OTELNET_OPT_ENVIRON) &&
      var != NULL && !t->ended && otelnet_local_enabled(t, opt) &&
      ((const otelnet_environ_t *)slot->state)->is_sent) {
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_environ_start(&m, opt, OTELNET_SB_INFO);
    otelnet_environ_put_var(&m, var,
                            (opt == OTELNET_OPT_ENVIRON) &&
                                ((const otelnet_environ_t *)slot->state)->reversed);
    rc = otelnet_i_msg_sb_end(&m);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* The two options' entry points ------------------------------------------------------*/

static void otelnet_new_environ_on_change(otelnet_t *t, void *state, bool local, bool on) {
  otelnet_environ_on_change(t, OTELNET_OPT_NEW_ENVIRON, (otelnet_environ_t *)state, local, on);
}

static void otelnet_old_environ_on_change(otelnet_t *t, void *state, bool local, bool on) {
  otelnet_environ_on_change(t, OTELNET_OPT_ENVIRON, (otelnet_environ_t *)state, local, on);
}

static void otelnet_new_environ_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  otelnet_environ_on_sb(t, OTELNET_OPT_NEW_ENVIRON, (otelnet_environ_t *)state, data, len);
}

static void otelnet_old_environ_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  otelnet_environ_on_sb(t, OTELNET_OPT_ENVIRON, (otelnet_environ_t *)state, data, len);
}

/* Shared ------------------------------------------------------------------------------*/

/**
 * @brief A side turned on: start afresh (no IS sent, RFC 1408's codes until found
 *        otherwise). The peer's side on: ask for everything; for the old ENVIRON, only
 *        while NEW-ENVIRON doesn't already give it.
 */
static void otelnet_environ_on_change(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                      bool local, bool on) {
  if (on && env != NULL) {
    if (opt == OTELNET_OPT_ENVIRON) {
      env->reversed = false;
    }
    if (local) {
      env->is_sent = false;
    }
  }
  if (!local && on &&
      (opt == OTELNET_OPT_NEW_ENVIRON || !otelnet_remote_enabled(t, OTELNET_OPT_NEW_ENVIRON))) {
    (void)otelnet_i_send_sb(t, opt, OTELNET_SB_SEND, NULL, 0U, true);
  }
}

/** @brief SEND (our side on), or IS and INFO (the peer's side on). */
static void otelnet_environ_on_sb(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                  uint8_t *data, size_t len) {
  if (len >= 1U && data[0] == OTELNET_SB_SEND) {
    if (otelnet_i_sb_local(t, opt)) {
      otelnet_environ_answer(t, opt, env, &data[1], len - 1U);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    }
  } else if (len >= 1U && (data[0] == OTELNET_SB_IS || data[0] == OTELNET_SB_INFO)) {
    if (otelnet_i_sb_remote(t, opt)) {
      otelnet_environ_receive(t, opt, env, data[0], &data[1], len - 1U);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    }
  } else {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, opt);
  }
}

/**
 * @brief Answer a SEND (its list after the SEND byte) with IS, in the order it asks. The
 *        names are unescaped in place as the list is read.
 */
static void otelnet_environ_answer(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                   uint8_t *data, size_t len) {
  bool reversed = (opt == OTELNET_OPT_ENVIRON) && env->reversed;
  uint16_t count = 0U;

  /* RFC 1571: a SEND holds no VALUE, so one means the server swaps VAR and VALUE. */
  if (opt == OTELNET_OPT_ENVIRON && otelnet_environ_has_value_code(data, len)) {
    reversed = true;
  }
  if (!otelnet_environ_valid(data, len, reversed, true, &count)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, opt);
  } else {
    otelnet_msg_t m;
    size_t r = 0U;

    if (opt == OTELNET_OPT_ENVIRON) {
      env->reversed = reversed;
    }
    otelnet_i_msg_begin(&m, t, true);
    otelnet_environ_start(&m, opt, OTELNET_SB_IS);
    if (len == 0U) {
      otelnet_environ_put_all(&m, env, OTELNET_ENV_ALL, reversed);
    }
    while (r < len) {
      uint8_t kind = otelnet_environ_swap(data[r], reversed);
      size_t start = r + 1U;
      size_t end;

      r = start;
      end = otelnet_environ_unescape(data, len, &r, start);
      if (end == start) {
        otelnet_environ_put_all(&m, env, kind, reversed);
      } else {
        const otelnet_env_var_t *var = otelnet_environ_find(env, kind, &data[start], end - start);
        otelnet_env_var_t undefined;

        if (var == NULL) {
          /* Not ours: its type and name with no VALUE, "undefined" (RFC 1572). */
          undefined.kind = kind;
          undefined.name.ptr = &data[start];
          undefined.name.len = end - start;
          undefined.value.ptr = NULL;
          undefined.value.len = 0U;
          undefined.undefined = true;
          var = &undefined;
        }
        otelnet_environ_put_var(&m, var, reversed);
      }
    }
    if (otelnet_i_msg_sb_end(&m) == OTELNET_OK) {
      env->is_sent = true;
    }
  }
}

/** @brief An IS or INFO (after its command byte): checked whole, then its events. */
static void otelnet_environ_receive(otelnet_t *t, uint8_t opt, otelnet_environ_t *env,
                                    uint8_t cmd, uint8_t *data, size_t len) {
  bool reversed = false;
  uint16_t count = 0U;

  if (opt == OTELNET_OPT_ENVIRON) {
    reversed = env->reversed || otelnet_environ_detect(data, len);
  }
  if (!otelnet_environ_valid(data, len, reversed, false, &count)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, opt);
  } else {
    if (opt == OTELNET_OPT_ENVIRON) {
      env->reversed = reversed;
    }
    otelnet_environ_events(t, opt, cmd, data, len, reversed, count);
  }
}

/**
 * @brief One @c OTELNET_EV_ENVIRON per variable of a checked IS or INFO, ESC removed in
 *        place, or one with @c count 0 for an empty one. Stops if the handler ends the
 *        connection.
 */
static void otelnet_environ_events(otelnet_t *t, uint8_t opt, uint8_t cmd, uint8_t *data,
                                   size_t len, bool reversed, uint16_t count) {
  otelnet_event_t ev;
  size_t r = 0U;
  size_t w = 0U;
  uint16_t index = 0U;

  if (count == 0U) {
    otelnet_i_event(&ev, OTELNET_EV_ENVIRON);
    ev.env.option = opt;
    ev.env.cmd = cmd;
    otelnet_i_emit(t, &ev);
  }
  while (r < len && !t->ended) {
    size_t start = w;

    otelnet_i_event(&ev, OTELNET_EV_ENVIRON);
    ev.env.option = opt;
    ev.env.cmd = cmd;
    ev.env.kind = otelnet_environ_swap(data[r], reversed);
    ev.env.index = index;
    ev.env.count = count;
    r++;
    w = otelnet_environ_unescape(data, len, &r, w);
    ev.env.name.ptr = &data[start];
    ev.env.name.len = w - start;
    if (r < len && otelnet_environ_swap(data[r], reversed) == OTELNET_ENV_VALUE) {
      r++;
      start = w;
      w = otelnet_environ_unescape(data, len, &r, w);
      ev.env.has_value = true;
      ev.env.value.ptr = &data[start];
      ev.env.value.len = w - start;
    }
    otelnet_i_emit(t, &ev);
    index++;
  }
}

/**
 * @brief Check a SEND list, or an IS or INFO, read through the swap: types (VAR, USERVAR)
 *        with names, in an IS or INFO each with at most one VALUE; ESC escapes one byte.
 *
 * @param[in]  send   A SEND list: a VALUE isn't allowed.
 * @param[out] count  The number of types (at most UINT16_MAX).
 */
static bool otelnet_environ_valid(const uint8_t *data, size_t len, bool reversed, bool send,
                                  uint16_t *count) {
  bool ok = true;
  bool in_var = false;
  bool in_value = false;
  size_t i = 0U;

  *count = 0U;
  while (ok && i < len) {
    uint8_t code = otelnet_environ_swap(data[i], reversed);

    if (data[i] == OTELNET_ENV_ESC) {
      ok = in_var && (i + 1U < len);
      i += 2U;
    } else if (code == OTELNET_ENV_VAR || code == OTELNET_ENV_USERVAR) {
      ok = (*count < UINT16_MAX);
      (*count)++;
      in_var = true;
      in_value = false;
      i++;
    } else if (code == OTELNET_ENV_VALUE) {
      ok = !send && in_var && !in_value;
      in_value = true;
      i++;
    } else {
      /* A byte of a name or a value: only after a type. */
      ok = in_var;
      i++;
    }
  }

  return ok;
}

/** @brief Whether a SEND list holds the code of VALUE (not escaped). */
static bool otelnet_environ_has_value_code(const uint8_t *data, size_t len) {
  bool found = false;
  size_t i = 0U;

  while (!found && i < len) {
    if (data[i] == OTELNET_ENV_ESC) {
      i += 2U;
    } else {
      found = (data[i] == OTELNET_ENV_VALUE);
      i++;
    }
  }

  return found;
}

/**
 * @brief RFC 1571, section 3: whether the client that sent an old ENVIRON IS or INFO (after
 *        its command byte) swaps VAR and VALUE. The tests in the RFC's order; the first one
 *        that decides wins, and "correct" when none does.
 */
static bool otelnet_environ_detect(const uint8_t *data, size_t len) {
  uint8_t verdict = OTELNET_ENV_UNKNOWN;

  if (len == 0U || data[0] == OTELNET_ENV_VAR) {
    verdict = OTELNET_ENV_OK;
  } else if (data[0] == OTELNET_ENV_VALUE) {
    verdict = OTELNET_ENV_SWAPPED;
  } else {
    /* A USERVAR first: the rest of the block decides. */
  }
  if (verdict == OTELNET_ENV_UNKNOWN) {
    bool two_var = false;
    bool two_value = false;
    bool empty_var = false;
    bool empty_value = false;
    bool known_var = false;
    bool known_value = false;
    size_t vars = 0U;
    size_t values = 0U;
    size_t uservars = 0U;
    uint8_t prev = OTELNET_ENV_NONE;
    size_t start = 0U;
    size_t i = 0U;
    bool done = false;

    while (!done) {
      bool type = false;

      if (i >= len) {
        done = true;
      } else if (data[i] == OTELNET_ENV_ESC) {
        i += 2U;
      } else if (otelnet_environ_is_type(data[i])) {
        type = true;
      } else {
        i++;
      }
      if (done || type) {
        /* The text of the previous code ends here. */
        size_t end = (i < len) ? i : len;

        if (prev == OTELNET_ENV_VAR) {
          empty_var = empty_var || (end == start);
          known_var = known_var || otelnet_environ_well_known(&data[start], end - start);
        } else if (prev == OTELNET_ENV_VALUE) {
          empty_value = empty_value || (end == start);
          known_value = known_value || otelnet_environ_well_known(&data[start], end - start);
        } else {
          /* No code yet, or a USERVAR: no test reads its text. */
        }
      }
      if (type) {
        uint8_t code = data[i];

        two_var = two_var || (prev == OTELNET_ENV_VAR && code == OTELNET_ENV_VAR);
        two_value = two_value || (prev == OTELNET_ENV_VALUE && code == OTELNET_ENV_VALUE);
        if (code == OTELNET_ENV_VAR) {
          vars++;
        } else if (code == OTELNET_ENV_VALUE) {
          values++;
        } else if (prev != OTELNET_ENV_USERVAR) {
          /* USERVARs in a row count as one. */
          uservars++;
        } else {
          /* Another USERVAR in a row. */
        }
        prev = code;
        i++;
        start = i;
      }
    }
    if (two_var) {
      verdict = OTELNET_ENV_OK;
    } else if (two_value) {
      verdict = OTELNET_ENV_SWAPPED;
    } else if (empty_value) {
      verdict = OTELNET_ENV_OK;
    } else if (empty_var) {
      verdict = OTELNET_ENV_SWAPPED;
    } else if (vars + uservars == values) {
      verdict = OTELNET_ENV_OK;
    } else if (values + uservars == vars) {
      verdict = OTELNET_ENV_SWAPPED;
    } else if (known_var) {
      verdict = OTELNET_ENV_OK;
    } else if (known_value) {
      verdict = OTELNET_ENV_SWAPPED;
    } else {
      verdict = OTELNET_ENV_OK;
    }
  }

  return (verdict == OTELNET_ENV_SWAPPED);
}

/** @brief Whether @p text is one of RFC 1572's well-known variable names. */
static bool otelnet_environ_well_known(const uint8_t *text, size_t len) {
  bool known = false;

  for (size_t k = 0U; k < (sizeof(s_well_known) / sizeof(s_well_known[0])) && !known; k++) {
    size_t n = strlen(s_well_known[k]);

    known = (n == len) && (memcmp(text, s_well_known[k], n) == 0);
  }

  return known;
}

/**
 * @brief Copy a name or a value from @p *r to @p w, removing ESC, up to the next code or the
 *        end. @p w never passes @p *r, so the copy is in place.
 * @return The write position after it.
 */
static size_t otelnet_environ_unescape(uint8_t *data, size_t len, size_t *r, size_t w) {
  size_t out = w;
  bool end = false;

  while (!end && *r < len) {
    uint8_t byte = data[*r];

    if (byte == OTELNET_ENV_ESC && *r + 1U < len) {
      data[out] = data[*r + 1U];
      out++;
      *r += 2U;
    } else if (otelnet_environ_is_type(byte)) {
      end = true;
    } else {
      data[out] = byte;
      out++;
      (*r)++;
    }
  }

  return out;
}

/** @brief A code as the peer means it: VAR and VALUE swap places when @p reversed. */
static uint8_t otelnet_environ_swap(uint8_t code, bool reversed) {
  uint8_t out = code;

  if (reversed && code == OTELNET_ENV_VAR) {
    out = OTELNET_ENV_VALUE;
  } else if (reversed && code == OTELNET_ENV_VALUE) {
    out = OTELNET_ENV_VAR;
  } else {
    /* ESC, USERVAR and text never swap. */
  }

  return out;
}

/** @brief A variable's type on the wire: USERVAR, or VAR for anything else. */
static uint8_t otelnet_environ_kind(const otelnet_env_var_t *var) {
  return (var->kind == OTELNET_ENV_USERVAR) ? OTELNET_ENV_USERVAR : OTELNET_ENV_VAR;
}

/** @brief Whether @p byte is a code that ends a name or a value: VAR, VALUE or USERVAR. */
static bool otelnet_environ_is_type(uint8_t byte) {
  return (byte == OTELNET_ENV_VAR) || (byte == OTELNET_ENV_VALUE) ||
         (byte == OTELNET_ENV_USERVAR);
}

/** @brief Our first variable of @p kind named @p name, or NULL. */
static const otelnet_env_var_t *otelnet_environ_find(const otelnet_environ_t *env, uint8_t kind,
                                                     const uint8_t *name, size_t len) {
  const otelnet_env_var_t *found = NULL;

  for (size_t i = 0U; i < env->count && found == NULL && env->vars != NULL; i++) {
    const otelnet_env_var_t *var = &env->vars[i];

    if (otelnet_environ_kind(var) == kind && var->name.len == len &&
        (len == 0U || memcmp(var->name.ptr, name, len) == 0)) {
      found = var;
    }
  }

  return found;
}

/** @brief IAC SB opt cmd. */
static void otelnet_environ_start(otelnet_msg_t *m, uint8_t opt, uint8_t cmd) {
  otelnet_i_msg_sb_begin(m, opt);
  otelnet_i_msg_put_byte(m, cmd);
}

/** @brief Our variables of @p kind (@c OTELNET_ENV_ALL: every one), in their order. */
static void otelnet_environ_put_all(otelnet_msg_t *m, const otelnet_environ_t *env,
                                    uint8_t kind, bool reversed) {
  for (size_t i = 0U; i < env->count && env->vars != NULL; i++) {
    if (kind == OTELNET_ENV_ALL || otelnet_environ_kind(&env->vars[i]) == kind) {
      otelnet_environ_put_var(m, &env->vars[i], reversed);
    }
  }
}

/** @brief type name [VALUE value]. */
static void otelnet_environ_put_var(otelnet_msg_t *m, const otelnet_env_var_t *var,
                                    bool reversed) {
  uint8_t code = otelnet_environ_swap(otelnet_environ_kind(var), reversed);

  otelnet_i_msg_put(m, &code, 1U);
  otelnet_environ_put_text(m, &var->name);
  if (!var->undefined) {
    code = otelnet_environ_swap(OTELNET_ENV_VALUE, reversed);
    otelnet_i_msg_put(m, &code, 1U);
    otelnet_environ_put_text(m, &var->value);
  }
}

/** @brief A name or a value: bytes 0..3 after an ESC, 255 doubled. */
static void otelnet_environ_put_text(otelnet_msg_t *m, const otelnet_bytes_t *text) {
  static const uint8_t esc = OTELNET_ENV_ESC;
  size_t start = 0U;

  for (size_t i = 0U; i < text->len; i++) {
    if (text->ptr[i] <= OTELNET_ENV_USERVAR) {
      otelnet_i_msg_put_escaped(m, &text->ptr[start], i - start);
      otelnet_i_msg_put(m, &esc, 1U);
      otelnet_i_msg_put(m, &text->ptr[i], 1U);
      start = i + 1U;
    }
  }
  if (start < text->len) {
    otelnet_i_msg_put_escaped(m, &text->ptr[start], text->len - start);
  }
}

/*################################### END OF FILE ######################################*/
