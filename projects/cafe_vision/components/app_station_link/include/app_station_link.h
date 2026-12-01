// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/** HTTP pull API for the analysis station; contracts and endpoints in ../README.md. */
typedef struct app_station_link *app_station_link_handle_t;

typedef struct {
    uint16_t port;               /**< TCP port, default 80. */
    const char *token;           /**< Optional bearer token; NULL or "" disables auth (LAN only). */
    const char *device_name;     /**< Reported in /api/status. */
} app_station_link_config_t;

#define APP_STATION_LINK_DEFAULT_CONFIG() { .port = 80, .token = NULL, .device_name = "cafe-node" }

/** Start the server; storage must stay valid until stop. */
esp_err_t app_station_link_start(const app_station_link_config_t *config, app_storage_handle_t storage,
                                 app_station_link_handle_t *out_handle);

/** True when an authenticated station request arrived within window_ms. */
bool app_station_link_seen_within(app_station_link_handle_t handle, uint32_t window_ms);

esp_err_t app_station_link_stop(app_station_link_handle_t *handle);

#ifdef __cplusplus
}
#endif
