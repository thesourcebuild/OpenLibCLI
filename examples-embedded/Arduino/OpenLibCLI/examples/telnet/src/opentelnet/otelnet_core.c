/**
 * @file otelnet_core.c
 * @brief The Telnet protocol engine (see otelnet_core.h): the decoder, RFC 1143
 *        negotiation, subnegotiation framing and the output.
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

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

#define OTELNET_ST_DATA   0U /**< Data, or the start of a command. */
#define OTELNET_ST_IAC    1U /**< IAC received: the command byte comes next. */
#define OTELNET_ST_VERB   2U /**< WILL / WONT / DO / DONT received: the option comes next. */
#define OTELNET_ST_SB     3U /**< Inside a subnegotiation. */
#define OTELNET_ST_SB_IAC 4U /**< IAC inside a subnegotiation. */
#define OTELNET_ST_CR     5U /**< CR received with text input on: LF or NUL may follow. */

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief Warning names, by code. */
static const char *const s_warning_names[] = {
    OTELNET_UNASSIGNED, "NEGOTIATION", "SB_TOO_LONG",     "SB_GIVEN_UP", "SB_CUT",
    "SB_NOT_ON",        "SB_MALFORMED", "UNKNOWN_COMMAND", "OUT_OF_TURN",
};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_begin_call(otelnet_t *t);
static void otelnet_receive(otelnet_t *t);
static bool otelnet_decode_next(otelnet_t *t, uint8_t *out);
static bool otelnet_process_byte(otelnet_t *t, uint8_t byte, uint8_t *out);
static bool otelnet_command(otelnet_t *t, uint8_t byte, uint8_t *out);
static void otelnet_command_event(otelnet_t *t, uint8_t cmd);
static void otelnet_warn_no_option(otelnet_t *t, otelnet_warning_t code);
static void otelnet_sb_byte(otelnet_t *t, uint8_t byte);
static void otelnet_sb_end(otelnet_t *t);
static void otelnet_negotiation(otelnet_t *t, uint8_t verb, uint8_t opt);
static void otelnet_one_shot(otelnet_t *t, uint8_t verb, uint8_t opt);
static void otelnet_q_received(otelnet_t *t, otelnet_slot_t *slot, bool local, bool want_on);
static void otelnet_q_set(otelnet_t *t, otelnet_slot_t *slot, bool local, uint8_t q);
static void otelnet_q_settled(otelnet_t *t, otelnet_slot_t *slot, bool local, bool refused);
static void otelnet_reply(otelnet_t *t, uint8_t verb, uint8_t opt);
static int8_t otelnet_request(otelnet_t *t, uint8_t opt, bool local, bool on, bool decoder);
static bool otelnet_is_data_ahead(const otelnet_t *t);
static bool otelnet_sb_side_on(const otelnet_t *t, uint8_t q);
static bool otelnet_sb_take(otelnet_t *t, otelnet_slot_t *slot, bool local);
static void otelnet_tx_put(otelnet_msg_t *m, const uint8_t *buf, size_t len);
static void otelnet_tx_send(otelnet_msg_t *m);
static void otelnet_write_run(otelnet_msg_t *m, const uint8_t *buf, size_t len);
static void otelnet_put_data(otelnet_msg_t *m, const uint8_t *buf, size_t len);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_init(otelnet_t *t, const otelnet_io_t *io, const otelnet_mem_t *mem) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && io != NULL && mem != NULL && io->recv != NULL && io->send != NULL &&
      mem->rx != NULL && mem->rx_size > 0U && mem->sb != NULL && mem->sb_size > 0U &&
      (mem->slots != NULL || mem->slot_count == 0U)) {
    (void)memset(t, 0, sizeof(*t));
    t->io = *io;
    t->mem = *mem;
    t->data = -1;
    t->state = OTELNET_ST_DATA;
    t->give_up = (mem->sb_size > OTELNET_SB_GIVE_UP_DEFAULT) ? mem->sb_size
                                                             : OTELNET_SB_GIVE_UP_DEFAULT;
    t->role = OTELNET_ROLE_NONE;
    if (mem->slot_count > 0U) {
      (void)memset(mem->slots, 0, mem->slot_count * sizeof(mem->slots[0]));
    }
    rc = OTELNET_OK;
  }

  return rc;
}

int8_t otelnet_use(otelnet_t *t, const otelnet_option_t *option, void *state, uint8_t policy) {
  int8_t rc = OTELNET_ERR;
  /* TIMING-MARK is the one-shot option, and only it */
  bool one_shot_ok = (option != NULL) && (((policy & OTELNET_POLICY_ONE_SHOT) != 0U) ==
                                          (option->code == OTELNET_OPT_TM));

  if (t != NULL && option != NULL && one_shot_ok && !t->ended &&
      t->slots_used < t->mem.slot_count && otelnet_i_find(t, option->code) == NULL &&
      (size_t)option->min_sb <= t->mem.sb_size &&
      (state != NULL || (policy & option->state_needed) == 0U)) {
    otelnet_slot_t *slot = &t->mem.slots[t->slots_used];

    slot->option = option;
    slot->state = state;
    slot->policy = policy;
    slot->us = OTELNET_Q_NO;
    slot->him = OTELNET_Q_NO;
    t->slots_used++;
    rc = OTELNET_OK;
  }

  return rc;
}

void otelnet_set_handler(otelnet_t *t, otelnet_handler_fn fn, void *ctx) {
  if (t != NULL) {
    t->handler = fn;
    t->handler_ctx = ctx;
  }
}

int32_t otelnet_available(otelnet_t *t) {
  int32_t rc = OTELNET_ERR;

  if (t != NULL && !t->in_handler && !t->ended) {
    bool stop = (t->data >= 0);

    otelnet_begin_call(t);
    while (!stop) {
      if (t->rx_pos < t->rx_len) {
        uint8_t out = 0U;

        if (otelnet_decode_next(t, &out)) {
          t->data = (int16_t)out;
          stop = true;
        }
      } else if (!t->received) {
        otelnet_receive(t);
        stop = (t->rx_len == 0U);
      } else {
        stop = true;
      }
      stop = stop || t->ended;
    }
    if (!t->ended) {
      rc = (t->data >= 0) ? 1 : 0;
    }
  }

  return rc;
}

int32_t otelnet_read(otelnet_t *t) {
  int32_t rc = OTELNET_ERR;

  if (t != NULL && !t->in_handler && !t->ended && t->data >= 0) {
    rc = (int32_t)t->data;
    t->data = -1;
  }

  return rc;
}

int32_t otelnet_read_into(otelnet_t *t, uint8_t *buf, size_t n) {
  int32_t rc = OTELNET_ERR;

  if (t != NULL && buf != NULL && !t->in_handler && !t->ended) {
    size_t count = 0U;
    bool stop = (n == 0U);

    otelnet_begin_call(t);
    if (!stop && t->data >= 0) {
      buf[count++] = (uint8_t)t->data;
      t->data = -1;
    }
    while (!stop && count < n) {
      if (t->rx_pos < t->rx_len) {
        uint8_t out = 0U;

        /* Data already copied: stop before a control sequence, which is handled at the
         * start of the next call, after the application has had the data before it. */
        if (count > 0U && t->state == OTELNET_ST_DATA &&
            t->mem.rx[t->rx_pos] == OTELNET_CMD_IAC && !otelnet_is_data_ahead(t)) {
          stop = true;
        } else if (otelnet_decode_next(t, &out)) {
          buf[count++] = out;
        } else {
          /* A control byte, a dropped NUL or a CR held for the byte after it. */
        }
      } else if (!t->received) {
        otelnet_receive(t);
        stop = (t->rx_len == 0U);
      } else {
        stop = true;
      }
      stop = stop || t->ended;
    }
    if (!t->ended) {
      rc = (int32_t)count;
    }
  }

  return rc;
}

int32_t otelnet_write(otelnet_t *t, const uint8_t *buf, size_t len) {
  int32_t rc = OTELNET_ERR;

  if (t != NULL && (buf != NULL || len == 0U) && !t->ended) {
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_put_data(&m, buf, len);
    otelnet_tx_send(&m);
    if (m.ok) {
      rc = (int32_t)len;
    }
  }

  return rc;
}

int32_t otelnet_write_text(otelnet_t *t, const uint8_t *buf, size_t len) {
  static const uint8_t cr_lf[2] = {OTELNET_NVT_CR, OTELNET_NVT_LF};
  int32_t rc = OTELNET_ERR;

  if (t != NULL && (buf != NULL || len == 0U) && !t->ended) {
    otelnet_msg_t m;
    size_t start = 0U;

    otelnet_i_msg_begin(&m, t, false);
    /* The text in pieces, each up to a LF that no CR comes before: the piece as data, then
     * CR LF for that LF. A piece never ends in a CR that a LF follows (that LF isn't one of
     * these), so its CRs go out as they would in the whole text. */
    for (size_t i = 0U; i < len && m.ok; i++) {
      if (buf[i] == OTELNET_NVT_LF && (i == 0U || buf[i - 1U] != OTELNET_NVT_CR)) {
        otelnet_put_data(&m, &buf[start], i - start);
        otelnet_tx_put(&m, cr_lf, 2U);
        start = i + 1U;
      }
    }
    if (m.ok && start < len) {
      otelnet_put_data(&m, &buf[start], len - start);
    }
    otelnet_tx_send(&m);
    if (m.ok) {
      rc = (int32_t)len;
    }
  }

  return rc;
}

int8_t otelnet_flush(otelnet_t *t) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended) {
    rc = OTELNET_OK;
    if (t->io.flush != NULL && t->io.flush(t->io.ctx) < 0) {
      rc = OTELNET_ERR;
    }
  }

  return rc;
}

int8_t otelnet_send_command(otelnet_t *t, uint8_t cmd) {
  int8_t rc = OTELNET_ERR;
  bool allowed = false;

  switch (cmd) {
  case OTELNET_CMD_NOP:
  case OTELNET_CMD_BRK:
  case OTELNET_CMD_IP:
  case OTELNET_CMD_AO:
  case OTELNET_CMD_AYT:
  case OTELNET_CMD_EC:
  case OTELNET_CMD_EL:
  case OTELNET_CMD_EOF:
  case OTELNET_CMD_SUSP:
  case OTELNET_CMD_ABORT:
    allowed = true;
    break;
  case OTELNET_CMD_EOR:
    allowed = otelnet_local_enabled(t, OTELNET_OPT_EOR);
    break;
  default:
    /* GA is never sent; DM has no Synch; SE..DONT and IAC have their own functions. */
    break;
  }
  if (t != NULL && allowed && !t->ended) {
    uint8_t msg[2];

    msg[0] = OTELNET_CMD_IAC;
    msg[1] = cmd;
    rc = otelnet_i_send_message(t, msg, sizeof(msg), false);
  }

  return rc;
}

int8_t otelnet_send_sb(otelnet_t *t, uint8_t option, const uint8_t *data, size_t len) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && (data != NULL || len == 0U) && !t->ended) {
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_i_msg_sb_begin(&m, option);
    otelnet_i_msg_put_escaped(&m, data, len);
    rc = otelnet_i_msg_sb_end(&m);
  }

  return rc;
}

bool otelnet_pending(const otelnet_t *t) {
  bool pending = false;

  if (t != NULL && !t->ended) {
    pending = (t->data >= 0) || (t->rx_pos < t->rx_len);
  }

  return pending;
}

void otelnet_end(otelnet_t *t) {
  if (t != NULL) {
    t->ended = true;
  }
}

int8_t otelnet_request_local(otelnet_t *t, uint8_t opt, bool on) {
  return otelnet_request(t, opt, true, on, false);
}

int8_t otelnet_request_remote(otelnet_t *t, uint8_t opt, bool on) {
  return otelnet_request(t, opt, false, on, false);
}

bool otelnet_local_enabled(const otelnet_t *t, uint8_t opt) {
  const otelnet_slot_t *slot = otelnet_i_find(t, opt);

  return (slot != NULL) && ((slot->us & OTELNET_Q_STATE) == OTELNET_Q_YES);
}

bool otelnet_remote_enabled(const otelnet_t *t, uint8_t opt) {
  const otelnet_slot_t *slot = otelnet_i_find(t, opt);

  return (slot != NULL) && ((slot->him & OTELNET_Q_STATE) == OTELNET_Q_YES);
}

bool otelnet_i_sb_local(otelnet_t *t, uint8_t opt) {
  otelnet_slot_t *slot = otelnet_i_find(t, opt);

  return (slot != NULL) && otelnet_sb_take(t, slot, true);
}

bool otelnet_i_sb_remote(otelnet_t *t, uint8_t opt) {
  otelnet_slot_t *slot = otelnet_i_find(t, opt);

  return (slot != NULL) && otelnet_sb_take(t, slot, false);
}

int8_t otelnet_send_timing_mark(otelnet_t *t) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended && otelnet_i_find(t, OTELNET_OPT_TM) != NULL &&
      t->tm_outstanding < UINT16_MAX) {
    uint8_t msg[3];

    msg[0] = OTELNET_CMD_IAC;
    msg[1] = OTELNET_CMD_DO;
    msg[2] = OTELNET_OPT_TM;
    rc = otelnet_i_send_message(t, msg, sizeof(msg), false);
    if (rc == OTELNET_OK) {
      t->tm_outstanding++;
    }
  }

  return rc;
}

void otelnet_set_sb_give_up(otelnet_t *t, size_t n) {
  if (t != NULL) {
    t->give_up = (n > t->mem.sb_size) ? n : t->mem.sb_size;
  }
}

void otelnet_set_sb_while_asked(otelnet_t *t, bool on) {
  if (t != NULL) {
    t->sb_while_asked = on;
  }
}

void otelnet_set_text_input(otelnet_t *t, bool on) {
  if (t != NULL) {
    t->text_input = on;
    if (!on && t->state == OTELNET_ST_CR) {
      /* The CR held for the byte after it is the data byte waiting now: while one is held,
       * none is (the decoder stops at a data byte, and a CR held gives none). */
      t->state = OTELNET_ST_DATA;
      t->data = (int16_t)OTELNET_NVT_CR;
    }
  }
}

const char *otelnet_warning_name(uint8_t code) {
  const char *name = OTELNET_UNASSIGNED;

  if ((size_t)code < (sizeof(s_warning_names) / sizeof(s_warning_names[0]))) {
    name = s_warning_names[code];
  }

  return name;
}

/*=======================================================================================
 * Internal Functions (otelnet_internal.h)
 *=======================================================================================*/

otelnet_slot_t *otelnet_i_find(const otelnet_t *t, uint8_t code) {
  otelnet_slot_t *found = NULL;

  if (t != NULL) {
    for (size_t i = 0U; i < t->slots_used && found == NULL; i++) {
      if (t->mem.slots[i].option->code == code) {
        found = &t->mem.slots[i];
      }
    }
  }

  return found;
}

void otelnet_i_event(otelnet_event_t *ev, otelnet_event_type_t type) {
  (void)memset(ev, 0, sizeof(*ev));
  ev->type = type;
}

void otelnet_i_emit(otelnet_t *t, const otelnet_event_t *ev) {
  if (t->handler != NULL && !t->ended) {
    t->in_handler = true;
    t->handler(t, ev, t->handler_ctx);
    t->in_handler = false;
  }
}

void otelnet_i_warn(otelnet_t *t, otelnet_warning_t code, uint8_t option) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_WARNING);
  ev.warning.code = (uint8_t)code;
  ev.warning.option = option;
  ev.warning.has_option = true;
  otelnet_i_emit(t, &ev);
}

void otelnet_i_msg_begin(otelnet_msg_t *m, otelnet_t *t, bool decoder) {
  m->t = t;
  m->ok = !t->ended;
  m->decoder = decoder;
}

void otelnet_i_msg_put(otelnet_msg_t *m, const uint8_t *buf, size_t len) {
  otelnet_tx_put(m, buf, len);
}

void otelnet_i_msg_put_escaped(otelnet_msg_t *m, const uint8_t *buf, size_t len) {
  static const uint8_t iac_escaped[2] = {OTELNET_CMD_IAC, OTELNET_CMD_IAC};
  size_t start = 0U;

  for (size_t i = 0U; i < len && m->ok; i++) {
    if (buf[i] == OTELNET_CMD_IAC) {
      otelnet_i_msg_put(m, &buf[start], i - start);
      otelnet_i_msg_put(m, iac_escaped, sizeof(iac_escaped));
      start = i + 1U;
    }
  }
  if (start < len) {
    otelnet_i_msg_put(m, &buf[start], len - start);
  }
}

void otelnet_i_msg_put_byte(otelnet_msg_t *m, uint8_t byte) {
  otelnet_i_msg_put_escaped(m, &byte, 1U);
}

void otelnet_i_msg_sb_begin(otelnet_msg_t *m, uint8_t opt) {
  static const uint8_t sb_start[2] = {OTELNET_CMD_IAC, OTELNET_CMD_SB};

  otelnet_i_msg_put(m, sb_start, sizeof(sb_start));
  otelnet_i_msg_put_byte(m, opt);
}

int8_t otelnet_i_msg_sb_end(otelnet_msg_t *m) {
  static const uint8_t sb_end[2] = {OTELNET_CMD_IAC, OTELNET_CMD_SE};

  otelnet_i_msg_put(m, sb_end, sizeof(sb_end));
  return otelnet_i_msg_end(m);
}

int8_t otelnet_i_msg_end(otelnet_msg_t *m) {
  int8_t rc = OTELNET_ERR;

  otelnet_tx_send(m);
  if (m->ok && m->t->io.flush != NULL && m->t->io.flush(m->t->io.ctx) < 0) {
    m->ok = false;
  }
  if (m->ok) {
    rc = OTELNET_OK;
  } else if (m->decoder) {
    /* A reply cut short may leave a block open on the wire, and the peer isn't reading:
     * the connection is over (otelnet_core.h). */
    otelnet_end(m->t);
  } else {
    /* The application's own send: it gets OTELNET_ERR. */
  }

  return rc;
}

int8_t otelnet_i_send_message(otelnet_t *t, const uint8_t *buf, size_t len, bool decoder) {
  otelnet_msg_t m;

  otelnet_i_msg_begin(&m, t, decoder);
  otelnet_i_msg_put(&m, buf, len);
  return otelnet_i_msg_end(&m);
}

void otelnet_i_sb_none(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  (void)data;
  (void)len;
  otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, t->mem.sb[0]);
}

int8_t otelnet_i_send_sb(otelnet_t *t, uint8_t opt, uint8_t cmd, const uint8_t *body, size_t len,
                         bool decoder) {
  otelnet_msg_t m;

  otelnet_i_msg_begin(&m, t, decoder);
  otelnet_i_msg_sb_begin(&m, opt);
  otelnet_i_msg_put_byte(&m, cmd);
  otelnet_i_msg_put_escaped(&m, body, len);
  return otelnet_i_msg_sb_end(&m);
}

int8_t otelnet_i_request(otelnet_t *t, uint8_t opt, bool local, bool on) {
  return otelnet_request(t, opt, local, on, true);
}

uint8_t otelnet_i_send_or_is(otelnet_t *t, uint8_t opt, const uint8_t *data, size_t len,
                             size_t is_min) {
  uint8_t what = OTELNET_I_SB_NONE;

  if (len == 1U && data[0] == OTELNET_SB_SEND) {
    if (otelnet_i_sb_local(t, opt)) {
      what = OTELNET_I_SB_SEND;
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    }
  } else if (len >= 1U && len >= is_min && data[0] == OTELNET_SB_IS) {
    if (otelnet_i_sb_remote(t, opt)) {
      what = OTELNET_I_SB_IS;
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    }
  } else {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, opt);
  }

  return what;
}

void otelnet_i_text_event(otelnet_t *t, otelnet_event_type_t type, const uint8_t *text,
                          size_t len) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, type);
  ev.text.ptr = text;
  ev.text.len = len;
  otelnet_i_emit(t, &ev);
}

int8_t otelnet_i_offer(otelnet_t *t, const uint8_t *pairs, size_t count) {
  uint8_t msg[3U * OTELNET_I_OFFER_MAX];
  int8_t rc = OTELNET_ERR;
  bool valid = (t != NULL && pairs != NULL && count > 0U && count <= OTELNET_I_OFFER_MAX &&
                !t->ended);

  for (size_t i = 0U; i < count && valid; i++) {
    uint8_t verb = pairs[2U * i];
    const otelnet_slot_t *slot = otelnet_i_find(t, pairs[(2U * i) + 1U]);
    bool local = (verb == OTELNET_CMD_WILL);

    valid = (slot != NULL) && (verb == OTELNET_CMD_WILL || verb == OTELNET_CMD_DO) &&
            ((local ? slot->us : slot->him) & OTELNET_Q_STATE) == OTELNET_Q_NO &&
            (slot->policy & (local ? OTELNET_POLICY_LOCAL : OTELNET_POLICY_REMOTE)) != 0U;
    msg[3U * i] = OTELNET_CMD_IAC;
    msg[(3U * i) + 1U] = verb;
    msg[(3U * i) + 2U] = pairs[(2U * i) + 1U];
  }
  if (valid) {
    rc = otelnet_i_send_message(t, msg, 3U * count, false);
  }
  for (size_t i = 0U; i < count && rc == OTELNET_OK; i++) {
    bool local = (pairs[2U * i] == OTELNET_CMD_WILL);

    otelnet_q_set(t, otelnet_i_find(t, pairs[(2U * i) + 1U]), local, OTELNET_Q_WANTYES);
  }

  return rc;
}

bool otelnet_i_status_due(otelnet_t *t) {
  bool due = !t->status_done;

  t->status_done = true;
  return due;
}

void otelnet_i_set_ayt_answer(otelnet_t *t, const uint8_t *answer, size_t len) {
  t->ayt = (len > 0U) ? answer : NULL;
  t->ayt_len = (answer != NULL) ? len : 0U;
}

void otelnet_i_map_ec_el(otelnet_t *t, uint8_t ec, uint8_t el) {
  t->ec_el_mapped = true;
  t->ec_byte = ec;
  t->el_byte = el;
}

void otelnet_i_set_role(otelnet_t *t, uint8_t role) {
  t->role = role;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* Output -------------------------------------------------------------------------------*/

/**
 * @brief Gather bytes in the connection's output buffer, sending it each time it fills. A
 *        message's sends so depend on its bytes alone, not on how it was put together.
 */
static void otelnet_tx_put(otelnet_msg_t *m, const uint8_t *buf, size_t len) {
  otelnet_t *t = m->t;
  size_t done = 0U;

  while (m->ok && done < len) {
    size_t room = OTELNET_MSG_BUF - t->tx_len;
    size_t take = ((len - done) < room) ? (len - done) : room;

    (void)memcpy(&t->tx[t->tx_len], &buf[done], take);
    t->tx_len += take;
    done += take;
    if (t->tx_len == OTELNET_MSG_BUF) {
      otelnet_tx_send(m);
    }
  }
}

/**
 * @brief Send what the output buffer holds (one send) and empty it; after a failure it is
 *        only emptied, so the next message starts clean.
 */
static void otelnet_tx_send(otelnet_msg_t *m) {
  otelnet_t *t = m->t;

  if (m->ok && t->tx_len > 0U && t->io.send(t->io.ctx, t->tx, t->tx_len) < 0) {
    m->ok = false;
  }
  t->tx_len = 0U;
}

/**
 * @brief One stretch of otelnet_write()'s data with nothing to escape in it. A short one is
 *        gathered in the buffer. One of @c OTELNET_MSG_BUF bytes or more is sent straight
 *        from the caller's buffer, after what is gathered: copying it would only cut a long
 *        write into many buffer-sized sends.
 */
static void otelnet_write_run(otelnet_msg_t *m, const uint8_t *buf, size_t len) {
  if (len >= OTELNET_MSG_BUF) {
    otelnet_tx_send(m);
    if (m->ok && m->t->io.send(m->t->io.ctx, buf, len) < 0) {
      m->ok = false;
    }
  } else {
    otelnet_tx_put(m, buf, len);
  }
}

/**
 * @brief Data into a message: 0xFF doubled, and while our BINARY is off a CR that no LF
 *        follows within @p buf as CR NUL (RFC 854). otelnet_write(), otelnet_write_text()
 *        and the AYT answer.
 */
static void otelnet_put_data(otelnet_msg_t *m, const uint8_t *buf, size_t len) {
  static const uint8_t iac_escaped[2] = {OTELNET_CMD_IAC, OTELNET_CMD_IAC};
  static const uint8_t cr_nul[2] = {OTELNET_NVT_CR, OTELNET_NVT_NUL};
  size_t start = 0U;

  for (size_t i = 0U; i < len && m->ok; i++) {
    const uint8_t *escaped = NULL;

    if (buf[i] == OTELNET_CMD_IAC) {
      escaped = iac_escaped;
    } else if (!m->t->bin_tx && buf[i] == OTELNET_NVT_CR &&
               (i + 1U >= len || buf[i + 1U] != OTELNET_NVT_LF)) {
      escaped = cr_nul;
    } else {
      /* Sent as it is, with the bytes around it. */
    }
    if (escaped != NULL) {
      otelnet_write_run(m, &buf[start], i - start);
      otelnet_tx_put(m, escaped, 2U);
      start = i + 1U;
    }
  }
  if (start < len) {
    otelnet_write_run(m, &buf[start], len - start);
  }
}

/* Input --------------------------------------------------------------------------------*/

/**
 * @brief Start a decoding call: recv may be called once, and AYT and STATUS answered once.
 */
static void otelnet_begin_call(otelnet_t *t) {
  t->received = false;
  t->ayt_done = false;
  t->status_done = false;
}

/**
 * @brief Take what the port has received, into the (fully decoded) receive buffer.
 *
 * Called only when no raw bytes remain, at most once per decoding call. A connection that
 * is gone ends.
 */
static void otelnet_receive(otelnet_t *t) {
  int32_t n;

  t->received = true;
  t->rx_pos = 0U;
  t->rx_len = 0U;
  n = t->io.recv(t->io.ctx, t->mem.rx, t->mem.rx_size);
  if (n < 0) {
    otelnet_end(t);
  } else if (n > 0) {
    t->rx_len = ((size_t)n > t->mem.rx_size) ? t->mem.rx_size : (size_t)n;
  } else {
    /* Nothing received yet. */
  }
}

/**
 * @brief Whether the IAC at the read position starts data: IAC IAC, or a mapped EC/EL.
 *
 * Only looks at bytes already received: an IAC whose next byte hasn't arrived counts as a
 * control sequence, which the next call handles.
 */
static bool otelnet_is_data_ahead(const otelnet_t *t) {
  bool data = false;

  if (t->rx_pos + 1U < t->rx_len) {
    uint8_t next = t->mem.rx[t->rx_pos + 1U];

    data = (next == OTELNET_CMD_IAC) ||
           (t->ec_el_mapped && (next == OTELNET_CMD_EC || next == OTELNET_CMD_EL));
  }

  return data;
}

/**
 * @brief Whether a side in Q state @p q counts as on for a subnegotiation received: YES,
 *        or, with otelnet_set_sb_while_asked(), WANTYES with an empty queue.
 */
static bool otelnet_sb_side_on(const otelnet_t *t, uint8_t q) {
  uint8_t state = (uint8_t)(q & OTELNET_Q_STATE);

  return (state == OTELNET_Q_YES) ||
         (t->sb_while_asked && state == OTELNET_Q_WANTYES && (q & OTELNET_Q_OPPOSITE) == 0U);
}

/**
 * @brief Whether one side takes a subnegotiation received (otelnet_i_sb_local()), starting
 *        an asked-for side for the option's code the first time.
 */
static bool otelnet_sb_take(otelnet_t *t, otelnet_slot_t *slot, bool local) {
  uint8_t *side = local ? &slot->us : &slot->him;
  bool on = otelnet_sb_side_on(t, *side);

  if (on && (*side & OTELNET_Q_STARTED) == 0U) {
    /* Asked for, not yet on: a side that is on was started as it turned on. */
    *side = (uint8_t)(*side | OTELNET_Q_STARTED);
    if (slot->option->on_change != NULL) {
      slot->option->on_change(t, slot->state, local, true);
    }
  }

  return on;
}

/**
 * @brief The next raw byte through the parser (there is one). A CR held for text input that
 *        neither LF nor NUL follows comes out alone first, and the byte is left to decode
 *        next: RFC 854 allows only those two after CR, and from a peer that breaks the rule
 *        both bytes still come through, in order.
 *
 * @param[out] out  Receives the data byte, when there is one.
 *
 * @return @c true when a data byte was stored in @p out.
 */
static bool otelnet_decode_next(otelnet_t *t, uint8_t *out) {
  uint8_t byte = t->mem.rx[t->rx_pos];
  bool stored = false;

  if (t->state == OTELNET_ST_CR && byte != OTELNET_NVT_LF && byte != OTELNET_NVT_NUL) {
    t->state = OTELNET_ST_DATA;
    *out = OTELNET_NVT_CR;
    stored = true;
  } else {
    t->rx_pos++;
    stored = otelnet_process_byte(t, byte, out);
  }

  return stored;
}

/**
 * @brief One raw byte through the parser.
 *
 * @param[out] out  Receives the data byte, when there is one.
 *
 * @return @c true when a data byte was stored in @p out.
 */
static bool otelnet_process_byte(otelnet_t *t, uint8_t byte, uint8_t *out) {
  bool stored = false;

  switch (t->state) {
  case OTELNET_ST_DATA:
    if (byte == OTELNET_CMD_IAC) {
      t->state = OTELNET_ST_IAC;
    } else if (byte == OTELNET_NVT_CR && t->text_input && !t->bin_rx) {
      /* Held: the byte after it says what it is (otelnet_set_text_input()). */
      t->state = OTELNET_ST_CR;
    } else if (byte != OTELNET_NVT_NUL || t->bin_rx) {
      *out = byte;
      stored = true;
    } else {
      /* NUL is a no-operation (RFC 854), so CR NUL becomes CR. */
    }
    break;

  case OTELNET_ST_IAC:
    stored = otelnet_command(t, byte, out);
    break;

  case OTELNET_ST_VERB:
    t->state = OTELNET_ST_DATA;
    otelnet_negotiation(t, t->verb, byte);
    break;

  case OTELNET_ST_SB:
    if (byte == OTELNET_CMD_IAC) {
      t->state = OTELNET_ST_SB_IAC;
    } else {
      otelnet_sb_byte(t, byte);
    }
    break;

  case OTELNET_ST_SB_IAC:
    if (byte == OTELNET_CMD_SE) {
      t->state = OTELNET_ST_DATA;
      otelnet_sb_end(t);
    } else if (byte == OTELNET_CMD_IAC) {
      /* An escaped 0xFF is one payload byte and counts once towards give_up. */
      t->state = OTELNET_ST_SB;
      otelnet_sb_byte(t, OTELNET_CMD_IAC);
    } else {
      /* IAC <command> inside SB: the block was never ended. It is dropped, and the
       * command is handled here, as after any IAC (never by feeding the byte again). */
      if (t->sb_len > 0U) {
        otelnet_i_warn(t, OTELNET_WARN_SB_CUT, t->mem.sb[0]);
      } else {
        otelnet_warn_no_option(t, OTELNET_WARN_SB_CUT);
      }
      stored = otelnet_command(t, byte, out);
    }
    break;

  case OTELNET_ST_CR:
    /* LF or NUL (otelnet_decode_next() takes any other byte after a CR alone): CR LF is a
     * new line, read as LF; CR NUL is a carriage return alone, read as CR. */
    t->state = OTELNET_ST_DATA;
    *out = (byte == OTELNET_NVT_LF) ? OTELNET_NVT_LF : OTELNET_NVT_CR;
    stored = true;
    break;

  default:
    t->state = OTELNET_ST_DATA;
    break;
  }

  return stored;
}

/**
 * @brief Act on the byte after an IAC.
 *
 * @return @c true when it is a data byte (IAC IAC, a mapped EC/EL), stored in @p out.
 */
static bool otelnet_command(otelnet_t *t, uint8_t byte, uint8_t *out) {
  bool stored = false;

  t->state = OTELNET_ST_DATA;
  switch (byte) {
  case OTELNET_CMD_IAC:
    *out = OTELNET_CMD_IAC;
    stored = true;
    break;
  case OTELNET_CMD_WILL:
  case OTELNET_CMD_WONT:
  case OTELNET_CMD_DO:
  case OTELNET_CMD_DONT:
    t->verb = byte;
    t->state = OTELNET_ST_VERB;
    break;
  case OTELNET_CMD_SB:
    t->state = OTELNET_ST_SB;
    t->sb_len = 0U;
    t->sb_count = 0U;
    t->sb_overflow = false;
    break;
  case OTELNET_CMD_NOP:
  case OTELNET_CMD_GA:
  case OTELNET_CMD_DM:
    /* NOP and GA mean nothing here; DM is a no-op outside urgent mode (no Synch). */
    break;
  case OTELNET_CMD_AYT:
    if (t->ayt == NULL) {
      otelnet_command_event(t, byte);
    } else if (!t->ayt_done) {
      /* The answer is data: escaped like otelnet_write()'s, then flushed. */
      otelnet_msg_t m;

      t->ayt_done = true;
      otelnet_i_msg_begin(&m, t, true);
      otelnet_put_data(&m, t->ayt, t->ayt_len);
      (void)otelnet_i_msg_end(&m);
    } else {
      /* One answer per decoding call: one is all the evidence RFC 854 asks for. */
    }
    break;
  case OTELNET_CMD_EC:
  case OTELNET_CMD_EL:
    if (t->ec_el_mapped) {
      *out = (byte == OTELNET_CMD_EC) ? t->ec_byte : t->el_byte;
      stored = true;
    } else {
      otelnet_command_event(t, byte);
    }
    break;
  case OTELNET_CMD_EOR:
    if (otelnet_remote_enabled(t, OTELNET_OPT_EOR)) {
      otelnet_event_t ev;

      otelnet_i_event(&ev, OTELNET_EV_EOR);
      otelnet_i_emit(t, &ev);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_OUT_OF_TURN, OTELNET_OPT_EOR);
    }
    break;
  case OTELNET_CMD_IP:
  case OTELNET_CMD_AO:
  case OTELNET_CMD_BRK:
  case OTELNET_CMD_EOF:
  case OTELNET_CMD_SUSP:
  case OTELNET_CMD_ABORT:
    otelnet_command_event(t, byte);
    break;
  case OTELNET_CMD_SE:
    /* An SE outside a block (the end of one given up, say). */
    otelnet_warn_no_option(t, OTELNET_WARN_OUT_OF_TURN);
    break;
  default:
    otelnet_warn_no_option(t, OTELNET_WARN_UNKNOWN_COMMAND);
    break;
  }

  return stored;
}

/** @brief Raise @c OTELNET_EV_COMMAND. */
static void otelnet_command_event(otelnet_t *t, uint8_t cmd) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_COMMAND);
  ev.command = cmd;
  otelnet_i_emit(t, &ev);
}

/** @brief Raise @c OTELNET_EV_WARNING about no option (a stray command, an empty block). */
static void otelnet_warn_no_option(otelnet_t *t, otelnet_warning_t code) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_WARNING);
  ev.warning.code = (uint8_t)code;
  otelnet_i_emit(t, &ev);
}

/* Subnegotiation -----------------------------------------------------------------------*/

/**
 * @brief Take one byte of a block (the option byte first). Past give_up, the byte that
 *        crosses it is swallowed and the block is given up: the rest is data.
 */
static void otelnet_sb_byte(otelnet_t *t, uint8_t byte) {
  t->sb_count++;
  if (t->sb_len < t->mem.sb_size) {
    t->mem.sb[t->sb_len] = byte;
    t->sb_len++;
  } else {
    t->sb_overflow = true;
  }
  if (t->sb_count > t->give_up) {
    t->state = OTELNET_ST_DATA;
    otelnet_i_warn(t, OTELNET_WARN_SB_GIVEN_UP, t->mem.sb[0]);
  }
}

/** @brief A complete block (IAC SE): to its option's code, or raw to the handler. */
static void otelnet_sb_end(otelnet_t *t) {
  if (t->sb_len == 0U) {
    otelnet_warn_no_option(t, OTELNET_WARN_SB_MALFORMED);
  } else if (t->sb_overflow) {
    otelnet_i_warn(t, OTELNET_WARN_SB_TOO_LONG, t->mem.sb[0]);
  } else {
    uint8_t opt = t->mem.sb[0];
    const otelnet_slot_t *slot = otelnet_i_find(t, opt);

    if (slot == NULL) {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    } else if (slot->option->on_sb != NULL) {
      slot->option->on_sb(t, slot->state, &t->mem.sb[1], t->sb_len - 1U);
    } else if (otelnet_sb_side_on(t, slot->us) || otelnet_sb_side_on(t, slot->him)) {
      /* An application's own option: no option code to start, and the application applies
       * the direction rule (with this setting, a side it asked for counts too). */
      otelnet_event_t ev;

      otelnet_i_event(&ev, OTELNET_EV_SB);
      ev.sb.option = opt;
      ev.sb.data.ptr = &t->mem.sb[1];
      ev.sb.data.len = t->sb_len - 1U;
      otelnet_i_emit(t, &ev);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, opt);
    }
  }
}

/* Negotiation (RFC 1143) ---------------------------------------------------------------*/

/**
 * @brief A WILL / WONT / DO / DONT received. An unregistered option is refused without
 *        state: DO gets WONT, WILL gets DONT, DONT and WONT are ignored.
 */
static void otelnet_negotiation(otelnet_t *t, uint8_t verb, uint8_t opt) {
  otelnet_slot_t *slot = otelnet_i_find(t, opt);

  if (opt == OTELNET_OPT_TM) {
    otelnet_one_shot(t, verb, opt);
  } else if (slot == NULL) {
    if (verb == OTELNET_CMD_DO) {
      otelnet_reply(t, OTELNET_CMD_WONT, opt);
    } else if (verb == OTELNET_CMD_WILL) {
      otelnet_reply(t, OTELNET_CMD_DONT, opt);
    } else {
      /* DONT / WONT for an option that is off: nothing to answer. */
    }
  } else if (verb == OTELNET_CMD_DO || verb == OTELNET_CMD_DONT) {
    otelnet_q_received(t, slot, true, verb == OTELNET_CMD_DO);
  } else {
    otelnet_q_received(t, slot, false, verb == OTELNET_CMD_WILL);
  }
}

/**
 * @brief TIMING-MARK (RFC 860): a question, not a mode, so nothing is remembered.
 *
 * Every DO gets its own answer, WILL when the option is registered, else WONT. A WILL or
 * WONT answers our oldest outstanding DO; one with nothing outstanding is out of turn, and
 * a WILL then gets DONT, since its sender waits for our answer.
 */
static void otelnet_one_shot(otelnet_t *t, uint8_t verb, uint8_t opt) {
  bool registered = (otelnet_i_find(t, opt) != NULL);

  if (verb == OTELNET_CMD_DO) {
    otelnet_reply(t, registered ? OTELNET_CMD_WILL : OTELNET_CMD_WONT, opt);
  } else if (verb == OTELNET_CMD_WILL || verb == OTELNET_CMD_WONT) {
    if (t->tm_outstanding > 0U) {
      otelnet_event_t ev;

      t->tm_outstanding--;
      otelnet_i_event(&ev, OTELNET_EV_TIMING_MARK);
      ev.timing_mark.will = (verb == OTELNET_CMD_WILL);
      otelnet_i_emit(t, &ev);
    } else {
      if (verb == OTELNET_CMD_WILL) {
        otelnet_reply(t, OTELNET_CMD_DONT, opt);
      }
      otelnet_i_warn(t, OTELNET_WARN_OUT_OF_TURN, opt);
    }
  } else {
    /* DONT TIMING-MARK: nothing is on, nothing to answer. */
  }
}

/**
 * @brief The Q method for one side of a registered option (RFC 1143, section 7).
 *
 * @param[in] local    Our side (DO / DONT received) or the peer's (WILL / WONT).
 * @param[in] want_on  DO / WILL (true) or DONT / WONT (false).
 */
static void otelnet_q_received(otelnet_t *t, otelnet_slot_t *slot, bool local, bool want_on) {
  uint8_t q = local ? slot->us : slot->him;
  uint8_t state = (uint8_t)(q & OTELNET_Q_STATE);
  bool opposite = (q & OTELNET_Q_OPPOSITE) != 0U;
  bool allowed = (slot->policy & (local ? OTELNET_POLICY_LOCAL : OTELNET_POLICY_REMOTE)) != 0U;
  uint8_t agree = local ? OTELNET_CMD_WILL : OTELNET_CMD_DO;
  uint8_t refuse = local ? OTELNET_CMD_WONT : OTELNET_CMD_DONT;
  uint8_t opt = slot->option->code;

  if (want_on) {
    if (state == OTELNET_Q_NO) {
      if (allowed) {
        otelnet_q_set(t, slot, local, OTELNET_Q_YES);
        otelnet_reply(t, agree, opt);
        otelnet_q_settled(t, slot, local, false);
      } else {
        otelnet_reply(t, refuse, opt);
      }
    } else if (state == OTELNET_Q_WANTNO) {
      /* Error: our DONT / WONT was answered by WILL / DO. */
      otelnet_q_set(t, slot, local, opposite ? OTELNET_Q_YES : OTELNET_Q_NO);
      otelnet_i_warn(t, OTELNET_WARN_NEGOTIATION, opt);
      otelnet_q_settled(t, slot, local, false);
    } else if (state == OTELNET_Q_WANTYES) {
      if (opposite) {
        otelnet_q_set(t, slot, local, OTELNET_Q_WANTNO);
        otelnet_reply(t, refuse, opt);
      } else {
        otelnet_q_set(t, slot, local, OTELNET_Q_YES);
        otelnet_q_settled(t, slot, local, false);
      }
    } else {
      /* Already on: no reply, so negotiation cannot loop. */
    }
  } else {
    if (state == OTELNET_Q_YES) {
      otelnet_q_set(t, slot, local, OTELNET_Q_NO);
      otelnet_reply(t, refuse, opt);
      otelnet_q_settled(t, slot, local, false);
    } else if (state == OTELNET_Q_WANTNO) {
      if (opposite) {
        otelnet_q_set(t, slot, local, OTELNET_Q_WANTYES);
        otelnet_reply(t, agree, opt);
      } else {
        otelnet_q_set(t, slot, local, OTELNET_Q_NO);
        otelnet_q_settled(t, slot, local, false);
      }
    } else if (state == OTELNET_Q_WANTYES) {
      /* Our request refused; with the opposite queued, off is what was wanted last. */
      otelnet_q_set(t, slot, local, OTELNET_Q_NO);
      otelnet_q_settled(t, slot, local, !opposite);
    } else {
      /* Already off: no reply. */
    }
  }
}

/**
 * @brief Set one side's state (the queue bit cleared, the started and reported bits kept),
 *        and keep the BINARY flags in step: our output is binary while our side is on; input
 *        stays binary until the peer's WONT arrives (RFC 856).
 */
static void otelnet_q_set(otelnet_t *t, otelnet_slot_t *slot, bool local, uint8_t q) {
  uint8_t *side = local ? &slot->us : &slot->him;

  *side = (uint8_t)((*side & (OTELNET_Q_STARTED | OTELNET_Q_REPORTED)) |
                    (q & (OTELNET_Q_STATE | OTELNET_Q_OPPOSITE)));
  if (slot->option->code == OTELNET_OPT_BINARY) {
    uint8_t state = (uint8_t)(*side & OTELNET_Q_STATE);

    if (local) {
      t->bin_tx = (state == OTELNET_Q_YES);
    } else {
      t->bin_rx = (state == OTELNET_Q_YES || state == OTELNET_Q_WANTNO);
    }
  }
}

/**
 * @brief A side's state settled on YES or NO: tell the option's code and the handler, each
 *        when it changed from what they were last told (the option's code may have been told
 *        "on" already, by otelnet_sb_take()), and the handler when our request was refused.
 */
static void otelnet_q_settled(otelnet_t *t, otelnet_slot_t *slot, bool local, bool refused) {
  uint8_t *side = local ? &slot->us : &slot->him;
  bool on = ((*side & OTELNET_Q_STATE) == OTELNET_Q_YES);
  bool started = ((*side & OTELNET_Q_STARTED) != 0U);
  bool reported = ((*side & OTELNET_Q_REPORTED) != 0U);

  /* Both are told now: the state and the queue bit stay. */
  *side = (uint8_t)((*side & (OTELNET_Q_STATE | OTELNET_Q_OPPOSITE)) |
                    (on ? (OTELNET_Q_STARTED | OTELNET_Q_REPORTED) : 0U));
  if (on != started && slot->option->on_change != NULL) {
    slot->option->on_change(t, slot->state, local, on);
  }
  if ((on != reported || refused) && !t->ended) {
    otelnet_event_t ev;

    otelnet_i_event(&ev, OTELNET_EV_OPTION);
    ev.option.code = slot->option->code;
    ev.option.local = local;
    ev.option.on = on;
    ev.option.refused = refused;
    otelnet_i_emit(t, &ev);
  }
}

/** @brief Send IAC @p verb @p opt from the decoder. */
static void otelnet_reply(otelnet_t *t, uint8_t verb, uint8_t opt) {
  uint8_t msg[3];

  msg[0] = OTELNET_CMD_IAC;
  msg[1] = verb;
  msg[2] = opt;
  (void)otelnet_i_send_message(t, msg, sizeof(msg), true);
}

/**
 * @brief Ask for one side of an option on or off (RFC 1143). The state changes only once
 *        the request is sent; no option code runs.
 *
 * @param[in] decoder  Made by an option's code on the receive path: a failed send ends the
 *                     connection, as any reply from the decoder does.
 */
static int8_t otelnet_request(otelnet_t *t, uint8_t opt, bool local, bool on, bool decoder) {
  int8_t rc = OTELNET_ERR;
  otelnet_slot_t *slot = otelnet_i_find(t, opt);

  /* TIMING-MARK is asked with otelnet_send_timing_mark(): it has no Q state. */
  if (slot != NULL && !t->ended && opt != OTELNET_OPT_TM &&
      (slot->policy & (local ? OTELNET_POLICY_LOCAL : OTELNET_POLICY_REMOTE)) != 0U) {
    uint8_t q = local ? slot->us : slot->him;
    uint8_t state = (uint8_t)(q & OTELNET_Q_STATE);
    bool opposite = (q & OTELNET_Q_OPPOSITE) != 0U;
    uint8_t next = (uint8_t)(q & (OTELNET_Q_STATE | OTELNET_Q_OPPOSITE));
    uint8_t verb = 0U;

    if (on) {
      if (state == OTELNET_Q_NO) {
        next = OTELNET_Q_WANTYES;
        verb = local ? OTELNET_CMD_WILL : OTELNET_CMD_DO;
      } else if (state == OTELNET_Q_WANTNO && !opposite) {
        next = (uint8_t)(OTELNET_Q_WANTNO | OTELNET_Q_OPPOSITE);
      } else if (state == OTELNET_Q_WANTYES && opposite) {
        next = OTELNET_Q_WANTYES;
      } else {
        /* Already on, or already asked. */
      }
    } else {
      if (state == OTELNET_Q_YES) {
        next = OTELNET_Q_WANTNO;
        verb = local ? OTELNET_CMD_WONT : OTELNET_CMD_DONT;
      } else if (state == OTELNET_Q_WANTYES && !opposite) {
        next = (uint8_t)(OTELNET_Q_WANTYES | OTELNET_Q_OPPOSITE);
      } else if (state == OTELNET_Q_WANTNO && opposite) {
        next = OTELNET_Q_WANTNO;
      } else {
        /* Already off, or already asked. */
      }
    }
    rc = OTELNET_OK;
    if (verb != 0U) {
      uint8_t msg[3];

      msg[0] = OTELNET_CMD_IAC;
      msg[1] = verb;
      msg[2] = opt;
      rc = otelnet_i_send_message(t, msg, sizeof(msg), decoder);
    }
    if (rc == OTELNET_OK) {
      otelnet_q_set(t, slot, local, next);
    }
  }

  return rc;
}

/*################################### END OF FILE ######################################*/
