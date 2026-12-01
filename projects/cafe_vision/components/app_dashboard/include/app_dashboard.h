// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque dashboard controller; ownership and threading contracts: ../README.md. */
typedef struct app_dashboard *app_dashboard_handle_t;

/** Number of hourly buckets shown on the chart; bucket 0 is APP_DASHBOARD_FIRST_HOUR. */
#define APP_DASHBOARD_HOURLY_BUCKETS 12
#define APP_DASHBOARD_FIRST_HOUR 8

typedef enum {
    APP_DASHBOARD_CAPTURE_RECORDING, /**< A clip is being written. */
    APP_DASHBOARD_CAPTURE_STANDBY,   /**< Camera streams, nothing worth recording. */
    APP_DASHBOARD_CAPTURE_NO_CAMERA, /**< Camera module absent or failed. */
    APP_DASHBOARD_CAPTURE_EXPORTING, /**< A USB host owns the clip volume; recording paused. */
} app_dashboard_capture_state_t;

typedef enum {
    APP_DASHBOARD_SYNC_OK,      /**< Station pulled everything pending. */
    APP_DASHBOARD_SYNC_PENDING, /**< Clips or metrics wait for the station. */
    APP_DASHBOARD_SYNC_OFFLINE, /**< No transport to the station. */
} app_dashboard_sync_state_t;

/** Value copy pushed to the screen; all counters are clamped to what fits. */
typedef struct {
    uint32_t visitors_today;                        /**< 0..9999 distinct visits since midnight. */
    uint8_t in_frame;                               /**< 0..99 people in the current frame. */
    uint16_t dwell_minutes;                         /**< 0..999 current average dwell. */
    uint16_t hourly[APP_DASHBOARD_HOURLY_BUCKETS];  /**< Visits per hour from FIRST_HOUR. */
    uint8_t storage_percent;                        /**< 0..100 used share of clip storage. */
    uint16_t clips_today;                           /**< 0..9999 clips written since midnight. */
    uint16_t clips_pending;                         /**< 0..9999 clips not yet pulled. */
} app_dashboard_metrics_t;

/** Diagnostics copy; no pointers into private controller state. */
typedef struct {
    app_dashboard_metrics_t metrics;
    app_dashboard_capture_state_t capture;
    app_dashboard_sync_state_t sync;
    esp_gsp_err_t last_error;   /**< Most recent setter error, or ESP_GSP_OK. */
} app_dashboard_snapshot_t;

/** Create a controller for ui; the caller owns *out_handle and ui must outlive it.
 * Returns ESP_GSP_OK or a GSP error; clears *out_handle on failure. */
esp_gsp_err_t app_dashboard_create(esp_gsp_handle_t ui, app_dashboard_handle_t *out_handle);

/** Push a metrics snapshot to the screen; metrics is copied before returning.
 * Returns ESP_GSP_OK, ESP_GSP_ERR_INVALID_ARG, or the first setter error. */
esp_gsp_err_t app_dashboard_set_metrics(app_dashboard_handle_t handle,
                                        const app_dashboard_metrics_t *metrics);

/** Show the capture state pill. Returns ESP_GSP_OK or the first setter error. */
esp_gsp_err_t app_dashboard_set_capture_state(app_dashboard_handle_t handle,
                                              app_dashboard_capture_state_t state);

/** Show the station sync state. Returns ESP_GSP_OK or the first setter error. */
esp_gsp_err_t app_dashboard_set_sync_state(app_dashboard_handle_t handle,
                                           app_dashboard_sync_state_t state);

/** Show the wall clock; hour 0..23, minute 0..59. Returns ESP_GSP_OK or an error. */
esp_gsp_err_t app_dashboard_set_clock(app_dashboard_handle_t handle, uint8_t hour, uint8_t minute);

/** Copy diagnostics to out_snapshot; both arguments must be non-NULL.
 * Returns ESP_GSP_OK or ESP_GSP_ERR_INVALID_ARG; output unchanged on error. */
esp_gsp_err_t app_dashboard_read(app_dashboard_handle_t handle, app_dashboard_snapshot_t *out_snapshot);

/** Release the controller and clear *handle; keep the borrowed ui alive.
 * Quiesce other callers first. Returns ESP_GSP_OK or ESP_GSP_ERR_INVALID_ARG. */
esp_gsp_err_t app_dashboard_destroy(app_dashboard_handle_t *handle);

#ifdef __cplusplus
}
#endif
