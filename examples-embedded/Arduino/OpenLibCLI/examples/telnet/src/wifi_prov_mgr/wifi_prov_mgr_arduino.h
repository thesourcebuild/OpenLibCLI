/**
 * @file wifi_prov_mgr_arduino.h
 * @brief wifi_prov_mgr port for Arduino: the ESP32 core (3.0 or later), arduino-pico (Pico
 *        W / Pico 2 W) and the UNO R4 WiFi (WiFiS3). One file per core, each built only on
 *        its own board, so all of them sit in the sketch's one folder.
 *
 * No lock: the manager and `show wifi` both run in loop(). The UNO R4's status is a serial
 * round trip to its WiFi module: give it a poll period of 250 ms. See README.md for each
 * core's calls, what they block on, and its limits.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_PROV_MGR_ARDUINO_H
#define WIFI_PROV_MGR_ARDUINO_H

#include <stdbool.h>
#include "wifi_prov_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialise the port for this board's core and fill @p port. Call in setup(), before
 * WiFi.mode(WIFI_STA) (the UNO R4 has no mode(): its begin() selects station mode).
 * Returns false when a step failed.
 */
bool wifi_prov_mgr_arduino_port(wifi_prov_mgr_port_t *port);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_PROV_MGR_ARDUINO_H */
