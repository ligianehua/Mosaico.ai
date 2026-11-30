// SPDX-License-Identifier: Apache-2.0
#include "app_detect.h"

#include <list>
#include <new>

#include "dl_image_define.hpp"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "human_face_detect.hpp"

static const char *TAG = "app_detect";

struct app_detect {
    HumanFaceDetect *model;
};

extern "C" esp_err_t app_detect_create(app_detect_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(out_handle, ESP_ERR_INVALID_ARG, TAG, "null");
    *out_handle = nullptr;
    auto *d = new (std::nothrow) app_detect{};
    ESP_RETURN_ON_FALSE(d, ESP_ERR_NO_MEM, TAG, "alloc");
    /* lazy_load=false: fail at boot rather than on the first customer. */
    d->model = new (std::nothrow) HumanFaceDetect(
        static_cast<HumanFaceDetect::model_type_t>(CONFIG_DEFAULT_HUMAN_FACE_DETECT_MODEL), false);
    if (!d->model) {
        delete d;
        return ESP_ERR_NO_MEM;
    }
    *out_handle = d;
    ESP_LOGI(TAG, "face detector ready (model %d)", CONFIG_DEFAULT_HUMAN_FACE_DETECT_MODEL);
    return ESP_OK;
}

extern "C" esp_err_t app_detect_run(app_detect_handle_t d, const uint8_t *bgr888, uint16_t width, uint16_t height,
                                    app_detect_result_t *out)
{
    ESP_RETURN_ON_FALSE(d && d->model && bgr888 && width && height && out, ESP_ERR_INVALID_ARG, TAG, "bad args");
    *out = app_detect_result_t{};
    const dl::image::img_t img = {
        .data = const_cast<uint8_t *>(bgr888),
        .width = width,
        .height = height,
        .pix_type = dl::image::DL_IMAGE_PIX_TYPE_BGR888,
    };
    const int64_t start = esp_timer_get_time();
    std::list<dl::detect::result_t> &results = d->model->run(img);
    out->inference_ms = static_cast<uint32_t>((esp_timer_get_time() - start) / 1000);
    for (const auto &r : results) {
        if (out->count >= APP_DETECT_MAX_FACES) {
            ++out->dropped;
            continue;
        }
        app_detect_box_t &b = out->boxes[out->count++];
        b.x0 = static_cast<int16_t>(r.box[0]);
        b.y0 = static_cast<int16_t>(r.box[1]);
        b.x1 = static_cast<int16_t>(r.box[2]);
        b.y1 = static_cast<int16_t>(r.box[3]);
        const float score = r.score < 0.f ? 0.f : (r.score > 1.f ? 1.f : r.score);
        b.score_percent = static_cast<uint8_t>(score * 100.f + 0.5f);
    }
    return ESP_OK;
}

extern "C" void app_detect_destroy(app_detect_handle_t *handle)
{
    if (handle && *handle) {
        delete (*handle)->model;
        delete *handle;
        *handle = nullptr;
    }
}
