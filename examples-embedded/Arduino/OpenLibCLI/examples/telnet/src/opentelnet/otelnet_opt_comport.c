/**
 * @file otelnet_opt_comport.c
 * @brief The COM-PORT-OPTION (see otelnet_opt_comport.h).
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
#include "otelnet_opt_comport.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

#define OTELNET_CPC_LAST 12U /**< The highest command code (PURGE-DATA). */

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_comport_on_change(otelnet_t *t, void *state, bool local, bool on);
static void otelnet_comport_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);
static void otelnet_comport_command(otelnet_t *t, uint8_t command, const uint8_t *data,
                                    size_t len);
static void otelnet_comport_answer(otelnet_t *t, uint8_t command, const uint8_t *data,
                                   size_t len);
static bool otelnet_comport_setting(uint8_t command, uint8_t value, bool *query);
static uint8_t otelnet_comport_width(uint8_t command);
static void otelnet_comport_event(otelnet_t *t, uint8_t command, uint32_t value, bool query,
                                  const uint8_t *text, size_t len);
static int8_t otelnet_comport_put(otelnet_t *t, uint8_t code, uint32_t value, uint8_t width);
static int8_t otelnet_comport_side(const otelnet_t *t, uint8_t *offset);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: the option byte, SET-BAUDRATE and its 4 bytes. */
const otelnet_option_t otelnet_opt_comport = {OTELNET_OPT_COM_PORT, 6U, otelnet_comport_on_change,
                                              otelnet_comport_on_sb, OTELNET_POLICY_REMOTE};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_comport_send(otelnet_t *t, uint8_t command, uint32_t value) {
  int8_t rc = OTELNET_ERR;
  uint8_t width = otelnet_comport_width(command);

  if (t != NULL && !t->ended && otelnet_local_enabled(t, OTELNET_OPT_COM_PORT) &&
      (width == 4U || (width == 1U && value <= 0xFFU))) {
    rc = otelnet_comport_put(t, command, value, width);
  }

  return rc;
}

int8_t otelnet_comport_confirm(otelnet_t *t, uint8_t command, uint32_t value) {
  int8_t rc = OTELNET_ERR;
  uint8_t width = otelnet_comport_width(command);
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_COM_PORT);

  if (slot != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_COM_PORT) &&
      (width == 4U || (width == 1U && value <= 0xFFU))) {
    otelnet_comport_t *port = (otelnet_comport_t *)slot->state;

    rc = otelnet_comport_put(t, (uint8_t)(command + OTELNET_CPC_SERVER_OFFSET), value, width);
    if (rc == OTELNET_OK && command == OTELNET_CPC_SET_LINESTATE_MASK) {
      port->linestate_mask = (uint8_t)value;
    } else if (rc == OTELNET_OK && command == OTELNET_CPC_SET_MODEMSTATE_MASK) {
      port->modemstate_mask = (uint8_t)value;
    } else {
      /* Not a mask, or not sent. */
    }
  }

  return rc;
}

int8_t otelnet_comport_notify(otelnet_t *t, uint8_t command, uint8_t state) {
  int8_t rc = OTELNET_ERR;
  const otelnet_slot_t *slot = otelnet_i_find(t, OTELNET_OPT_COM_PORT);

  if (slot != NULL && !t->ended && otelnet_remote_enabled(t, OTELNET_OPT_COM_PORT) &&
      (command == OTELNET_CPC_NOTIFY_LINESTATE || command == OTELNET_CPC_NOTIFY_MODEMSTATE)) {
    const otelnet_comport_t *port = (const otelnet_comport_t *)slot->state;
    uint8_t mask = (command == OTELNET_CPC_NOTIFY_LINESTATE) ? port->linestate_mask
                                                              : port->modemstate_mask;
    uint8_t shown = (uint8_t)(state & mask);

    rc = OTELNET_OK;
    if (shown != 0U) {
      rc = otelnet_comport_put(t, (uint8_t)(command + OTELNET_CPC_SERVER_OFFSET), shown, 1U);
    }
  }

  return rc;
}

int8_t otelnet_comport_flow(otelnet_t *t, bool suspend) {
  uint8_t offset = 0U;
  int8_t rc = otelnet_comport_side(t, &offset);

  if (rc == OTELNET_OK) {
    uint8_t code = suspend ? OTELNET_CPC_FLOWCONTROL_SUSPEND : OTELNET_CPC_FLOWCONTROL_RESUME;

    rc = otelnet_comport_put(t, (uint8_t)(code + offset), 0U, 0U);
  }

  return rc;
}

int8_t otelnet_comport_signature(otelnet_t *t, const uint8_t *text, size_t len) {
  uint8_t offset = 0U;
  int8_t rc = otelnet_comport_side(t, &offset);

  if (rc == OTELNET_OK && (text != NULL || len == 0U)) {
    rc = otelnet_i_send_sb(t, OTELNET_OPT_COM_PORT,
                           (uint8_t)(OTELNET_CPC_SIGNATURE + offset), text, len, false);
  } else {
    rc = OTELNET_ERR;
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief A side on: BINARY both ways, before serial data flows. The peer's side on (we are
 *        the access server): RFC 2217's first masks.
 */
static void otelnet_comport_on_change(otelnet_t *t, void *state, bool local, bool on) {
  if (!local && on) {
    otelnet_comport_t *port = (otelnet_comport_t *)state;

    port->linestate_mask = 0U;
    port->modemstate_mask = 0xFFU;
  }
  if (on) {
    (void)otelnet_i_request(t, OTELNET_OPT_BINARY, true, true);
    (void)otelnet_i_request(t, OTELNET_OPT_BINARY, false, true);
  }
}

/** @brief A client's command (we are the access server) or a server's answer (the client). */
static void otelnet_comport_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  uint8_t code = (len > 0U) ? data[0] : 0xFFU;

  (void)state;
  if (code <= OTELNET_CPC_LAST) {
    if (otelnet_i_sb_remote(t, OTELNET_OPT_COM_PORT)) {
      otelnet_comport_command(t, code, &data[1], len - 1U);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_COM_PORT);
    }
  } else if (code >= OTELNET_CPC_SERVER_OFFSET &&
             code <= OTELNET_CPC_SERVER_OFFSET + OTELNET_CPC_LAST) {
    if (otelnet_i_sb_local(t, OTELNET_OPT_COM_PORT)) {
      otelnet_comport_answer(t, (uint8_t)(code - OTELNET_CPC_SERVER_OFFSET), &data[1], len - 1U);
    } else {
      otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_COM_PORT);
    }
  } else {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_COM_PORT);
  }
}

/** @brief A client's command, checked; its value after the command byte. */
static void otelnet_comport_command(otelnet_t *t, uint8_t command, const uint8_t *data,
                                    size_t len) {
  uint8_t width = otelnet_comport_width(command);

  if (command == OTELNET_CPC_SIGNATURE) {
    otelnet_comport_event(t, command, 0U, len == 0U, data, len);
  } else if (command == OTELNET_CPC_NOTIFY_LINESTATE ||
             command == OTELNET_CPC_NOTIFY_MODEMSTATE) {
    /* Only the access server notifies. */
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_COM_PORT);
  } else if ((size_t)width != len) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_COM_PORT);
  } else if (width == 4U) {
    uint32_t baud = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                    ((uint32_t)data[2] << 8) | (uint32_t)data[3];

    otelnet_comport_event(t, command, baud, baud == 0U, NULL, 0U);
  } else if (width == 0U) {
    otelnet_comport_event(t, command, 0U, false, NULL, 0U);
  } else if (command == OTELNET_CPC_PURGE_DATA) {
    if (data[0] >= OTELNET_CPC_PURGE_RX && data[0] <= OTELNET_CPC_PURGE_BOTH) {
      otelnet_comport_event(t, command, data[0], false, NULL, 0U);
    } else {
      /* No current value to report: dropped. */
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_COM_PORT);
    }
  } else {
    bool query = false;

    if (otelnet_comport_setting(command, data[0], &query)) {
      otelnet_comport_event(t, command, data[0], query, NULL, 0U);
    } else {
      /* Outside the RFC's range: a query, so the answer gives the current setting. */
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_COM_PORT);
      otelnet_comport_event(t, command, 0U, true, NULL, 0U);
    }
  }
}

/** @brief An access server's answer or notification, by the client's command code. */
static void otelnet_comport_answer(otelnet_t *t, uint8_t command, const uint8_t *data,
                                   size_t len) {
  uint8_t width = otelnet_comport_width(command);

  if (command == OTELNET_CPC_NOTIFY_LINESTATE || command == OTELNET_CPC_NOTIFY_MODEMSTATE) {
    width = 1U;
  }
  if (command == OTELNET_CPC_SIGNATURE) {
    otelnet_comport_event(t, command, 0U, len == 0U, data, len);
  } else if ((size_t)width != len) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_COM_PORT);
  } else if (width == 4U) {
    otelnet_comport_event(t, command,
                          ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                              ((uint32_t)data[2] << 8) | (uint32_t)data[3],
                          false, NULL, 0U);
  } else if (width == 1U) {
    otelnet_comport_event(t, command, data[0], false, NULL, 0U);
  } else {
    otelnet_comport_event(t, command, 0U, false, NULL, 0U);
  }
}

/**
 * @brief Whether a SET-DATASIZE, -PARITY, -STOPSIZE or SET-CONTROL value is in RFC 2217's
 *        range; @p query tells the ones that ask for the current setting.
 */
static bool otelnet_comport_setting(uint8_t command, uint8_t value, bool *query) {
  bool ok = false;

  *query = (value == OTELNET_CPC_REQUEST);
  switch (command) {
  case OTELNET_CPC_SET_DATASIZE:
    ok = *query || (value >= 5U && value <= 8U);
    break;
  case OTELNET_CPC_SET_PARITY:
    ok = *query || (value >= OTELNET_CPC_PARITY_NONE && value <= OTELNET_CPC_PARITY_SPACE);
    break;
  case OTELNET_CPC_SET_STOPSIZE:
    ok = *query || (value >= OTELNET_CPC_STOPSIZE_1 && value <= OTELNET_CPC_STOPSIZE_1_5);
    break;
  case OTELNET_CPC_SET_CONTROL:
    *query = (value == OTELNET_CPC_CONTROL_FLOW_REQUEST) ||
             (value == OTELNET_CPC_CONTROL_BREAK_REQUEST) ||
             (value == OTELNET_CPC_CONTROL_DTR_REQUEST) ||
             (value == OTELNET_CPC_CONTROL_RTS_REQUEST) ||
             (value == OTELNET_CPC_CONTROL_INFLOW_REQUEST);
    ok = (value <= OTELNET_CPC_CONTROL_FLOW_DSR);
    break;
  default:
    /* SET-LINESTATE-MASK and SET-MODEMSTATE-MASK: every byte is a mask. */
    *query = false;
    ok = true;
    break;
  }

  return ok;
}

/**
 * @brief The size of a command's value: 4 (SET-BAUDRATE), 1, 0 (FLOWCONTROL-SUSPEND and
 *        -RESUME), or 0xFF for a command a client doesn't send with a value (SIGNATURE, the
 *        notifications, an unknown code).
 */
static uint8_t otelnet_comport_width(uint8_t command) {
  uint8_t width = 0xFFU;

  switch (command) {
  case OTELNET_CPC_SET_BAUDRATE:
    width = 4U;
    break;
  case OTELNET_CPC_SET_DATASIZE:
  case OTELNET_CPC_SET_PARITY:
  case OTELNET_CPC_SET_STOPSIZE:
  case OTELNET_CPC_SET_CONTROL:
  case OTELNET_CPC_SET_LINESTATE_MASK:
  case OTELNET_CPC_SET_MODEMSTATE_MASK:
  case OTELNET_CPC_PURGE_DATA:
    width = 1U;
    break;
  case OTELNET_CPC_FLOWCONTROL_SUSPEND:
  case OTELNET_CPC_FLOWCONTROL_RESUME:
    width = 0U;
    break;
  default:
    break;
  }

  return width;
}

/** @brief Raise @c OTELNET_EV_COMPORT. */
static void otelnet_comport_event(otelnet_t *t, uint8_t command, uint32_t value, bool query,
                                  const uint8_t *text, size_t len) {
  otelnet_event_t ev;

  otelnet_i_event(&ev, OTELNET_EV_COMPORT);
  ev.comport.command = command;
  ev.comport.value = value;
  ev.comport.query = query;
  ev.comport.text.ptr = text;
  ev.comport.text.len = len;
  otelnet_i_emit(t, &ev);
}

/** @brief IAC SB COM-PORT code value IAC SE, the value @p width bytes, most significant first. */
static int8_t otelnet_comport_put(otelnet_t *t, uint8_t code, uint32_t value, uint8_t width) {
  uint8_t bytes[4];

  for (uint8_t i = 0U; i < width; i++) {
    bytes[i] = (uint8_t)((value >> (8U * (uint8_t)(width - 1U - i))) & 0xFFU);
  }

  return otelnet_i_send_sb(t, OTELNET_OPT_COM_PORT, code, bytes, width, false);
}

/**
 * @brief Which side we are: the client (our COM-PORT on, @p offset 0) or the access server
 *        (the peer's on, @p offset 100).
 * @return @c OTELNET_OK, or @c OTELNET_ERR while COM-PORT is off.
 */
static int8_t otelnet_comport_side(const otelnet_t *t, uint8_t *offset) {
  int8_t rc = OTELNET_ERR;

  if (t != NULL && !t->ended) {
    if (otelnet_local_enabled(t, OTELNET_OPT_COM_PORT)) {
      *offset = 0U;
      rc = OTELNET_OK;
    } else if (otelnet_remote_enabled(t, OTELNET_OPT_COM_PORT)) {
      *offset = OTELNET_CPC_SERVER_OFFSET;
      rc = OTELNET_OK;
    } else {
      /* COM-PORT is off. */
    }
  }

  return rc;
}

/*################################### END OF FILE ######################################*/
