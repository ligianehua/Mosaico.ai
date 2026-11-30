// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** C facade over esp-dl human face detection; contracts in ../README.md. */
typedef struct app_detect *app_detect_handle_t;

#define APP_DETECT_MAX_FACES 16

typedef struct {
    int16_t x0, y0, x1, y1;  /**< Box in detector-input pixels, inclusive corners. */
    uint8_t score_percent;   /**< 0..100 */
} app_detect_box_t;

typedef struct {
    uint8_t count;                                 /**< Faces kept, 0..APP_DETECT_MAX_FACES. */
    uint8_t dropped;                               /**< Faces beyond the array capacity. */
    uint32_t inference_ms;                         /**< Wall time of the last run. */
    app_detect_box_t boxes[APP_DETECT_MAX_FACES];
} app_detect_result_t;

/** Load the Kconfig-selected model eagerly (PSRAM heavy); returns ESP_ERR_NO_MEM on failure. */
esp_err_t app_detect_create(app_detect_handle_t *out_handle);

/** Run on a BGR888 image; blocking, 20-100 ms on ESP32-S31 depending on the model. */
esp_err_t app_detect_run(app_detect_handle_t handle, const uint8_t *bgr888, uint16_t width, uint16_t height,
                         app_detect_result_t *out_result);

void app_detect_destroy(app_detect_handle_t *handle);

#ifdef __cplusplus
}
#endif
