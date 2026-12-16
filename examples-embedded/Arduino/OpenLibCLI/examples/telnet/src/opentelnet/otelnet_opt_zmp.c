/**
 * @file otelnet_opt_zmp.c
 * @brief ZMP, the Zenith MUD Protocol (see otelnet_opt_zmp.h).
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
#include "otelnet_opt_zmp.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief What ends each string. */
#define OTELNET_ZMP_END 0x00U

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_zmp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: a command has no limit; 16 is a working minimum. */
const otelnet_option_t otelnet_opt_zmp = {OTELNET_OPT_ZMP, 16U, NULL, otelnet_zmp_on_sb, 0U};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_zmp_send(otelnet_t *t, const char *const *argv, size_t argc) {
  static const uint8_t end = OTELNET_ZMP_END;
  int8_t rc = OTELNET_ERR;
  bool ok = (t != NULL) && !t->ended && (argv != NULL) && (argc > 0U) && (argv[0] != NULL) &&
            (argv[0][0] != '\0');

  for (size_t i = 1U; ok && i < argc; i++) {
    ok = (argv[i] != NULL);
  }
  if (ok &&
      (otelnet_local_enabled(t, OTELNET_OPT_ZMP) || otelnet_remote_enabled(t, OTELNET_OPT_ZMP))) {
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_i_msg_sb_begin(&m, OTELNET_OPT_ZMP);
    for (size_t i = 0U; i < argc; i++) {
      otelnet_i_msg_put_escaped(&m, (const uint8_t *)argv[i], strlen(argv[i]));
      otelnet_i_msg_put(&m, &end, 1U);
    }
    rc = otelnet_i_msg_sb_end(&m);
  }

  return rc;
}

bool otelnet_zmp_arg(const otelnet_event_t *ev, size_t index, otelnet_bytes_t *arg) {
  bool found = false;

  if (ev != NULL && arg != NULL && ev->type == OTELNET_EV_ZMP && index < (size_t)ev->zmp.argc) {
    const uint8_t *data = ev->zmp.data.ptr;
    size_t start = 0U;
    size_t n = 0U;

    /* A checked block: argc strings, each ending in NUL */
    for (size_t i = 0U; i < ev->zmp.data.len && !found; i++) {
      if (data[i] == OTELNET_ZMP_END) {
        if (n == index) {
          arg->ptr = &data[start];
          arg->len = i - start;
          found = true;
        }
        n++;
        start = i + 1U;
      }
    }
  }

  return found;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief A command, while ZMP is on on either side: checked, then its event. */
static void otelnet_zmp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  if (!otelnet_i_sb_local(t, OTELNET_OPT_ZMP) && !otelnet_i_sb_remote(t, OTELNET_OPT_ZMP)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_ZMP);
  } else if (len == 0U || data[0] == OTELNET_ZMP_END || data[len - 1U] != OTELNET_ZMP_END) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_ZMP);
  } else {
    size_t argc = 0U;
    otelnet_event_t ev;

    for (size_t i = 0U; i < len; i++) {
      if (data[i] == OTELNET_ZMP_END) {
        argc++;
      }
    }
    if (argc > UINT16_MAX) {
      otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_ZMP);
    } else {
      otelnet_i_event(&ev, OTELNET_EV_ZMP);
      ev.zmp.data.ptr = data;
      ev.zmp.data.len = len;
      ev.zmp.argc = (uint16_t)argc;
      otelnet_i_emit(t, &ev);
    }
  }
}

/*################################### END OF FILE ######################################*/
