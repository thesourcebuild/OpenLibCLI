/**
 * @file wifi_prov_mgr_pico_w.h
 * @brief wifi_prov_mgr port for the Pico SDK on the Pico W / Pico 2 W (pico_cyw43_arch with
 *        lwIP, bare-metal superloop).
 *
 * Built and tested with pico_cyw43_arch_lwip_threadsafe_background. No lock: the manager
 * and `show wifi` both run in the superloop. Blocking: only radio_restart(), while the chip
 * powers up and loads its firmware.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_PROV_MGR_PICO_W_H
#define WIFI_PROV_MGR_PICO_W_H

#include "wifi_prov_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fill @p port. The station interface must be enabled (cyw43_arch_enable_sta_mode())
 *  before wifi_prov_mgr_start(). */
void wifi_prov_mgr_pico_w_port(wifi_prov_mgr_port_t *port);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_PROV_MGR_PICO_W_H */
