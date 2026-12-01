// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "avi_writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Clip and metrics storage on a mounted FAT volume with a ring policy; contracts: ../README.md.
 * The backend (onboard SPI NAND today, SD card on the production board) is selected at init. */
typedef struct app_storage *app_storage_handle_t;

typedef enum {
    APP_STORAGE_BACKEND_NAND,   /**< Onboard SPI NAND through the BSP (ESP-Mosaico). */
    APP_STORAGE_BACKEND_SDCARD, /**< Reserved for the production board; returns ESP_ERR_NOT_SUPPORTED. */
    APP_STORAGE_BACKEND_PREMOUNTED, /**< Volume mounted by another owner (USB export build). */
} app_storage_backend_t;

typedef struct {
    app_storage_backend_t backend;
    const char *mount_point;     /**< VFS prefix, e.g. "/store". */
    uint8_t reserve_percent;     /**< 1..50: keep at least this much free by pruning old clips. */
    uint32_t max_clip_bytes;     /**< Hard cap per clip; the writer refuses frames beyond it. */
    bool format_if_mount_failed; /**< First boot on a blank volume formats it. */
} app_storage_config_t;

#define APP_STORAGE_DEFAULT_CONFIG() { \
    .backend = APP_STORAGE_BACKEND_NAND, .mount_point = "/store", .reserve_percent = 15, \
    .max_clip_bytes = 12u * 1024u * 1024u, .format_if_mount_failed = true }

#define APP_STORAGE_CLIP_DIR "clips"
#define APP_STORAGE_METRICS_DIR "metrics"
#define APP_STORAGE_PATH_MAX 96

typedef struct {
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint8_t used_percent;      /**< 0..100 of the whole volume. */
    uint32_t clip_count;       /**< Finished clips present on the volume. */
    uint32_t pending_count;    /**< Clips not yet marked as pulled by the station. */
} app_storage_stats_t;

/** Opaque clip being written; one at a time per storage handle. */
typedef struct app_storage_clip *app_storage_clip_handle_t;

/** Mount the backend and create the directory layout; the caller owns *out_handle. */
esp_err_t app_storage_init(const app_storage_config_t *config, app_storage_handle_t *out_handle);

/** VFS prefix the volume is mounted at; valid for the handle's lifetime. */
const char *app_storage_mount_point(app_storage_handle_t handle);

/** Refresh volume statistics; walks the clip directory, so call at most once per second. */
esp_err_t app_storage_stats(app_storage_handle_t handle, app_storage_stats_t *out_stats);

/** Start a clip named by unix_time (seconds) and sequence; prunes old clips first when the
 * free reserve is below the configured share. Fails with ESP_ERR_INVALID_STATE while another
 * clip is open and ESP_ERR_NO_MEM when pruning cannot free enough space. */
esp_err_t app_storage_clip_begin(app_storage_handle_t handle, uint32_t unix_time, uint16_t width,
                                 uint16_t height, uint8_t fps, app_storage_clip_handle_t *out_clip);

/** Append one JPEG frame; ESP_ERR_NO_MEM once max_clip_bytes would be exceeded. */
esp_err_t app_storage_clip_write(app_storage_clip_handle_t clip, const void *jpeg, size_t size);

/** Finalize and close; also writes the sidecar JSON with people/frames. clip is invalid after. */
esp_err_t app_storage_clip_end(app_storage_clip_handle_t clip, uint8_t peak_people);

/** Append one line of JSON metrics to today's metrics/YYYYMMDD.jsonl. */
esp_err_t app_storage_metrics_append(app_storage_handle_t handle, uint32_t unix_time, const char *json_line);

/** Mark a clip as pulled by the station (renames .avi to .avi.done is not used; a marker file). */
esp_err_t app_storage_clip_mark_pulled(app_storage_handle_t handle, const char *clip_name);

/** Unmount and release; any open clip must be ended first. */
esp_err_t app_storage_deinit(app_storage_handle_t *handle);

#ifdef __cplusplus
}
#endif
