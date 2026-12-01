// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Camera module + hardware JPEG encoder + PPA downscale; contracts in ../README.md. */
typedef struct app_capture *app_capture_handle_t;

typedef struct {
    uint8_t jpeg_quality;      /**< 1..100 hardware JPEG quality for clips. */
    uint8_t detect_downscale;  /**< 1..8: detector input is the frame divided by this. */
    bool detect_rotate_90;     /**< Rotate the detector input 90° (module mounted portrait). */
    uint32_t frame_timeout_ms; /**< Wait for a frame before reporting ESP_ERR_TIMEOUT. */
    uint16_t preview_size;     /**< Square RGB565 preview edge in px (0 disables preview buffers). */
    uint16_t preview_crop;     /**< Square source crop edge taken from the frame center, >= preview_size. */
    bool preview_rotate_270;   /**< Rotate the preview so the screen shows the scene upright. */
} app_capture_config_t;

#define APP_CAPTURE_DEFAULT_CONFIG() { \
    .jpeg_quality = 80, .detect_downscale = 2, .detect_rotate_90 = true, .frame_timeout_ms = 1000, \
    .preview_size = 384, .preview_crop = 640, .preview_rotate_270 = true }

#define APP_CAPTURE_PREVIEW_BUFFERS 2

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t fps;             /**< Sensor nominal rate; the pipeline may use fewer frames. */
    size_t frame_bytes;
} app_capture_info_t;

/** Borrowed camera frame; release it before the next acquire. */
typedef struct {
    const uint8_t *data;     /**< UYVY pixels owned by the camera driver. */
    size_t size;
    uint16_t width;
    uint16_t height;
    uint32_t bytes_per_line;
    void *driver_frame;      /**< Private: driver bookkeeping. */
} app_capture_frame_t;

/** Encoded JPEG in a buffer owned by the capture handle; valid until the next encode. */
typedef struct {
    const uint8_t *data;
    size_t size;
} app_capture_jpeg_t;

/** Downscaled BGR888 image owned by the capture handle; valid until the next conversion. */
typedef struct {
    const uint8_t *data;
    uint16_t width;
    uint16_t height;
} app_capture_bgr_t;

/** Discover and open the left-slot camera, allocate encoder and conversion buffers.
 * Returns ESP_ERR_NOT_FOUND when no camera module answers; the caller may retry later. */
esp_err_t app_capture_init(const app_capture_config_t *config, app_capture_handle_t *out_handle);

esp_err_t app_capture_get_info(app_capture_handle_t handle, app_capture_info_t *out_info);

/** Start/stop streaming. All borrowed frames must be released before stop. */
esp_err_t app_capture_start(app_capture_handle_t handle);
esp_err_t app_capture_stop(app_capture_handle_t handle);

/** Borrow the next frame; ESP_ERR_TIMEOUT when the sensor stalls. */
esp_err_t app_capture_acquire(app_capture_handle_t handle, app_capture_frame_t *out_frame);
esp_err_t app_capture_release(app_capture_handle_t handle, app_capture_frame_t *frame);

/** Hardware-encode a borrowed frame to JPEG. */
esp_err_t app_capture_encode_jpeg(app_capture_handle_t handle, const app_capture_frame_t *frame,
                                  app_capture_jpeg_t *out_jpeg);

/** PPA-convert a borrowed frame to downscaled (and optionally rotated) BGR888 for the detector. */
esp_err_t app_capture_to_bgr(app_capture_handle_t handle, const app_capture_frame_t *frame,
                             app_capture_bgr_t *out_bgr);

/** Preview frame in a handle-owned RGB565 buffer; slot selects one of APP_CAPTURE_PREVIEW_BUFFERS. */
typedef struct {
    uint16_t *pixels;
    uint16_t width;
    uint16_t height;
    size_t stride_bytes;
} app_capture_preview_t;

/** PPA center-crop + scale (+ rotate) a borrowed frame into preview buffer `slot`. The caller
 * owns slot bookkeeping (a buffer handed to the renderer stays in use until released). */
esp_err_t app_capture_to_preview(app_capture_handle_t handle, const app_capture_frame_t *frame, uint8_t slot,
                                 app_capture_preview_t *out_preview);

/** Stop, close and free everything; clears *handle. */
esp_err_t app_capture_deinit(app_capture_handle_t *handle);

#ifdef __cplusplus
}
#endif
