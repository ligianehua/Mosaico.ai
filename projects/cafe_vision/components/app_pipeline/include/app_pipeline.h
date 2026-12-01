// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_dashboard.h"
#include "app_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Capture -> detect -> metrics -> record -> dashboard loop; contracts in ../README.md. */
typedef struct app_pipeline *app_pipeline_handle_t;

typedef struct {
    uint8_t detect_every_n_frames;  /**< 1..30: run the detector on every Nth frame. */
    uint8_t record_fps;             /**< 1..30: frames per second written to clips. */
    uint32_t post_roll_ms;          /**< Keep recording this long after the last person left. */
    uint32_t max_clip_ms;           /**< Split clips at this length while people stay. */
    uint32_t camera_retry_ms;       /**< Retry camera discovery at this interval. */
    uint32_t metrics_period_ms;     /**< Append a metrics JSON line this often. */
    bool (*station_online)(void *ctx); /**< Optional: reports whether the station is reachable. */
    void *station_ctx;
} app_pipeline_config_t;

#define APP_PIPELINE_DEFAULT_CONFIG() { \
    .detect_every_n_frames = 5, .record_fps = 10, .post_roll_ms = 5000, \
    .max_clip_ms = 60000, .camera_retry_ms = 5000, .metrics_period_ms = 60000 }

/** Start the pipeline task; dashboard may be NULL (headless node), storage must be mounted.
 * The caller owns both handles and must keep them alive until app_pipeline_stop(). */
esp_err_t app_pipeline_start(const app_pipeline_config_t *config, app_dashboard_handle_t dashboard,
                             app_storage_handle_t storage, app_pipeline_handle_t *out_handle);

/** Stop recording and close the open clip; blocks until the clip is closed (max ~3 s).
 * Used before the volume is handed to a USB host. Idempotent. */
esp_err_t app_pipeline_suspend_recording(app_pipeline_handle_t handle);

/** Allow recording again after a suspend. Idempotent. */
void app_pipeline_resume_recording(app_pipeline_handle_t handle);

/** Stop the task, close any open clip and free; clears *handle. */
esp_err_t app_pipeline_stop(app_pipeline_handle_t *handle);

#ifdef __cplusplus
}
#endif
