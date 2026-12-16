/**
 * @file otelnet_opt_gmcp.c
 * @brief GMCP, the Generic MUD Communication Protocol (see otelnet_opt_gmcp.h).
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
#include "otelnet_opt_gmcp.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief What separates the package and message from the data. */
#define OTELNET_GMCP_SPACE 0x20U

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static void otelnet_gmcp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len);

/*=======================================================================================
 * Public Variables
 *=======================================================================================*/

/* min_sb: a message has no limit; 32 is a working minimum. */
const otelnet_option_t otelnet_opt_gmcp = {OTELNET_OPT_GMCP, 32U, NULL, otelnet_gmcp_on_sb, 0U};

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

int8_t otelnet_gmcp_send(otelnet_t *t, const char *package, const uint8_t *data, size_t len) {
  int8_t rc = OTELNET_ERR;
  size_t package_len = (package != NULL) ? strlen(package) : 0U;

  if (t != NULL && !t->ended && package_len > 0U &&
      memchr(package, (int)OTELNET_GMCP_SPACE, package_len) == NULL &&
      (data != NULL || len == 0U) &&
      (otelnet_local_enabled(t, OTELNET_OPT_GMCP) || otelnet_remote_enabled(t, OTELNET_OPT_GMCP))) {
    otelnet_msg_t m;

    otelnet_i_msg_begin(&m, t, false);
    otelnet_i_msg_sb_begin(&m, OTELNET_OPT_GMCP);
    otelnet_i_msg_put_escaped(&m, (const uint8_t *)package, package_len);
    if (len > 0U) {
      otelnet_i_msg_put_byte(&m, OTELNET_GMCP_SPACE);
      otelnet_i_msg_put_escaped(&m, data, len);
    }
    rc = otelnet_i_msg_sb_end(&m);
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/** @brief A message, while GMCP is on on either side: its package, and its data after the
 *         first space. */
static void otelnet_gmcp_on_sb(otelnet_t *t, void *state, uint8_t *data, size_t len) {
  (void)state;
  if (!otelnet_i_sb_local(t, OTELNET_OPT_GMCP) && !otelnet_i_sb_remote(t, OTELNET_OPT_GMCP)) {
    otelnet_i_warn(t, OTELNET_WARN_SB_NOT_ON, OTELNET_OPT_GMCP);
  } else if (len == 0U || data[0] == OTELNET_GMCP_SPACE) {
    otelnet_i_warn(t, OTELNET_WARN_SB_MALFORMED, OTELNET_OPT_GMCP);
  } else {
    const uint8_t *space = (const uint8_t *)memchr(data, (int)OTELNET_GMCP_SPACE, len);
    size_t package_len = (space != NULL) ? (size_t)(space - data) : len;
    otelnet_event_t ev;

    otelnet_i_event(&ev, OTELNET_EV_GMCP);
    ev.gmcp.package.ptr = data;
    ev.gmcp.package.len = package_len;
    if (package_len < len) {
      ev.gmcp.data.ptr = &data[package_len + 1U];
      ev.gmcp.data.len = len - package_len - 1U;
    }
    otelnet_i_emit(t, &ev);
  }
}

/*################################### END OF FILE ######################################*/
