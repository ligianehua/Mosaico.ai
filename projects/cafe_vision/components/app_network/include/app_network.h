// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Wi-Fi station, SNTP time and mDNS for the node; contracts in ../README.md.
 * A singleton: the board has one radio and one hostname. */

typedef struct {
    char ssid[33];
    char password[65];
} app_network_credentials_t;

/** Called from the event task the first time an IP address is obtained; keep it short. */
typedef void (*app_network_ready_cb_t)(void *ctx);

/** Bring up Wi-Fi STA with credentials (copied, then the caller zeroizes its copy), start
 * SNTP and mDNS with the Kconfig hostname. Returns ESP_ERR_INVALID_STATE if already started. */
esp_err_t app_network_start(const app_network_credentials_t *credentials,
                            app_network_ready_cb_t on_ready, void *ctx);

bool app_network_is_connected(void);
bool app_network_time_synced(void);

/** Copy the dotted IPv4 address or "-" when disconnected. */
esp_err_t app_network_get_ip(char *out, size_t out_size);

/** Advertise a service (e.g. "_cafe-node", "_tcp", 80) once mDNS is up; safe before connect. */
esp_err_t app_network_advertise(const char *service_type, const char *proto, uint16_t port);

#ifdef __cplusplus
}
#endif
