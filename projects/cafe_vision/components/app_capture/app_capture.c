// SPDX-License-Identifier: Apache-2.0
/* Thin owner of the Mosaico camera module, the ESP32-S31 hardware JPEG encoder and a PPA
 * client. Buffers live in PSRAM and are reused for every frame: no per-frame allocation. */
#include "app_capture.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "linux/videodev2.h"
#include "mosaico_module_camera.h"

static const char *TAG = "app_capture";

#define BUFFER_ALIGNMENT 128
#define JPEG_TIMEOUT_MS 1000
#define MIN_DOWNSCALE 1
#define MAX_DOWNSCALE 8

struct app_capture {
    app_capture_config_t config;
    mosaico_camera_handle_t camera;
    mosaico_camera_info_t info;
    bool streaming;
    jpeg_encoder_handle_t encoder;
    uint8_t *jpeg_buffer;
    size_t jpeg_capacity;
    ppa_client_handle_t ppa;
    uint8_t *bgr_buffer;
    size_t bgr_capacity;
    uint16_t bgr_width;
    uint16_t bgr_height;
    uint16_t *preview[APP_CAPTURE_PREVIEW_BUFFERS];
    size_t preview_capacity;
};

static size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static void release_resources(struct app_capture *c)
{
    if (c->ppa) {
        ppa_unregister_client(c->ppa);
        c->ppa = NULL;
    }
    if (c->encoder) {
        jpeg_del_encoder_engine(c->encoder);
        c->encoder = NULL;
    }
    heap_caps_free(c->jpeg_buffer);
    heap_caps_free(c->bgr_buffer);
    c->jpeg_buffer = NULL;
    c->bgr_buffer = NULL;
    for (size_t i = 0; i < APP_CAPTURE_PREVIEW_BUFFERS; ++i) {
        heap_caps_free(c->preview[i]);
        c->preview[i] = NULL;
    }
    if (c->camera) {
        if (c->streaming) {
            mosaico_camera_stop_stream(c->camera);
        }
        mosaico_camera_close(c->camera);
        mosaico_camera_del(c->camera);
        c->camera = NULL;
    }
}

esp_err_t app_capture_init(const app_capture_config_t *config, app_capture_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && out_handle, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(config->jpeg_quality >= 1 && config->jpeg_quality <= 100 &&
                        config->detect_downscale >= MIN_DOWNSCALE && config->detect_downscale <= MAX_DOWNSCALE,
                        ESP_ERR_INVALID_ARG, TAG, "invalid config");
    *out_handle = NULL;
    struct app_capture *c = calloc(1, sizeof(*c));
    ESP_RETURN_ON_FALSE(c, ESP_ERR_NO_MEM, TAG, "alloc");
    c->config = *config;

    mosaico_camera_config_t camera_config = MOSAICO_CAMERA_DEFAULT_CONFIG();
    camera_config.frame_timeout_ms = config->frame_timeout_ms;
    esp_err_t err = mosaico_camera_new(&camera_config, &c->camera);
    if (err == ESP_OK) {
        err = mosaico_camera_open(c->camera);
    }
    if (err == ESP_OK) {
        err = mosaico_camera_get_info(c->camera, &c->info);
    }
    if (err == ESP_OK && c->info.pixel_format != V4L2_PIX_FMT_UYVY) {
        ESP_LOGE(TAG, "camera negotiated unsupported format 0x%08" PRIx32, c->info.pixel_format);
        err = ESP_ERR_NOT_SUPPORTED;
    }
    if (err == ESP_OK) {
        const jpeg_encode_memory_alloc_cfg_t memory = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };
        c->jpeg_buffer = jpeg_alloc_encoder_mem(c->info.frame_buffer_size, &memory, &c->jpeg_capacity);
        err = c->jpeg_buffer ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        const jpeg_encode_engine_cfg_t engine = { .timeout_ms = JPEG_TIMEOUT_MS };
        err = jpeg_new_encoder_engine(&engine, &c->encoder);
    }
    if (err == ESP_OK) {
        const uint32_t out_w = c->info.width / config->detect_downscale;
        const uint32_t out_h = c->info.height / config->detect_downscale;
        c->bgr_width = (uint16_t)(config->detect_rotate_90 ? out_h : out_w);
        c->bgr_height = (uint16_t)(config->detect_rotate_90 ? out_w : out_h);
        c->bgr_capacity = align_up((size_t)out_w * out_h * 3U, BUFFER_ALIGNMENT);
        c->bgr_buffer = heap_caps_aligned_calloc(BUFFER_ALIGNMENT, 1, c->bgr_capacity,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        err = c->bgr_buffer ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && config->preview_size) {
        ESP_RETURN_ON_FALSE(config->preview_crop >= config->preview_size, ESP_ERR_INVALID_ARG, TAG, "preview crop");
        c->preview_capacity = align_up((size_t)config->preview_size * config->preview_size * sizeof(uint16_t),
                                       BUFFER_ALIGNMENT);
        for (size_t i = 0; i < APP_CAPTURE_PREVIEW_BUFFERS && err == ESP_OK; ++i) {
            c->preview[i] = heap_caps_aligned_calloc(BUFFER_ALIGNMENT, 1, c->preview_capacity,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
            err = c->preview[i] ? ESP_OK : ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        const ppa_client_config_t ppa_config = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1 };
        err = ppa_register_client(&ppa_config, &c->ppa);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "camera unavailable: %s", esp_err_to_name(err));
        release_resources(c);
        free(c);
        return err == ESP_ERR_NO_MEM || err == ESP_ERR_NOT_SUPPORTED ? err : ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "camera %" PRIu32 "x%" PRIu32 " @%" PRIu32 " fps, detector input %ux%u",
             c->info.width, c->info.height, c->info.frame_rate, c->bgr_width, c->bgr_height);
    *out_handle = c;
    return ESP_OK;
}

esp_err_t app_capture_get_info(app_capture_handle_t c, app_capture_info_t *out)
{
    ESP_RETURN_ON_FALSE(c && out, ESP_ERR_INVALID_ARG, TAG, "null args");
    *out = (app_capture_info_t) {
        .width = (uint16_t)c->info.width,
        .height = (uint16_t)c->info.height,
        .fps = (uint8_t)(c->info.frame_rate > 120 ? 120 : (c->info.frame_rate ? c->info.frame_rate : 15)),
        .frame_bytes = c->info.frame_buffer_size,
    };
    return ESP_OK;
}

esp_err_t app_capture_start(app_capture_handle_t c)
{
    ESP_RETURN_ON_FALSE(c, ESP_ERR_INVALID_ARG, TAG, "null");
    if (c->streaming) return ESP_OK;
    ESP_RETURN_ON_ERROR(mosaico_camera_start_stream(c->camera), TAG, "start stream");
    c->streaming = true;
    return ESP_OK;
}

esp_err_t app_capture_stop(app_capture_handle_t c)
{
    ESP_RETURN_ON_FALSE(c, ESP_ERR_INVALID_ARG, TAG, "null");
    if (!c->streaming) return ESP_OK;
    ESP_RETURN_ON_ERROR(mosaico_camera_stop_stream(c->camera), TAG, "stop stream");
    c->streaming = false;
    return ESP_OK;
}

esp_err_t app_capture_acquire(app_capture_handle_t c, app_capture_frame_t *out)
{
    ESP_RETURN_ON_FALSE(c && out && c->streaming, ESP_ERR_INVALID_STATE, TAG, "not streaming");
    mosaico_camera_frame_t *driver = calloc(1, sizeof(*driver));
    ESP_RETURN_ON_FALSE(driver, ESP_ERR_NO_MEM, TAG, "frame record");
    const esp_err_t err = mosaico_camera_get_frame(c->camera, driver);
    if (err != ESP_OK) {
        free(driver);
        return err;
    }
    *out = (app_capture_frame_t) {
        .data = driver->data,
        .size = driver->size,
        .width = (uint16_t)driver->width,
        .height = (uint16_t)driver->height,
        .bytes_per_line = driver->bytes_per_line ? driver->bytes_per_line : driver->width * 2U,
        .driver_frame = driver,
    };
    return ESP_OK;
}

esp_err_t app_capture_release(app_capture_handle_t c, app_capture_frame_t *frame)
{
    ESP_RETURN_ON_FALSE(c && frame && frame->driver_frame, ESP_ERR_INVALID_ARG, TAG, "bad frame");
    mosaico_camera_frame_t *driver = frame->driver_frame;
    const esp_err_t err = mosaico_camera_return_frame(c->camera, driver);
    free(driver);
    frame->driver_frame = NULL;
    frame->data = NULL;
    return err;
}

esp_err_t app_capture_encode_jpeg(app_capture_handle_t c, const app_capture_frame_t *frame, app_capture_jpeg_t *out)
{
    ESP_RETURN_ON_FALSE(c && frame && frame->data && out, ESP_ERR_INVALID_ARG, TAG, "bad args");
    const jpeg_encode_cfg_t config = {
        .height = frame->height,
        .width = frame->width,
        .src_type = JPEG_ENCODE_IN_FORMAT_YUV422,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV422,
        .image_quality = c->config.jpeg_quality,
    };
    uint32_t encoded = 0;
    ESP_RETURN_ON_ERROR(jpeg_encoder_process(c->encoder, &config, frame->data, (uint32_t)frame->size,
                                             c->jpeg_buffer, (uint32_t)c->jpeg_capacity, &encoded),
                        TAG, "jpeg encode");
    *out = (app_capture_jpeg_t) { .data = c->jpeg_buffer, .size = encoded };
    return ESP_OK;
}

esp_err_t app_capture_to_bgr(app_capture_handle_t c, const app_capture_frame_t *frame, app_capture_bgr_t *out)
{
    ESP_RETURN_ON_FALSE(c && frame && frame->data && out, ESP_ERR_INVALID_ARG, TAG, "bad args");
    ESP_RETURN_ON_FALSE((frame->bytes_per_line % 2U) == 0 && frame->bytes_per_line / 2U >= frame->width,
                        ESP_ERR_INVALID_SIZE, TAG, "invalid stride");
    ESP_RETURN_ON_ERROR(esp_cache_msync((void *)frame->data, frame->size,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE),
                        TAG, "invalidate frame");
    const float scale = 1.0f / (float)c->config.detect_downscale;
    const bool rotate = c->config.detect_rotate_90;
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer = frame->data,
            .pic_w = frame->bytes_per_line / 2U,
            .pic_h = frame->height,
            .block_w = frame->width,
            .block_h = frame->height,
            .srm_cm = PPA_SRM_COLOR_MODE_YUV422_UYVY,
            .yuv_range = PPA_COLOR_RANGE_LIMIT,
            .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601,
        },
        .out = {
            .buffer = c->bgr_buffer,
            .buffer_size = c->bgr_capacity,
            .pic_w = c->bgr_width,
            .pic_h = c->bgr_height,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = rotate ? PPA_SRM_ROTATION_ANGLE_90 : PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = scale,
        .scale_y = scale,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(c->ppa, &op), TAG, "ppa convert");
    ESP_RETURN_ON_ERROR(esp_cache_msync(c->bgr_buffer, c->bgr_capacity,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE),
                        TAG, "invalidate bgr");
    *out = (app_capture_bgr_t) { .data = c->bgr_buffer, .width = c->bgr_width, .height = c->bgr_height };
    return ESP_OK;
}

static uint32_t align_down_even(uint32_t value)
{
    return value & ~1U;
}

esp_err_t app_capture_to_preview(app_capture_handle_t c, const app_capture_frame_t *frame, uint8_t slot,
                                 app_capture_preview_t *out)
{
    ESP_RETURN_ON_FALSE(c && frame && frame->data && out && slot < APP_CAPTURE_PREVIEW_BUFFERS && c->preview[slot],
                        ESP_ERR_INVALID_ARG, TAG, "bad args");
    const uint32_t crop = c->config.preview_crop;
    const uint32_t size = c->config.preview_size;
    ESP_RETURN_ON_FALSE(frame->width >= crop && frame->height >= crop, ESP_ERR_INVALID_SIZE, TAG,
                        "frame smaller than preview crop");
    ESP_RETURN_ON_ERROR(esp_cache_msync((void *)frame->data, frame->size,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE),
                        TAG, "invalidate frame");
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer = frame->data,
            .pic_w = frame->bytes_per_line / 2U,
            .pic_h = frame->height,
            .block_w = crop,
            .block_h = crop,
            .block_offset_x = align_down_even((frame->width - crop) / 2U),
            .block_offset_y = align_down_even((frame->height - crop) / 2U),
            .srm_cm = PPA_SRM_COLOR_MODE_YUV422_UYVY,
            .yuv_range = PPA_COLOR_RANGE_LIMIT,
            .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601,
        },
        .out = {
            .buffer = c->preview[slot],
            .buffer_size = c->preview_capacity,
            .pic_w = size,
            .pic_h = size,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = c->config.preview_rotate_270 ? PPA_SRM_ROTATION_ANGLE_270 : PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)size / (float)crop,
        .scale_y = (float)size / (float)crop,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(c->ppa, &op), TAG, "ppa preview");
    ESP_RETURN_ON_ERROR(esp_cache_msync(c->preview[slot], c->preview_capacity,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE),
                        TAG, "invalidate preview");
    *out = (app_capture_preview_t) {
        .pixels = c->preview[slot], .width = (uint16_t)size, .height = (uint16_t)size,
        .stride_bytes = size * sizeof(uint16_t),
    };
    return ESP_OK;
}

esp_err_t app_capture_deinit(app_capture_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "null");
    if (*handle) {
        release_resources(*handle);
        free(*handle);
        *handle = NULL;
    }
    return ESP_OK;
}
