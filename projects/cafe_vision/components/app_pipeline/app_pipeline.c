// SPDX-License-Identifier: Apache-2.0
/* One FreeRTOS task owns the camera and drives everything else:
 *
 *   acquire frame -> [every N] PPA downscale -> face detect -> metrics.observe
 *                 -> [recording] JPEG encode -> storage.clip_write
 *                 -> release frame
 *   every second: dashboard metrics / storage stats / clock
 *   every metrics_period: metrics JSON line
 *
 * Recording policy: a clip starts when presence starts, ends post_roll_ms after
 * presence ends, and is split at max_clip_ms while people stay. Pre-roll is not
 * buffered: the detector latency (N frames) is the only lead the clip misses. */
#include "app_pipeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_capture.h"
#include "app_detect.h"
#include "app_metrics.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_pipeline";

#define TASK_STACK_BYTES (12 * 1024)
#define TASK_PRIORITY 5
#define TASK_CORE 1
#define DASHBOARD_PERIOD_MS 1000
#define STOP_TIMEOUT_MS 5000
#define VALID_TIME_FLOOR 1700000000u /* 2023-11-14: anything earlier is an unset clock */
#define METRICS_JSON_MAX 256
#define HOUR_UNKNOWN 0xFF
#define PREVIEW_INTERVAL_US (1000000 / 12) /* ~12 fps is plenty for aiming */
#define PREVIEW_INFO_MAX 32

struct app_pipeline {
    app_pipeline_config_t config;
    app_dashboard_handle_t dashboard;
    app_storage_handle_t storage;
    app_metrics_handle_t metrics;
    app_capture_handle_t capture;
    app_detect_handle_t detect;
    TaskHandle_t task;
    volatile bool stop_requested;
    volatile bool stopped;
    volatile bool suspend_requested;
    volatile bool suspended;
    /* Recording state (task-private) */
    app_storage_clip_handle_t clip;
    int64_t clip_started_us;
    int64_t last_record_us;
    int64_t presence_ended_us;
    uint8_t clip_peak_people;
    uint16_t clips_today;
    int day_of_year;
    uint32_t frame_counter;
    int64_t next_dashboard_us;
    int64_t next_metrics_us;
    int64_t next_camera_retry_us;
    app_storage_stats_t stats;
    /* Preview: two buffers owned by app_capture, borrowed by the renderer until released. */
    volatile bool preview_busy[APP_CAPTURE_PREVIEW_BUFFERS];
    int64_t last_preview_us;
};

static void preview_released(void *ctx)
{
    volatile bool *busy = ctx;
    *busy = false;
}

static void push_preview(struct app_pipeline *p, const app_capture_frame_t *frame)
{
    if (!p->dashboard || !app_dashboard_preview_visible(p->dashboard)) return;
    const int64_t now = esp_timer_get_time();
    if (now - p->last_preview_us < PREVIEW_INTERVAL_US) return;
    uint8_t slot = APP_CAPTURE_PREVIEW_BUFFERS;
    for (uint8_t i = 0; i < APP_CAPTURE_PREVIEW_BUFFERS; ++i) {
        if (!p->preview_busy[i]) { slot = i; break; }
    }
    if (slot == APP_CAPTURE_PREVIEW_BUFFERS) return; /* renderer still holds both */
    app_capture_preview_t preview;
    if (app_capture_to_preview(p->capture, frame, slot, &preview) != ESP_OK) return;
    p->preview_busy[slot] = true;
    const esp_gsp_err_t err = app_dashboard_push_preview(p->dashboard, preview.pixels, preview.stride_bytes,
                                                         preview_released, (void *)&p->preview_busy[slot]);
    if (err != ESP_GSP_OK) {
        p->preview_busy[slot] = false; /* not taken: reusable immediately */
    }
    p->last_preview_us = now;
}

static void publish_preview_info(struct app_pipeline *p)
{
    if (!p->dashboard) return;
    char text[PREVIEW_INFO_MAX] = "相机未接";
    app_capture_info_t info;
    if (p->capture && app_capture_get_info(p->capture, &info) == ESP_OK) {
        snprintf(text, sizeof(text), "%u×%u · %u fps", (unsigned)info.width, (unsigned)info.height, (unsigned)info.fps);
    }
    app_dashboard_set_preview_info(p->dashboard, text);
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool wall_clock(struct tm *out, uint32_t *out_unix)
{
    const time_t t = time(NULL);
    if (out_unix) *out_unix = (uint32_t)t;
    if (t < (time_t)VALID_TIME_FLOOR) {
        return false;
    }
    localtime_r(&t, out);
    return true;
}

static void end_clip(struct app_pipeline *p)
{
    if (!p->clip) return;
    const esp_err_t err = app_storage_clip_end(p->clip, p->clip_peak_people);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "clip end: %s", esp_err_to_name(err));
    }
    p->clip = NULL;
    ++p->clips_today;
}

static void begin_clip(struct app_pipeline *p)
{
    app_capture_info_t info;
    if (app_capture_get_info(p->capture, &info) != ESP_OK) return;
    uint32_t unix_time;
    struct tm tm;
    wall_clock(&tm, &unix_time);
    const esp_err_t err = app_storage_clip_begin(p->storage, unix_time, info.width, info.height,
                                                 p->config.record_fps, &p->clip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "clip begin: %s", esp_err_to_name(err));
        p->clip = NULL;
        return;
    }
    p->clip_started_us = esp_timer_get_time();
    p->last_record_us = 0;
    p->clip_peak_people = 0;
}

static void record_frame(struct app_pipeline *p, const app_capture_frame_t *frame)
{
    const int64_t now = esp_timer_get_time();
    const int64_t interval_us = 1000000LL / p->config.record_fps;
    if (now - p->last_record_us < interval_us) return;
    app_capture_jpeg_t jpeg;
    if (app_capture_encode_jpeg(p->capture, frame, &jpeg) != ESP_OK) return;
    const esp_err_t err = app_storage_clip_write(p->clip, jpeg.data, jpeg.size);
    p->last_record_us = now;
    if (err == ESP_ERR_NO_MEM) {
        ESP_LOGI(TAG, "clip reached its size cap; splitting");
        end_clip(p);
        begin_clip(p);
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, "clip write: %s; closing clip", esp_err_to_name(err));
        end_clip(p);
    }
}

static void detect_and_account(struct app_pipeline *p, const app_capture_frame_t *frame)
{
    app_capture_bgr_t bgr;
    if (app_capture_to_bgr(p->capture, frame, &bgr) != ESP_OK) return;
    app_detect_result_t result;
    if (app_detect_run(p->detect, bgr.data, bgr.width, bgr.height, &result) != ESP_OK) return;

    struct tm tm;
    const uint8_t hour = wall_clock(&tm, NULL) ? (uint8_t)tm.tm_hour : HOUR_UNKNOWN;
    app_metrics_event_t event;
    app_metrics_observe(p->metrics, &(app_metrics_observation_t) {
        .faces = result.count, .now_ms = now_ms(), .hour = hour }, &event);

    if (event.present > p->clip_peak_people) {
        p->clip_peak_people = event.present;
    }
    if (event.presence_started && !p->clip && !p->suspend_requested) {
        begin_clip(p);
    }
    if (event.presence_ended) {
        p->presence_ended_us = esp_timer_get_time();
    }
    if (event.present > 0) {
        p->presence_ended_us = 0; /* still here (or came back) */
    }
}

static void manage_clip_lifetime(struct app_pipeline *p)
{
    if (p->suspend_requested) {
        end_clip(p);
        p->suspended = true;
        return;
    }
    p->suspended = false;
    if (!p->clip) return;
    const int64_t now = esp_timer_get_time();
    if (p->presence_ended_us && now - p->presence_ended_us >= (int64_t)p->config.post_roll_ms * 1000) {
        end_clip(p);
        p->presence_ended_us = 0;
    } else if (now - p->clip_started_us >= (int64_t)p->config.max_clip_ms * 1000) {
        end_clip(p);
        begin_clip(p);
    }
}

static bool station_online(const struct app_pipeline *p)
{
    return p->config.station_online ? p->config.station_online(p->config.station_ctx) : false;
}

static void roll_day_if_needed(struct app_pipeline *p)
{
    struct tm tm;
    if (!wall_clock(&tm, NULL)) return;
    if (p->day_of_year < 0) {
        p->day_of_year = tm.tm_yday;
    } else if (tm.tm_yday != p->day_of_year) {
        app_metrics_reset_day(p->metrics);
        p->clips_today = 0;
        p->day_of_year = tm.tm_yday;
        ESP_LOGI(TAG, "new day: counters reset");
    }
}

static void publish_dashboard(struct app_pipeline *p)
{
    app_metrics_snapshot_t s;
    app_metrics_snapshot(p->metrics, &s);
    if (!p->suspend_requested) {
        (void)app_storage_stats(p->storage, &p->stats); /* the volume may belong to a USB host */
    }
    if (!p->dashboard) return;

    app_dashboard_metrics_t m = {
        .visitors_today = s.visitors_today,
        .in_frame = s.present,
        .dwell_minutes = s.avg_dwell_minutes,
        .storage_percent = p->stats.used_percent,
        .clips_today = p->clips_today,
        .clips_pending = (uint16_t)(p->stats.pending_count > UINT16_MAX ? UINT16_MAX : p->stats.pending_count),
    };
    memcpy(m.hourly, s.hourly, sizeof(m.hourly));
    app_dashboard_set_metrics(p->dashboard, &m);
    app_dashboard_set_capture_state(p->dashboard,
        p->suspend_requested ? APP_DASHBOARD_CAPTURE_EXPORTING
        : !p->capture ? APP_DASHBOARD_CAPTURE_NO_CAMERA
        : (p->clip ? APP_DASHBOARD_CAPTURE_RECORDING : APP_DASHBOARD_CAPTURE_STANDBY));
    app_dashboard_set_sync_state(p->dashboard,
        !station_online(p) ? APP_DASHBOARD_SYNC_OFFLINE
                           : (p->stats.pending_count ? APP_DASHBOARD_SYNC_PENDING : APP_DASHBOARD_SYNC_OK));
    struct tm tm;
    if (wall_clock(&tm, NULL)) {
        app_dashboard_set_clock(p->dashboard, (uint8_t)tm.tm_hour, (uint8_t)tm.tm_min);
    }
}

static void append_metrics_line(struct app_pipeline *p)
{
    app_metrics_snapshot_t s;
    app_metrics_snapshot(p->metrics, &s);
    uint32_t unix_time;
    struct tm tm;
    wall_clock(&tm, &unix_time);
    char line[METRICS_JSON_MAX];
    int n = snprintf(line, sizeof(line),
                     "{\"t\":%lu,\"visitors\":%lu,\"present\":%u,\"sessions\":%lu,\"avg_dwell_min\":%u,"
                     "\"clips\":%u,\"pending\":%lu,\"storage_pct\":%u,\"hourly\":[",
                     (unsigned long)unix_time, (unsigned long)s.visitors_today, (unsigned)s.present,
                     (unsigned long)s.sessions_today, (unsigned)s.avg_dwell_minutes, (unsigned)p->clips_today,
                     (unsigned long)p->stats.pending_count, (unsigned)p->stats.used_percent);
    for (int i = 0; i < APP_METRICS_HOURLY_BUCKETS && n > 0 && n < (int)sizeof(line); ++i) {
        n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%u", i ? "," : "", (unsigned)s.hourly[i]);
    }
    if (n > 0 && n < (int)sizeof(line)) {
        snprintf(line + n, sizeof(line) - (size_t)n, "]}");
        (void)app_storage_metrics_append(p->storage, unix_time, line);
    }
}

static bool try_open_camera(struct app_pipeline *p)
{
    const app_capture_config_t cfg = APP_CAPTURE_DEFAULT_CONFIG();
    const esp_err_t err = app_capture_init(&cfg, &p->capture);
    if (err != ESP_OK) {
        p->capture = NULL;
        return false;
    }
    if (app_capture_start(p->capture) != ESP_OK) {
        app_capture_deinit(&p->capture);
        return false;
    }
    ESP_LOGI(TAG, "camera online");
    publish_preview_info(p);
    return true;
}

static void drop_camera(struct app_pipeline *p)
{
    end_clip(p);
    /* The renderer may still hold a preview buffer; wait for it before freeing the owner. */
    for (int waited = 0; waited < 500 && (p->preview_busy[0] || p->preview_busy[1]); waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    app_capture_deinit(&p->capture);
    publish_preview_info(p);
    ESP_LOGW(TAG, "camera offline; retrying every %lu ms", (unsigned long)p->config.camera_retry_ms);
}

static void pipeline_task(void *arg)
{
    struct app_pipeline *p = arg;
    uint8_t consecutive_timeouts = 0;
    while (!p->stop_requested) {
        const int64_t now = esp_timer_get_time();
        if (!p->capture) {
            if (now >= p->next_camera_retry_us) {
                p->next_camera_retry_us = now + (int64_t)p->config.camera_retry_ms * 1000;
                try_open_camera(p);
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        } else {
            app_capture_frame_t frame;
            const esp_err_t err = app_capture_acquire(p->capture, &frame);
            if (err == ESP_OK) {
                consecutive_timeouts = 0;
                if (++p->frame_counter % p->config.detect_every_n_frames == 0) {
                    detect_and_account(p, &frame);
                }
                if (p->clip) {
                    record_frame(p, &frame);
                }
                push_preview(p, &frame);
                app_capture_release(p->capture, &frame);
                manage_clip_lifetime(p);
            } else if (err == ESP_ERR_TIMEOUT && ++consecutive_timeouts < 5) {
                ESP_LOGW(TAG, "frame timeout");
            } else {
                drop_camera(p);
                consecutive_timeouts = 0;
            }
        }
        if (now >= p->next_dashboard_us) {
            p->next_dashboard_us = now + DASHBOARD_PERIOD_MS * 1000;
            roll_day_if_needed(p);
            publish_dashboard(p);
        }
        if (now >= p->next_metrics_us) {
            p->next_metrics_us = now + (int64_t)p->config.metrics_period_ms * 1000;
            if (!p->suspend_requested) {
                append_metrics_line(p);
            }
        }
    }
    end_clip(p);
    for (int waited = 0; waited < 500 && (p->preview_busy[0] || p->preview_busy[1]); waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    app_capture_deinit(&p->capture);
    p->stopped = true;
    vTaskDelete(NULL);
}

esp_err_t app_pipeline_start(const app_pipeline_config_t *config, app_dashboard_handle_t dashboard,
                             app_storage_handle_t storage, app_pipeline_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && storage && out_handle, ESP_ERR_INVALID_ARG, TAG, "null args");
    ESP_RETURN_ON_FALSE(config->detect_every_n_frames >= 1 && config->detect_every_n_frames <= 30 &&
                        config->record_fps >= 1 && config->record_fps <= 30 && config->max_clip_ms &&
                        config->camera_retry_ms && config->metrics_period_ms,
                        ESP_ERR_INVALID_ARG, TAG, "invalid config");
    *out_handle = NULL;
    struct app_pipeline *p = calloc(1, sizeof(*p));
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NO_MEM, TAG, "alloc");
    p->config = *config;
    p->dashboard = dashboard;
    p->storage = storage;
    p->day_of_year = -1;
    p->metrics = app_metrics_create(NULL);
    esp_err_t err = p->metrics ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = app_detect_create(&p->detect);
    }
    if (err == ESP_OK) {
        const BaseType_t ok = xTaskCreatePinnedToCore(pipeline_task, "cafe_pipeline", TASK_STACK_BYTES, p,
                                                      TASK_PRIORITY, &p->task, TASK_CORE);
        err = ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        app_detect_destroy(&p->detect);
        app_metrics_destroy(&p->metrics);
        free(p);
        return err;
    }
    *out_handle = p;
    return ESP_OK;
}

#define SUSPEND_TIMEOUT_MS 3000

esp_err_t app_pipeline_suspend_recording(app_pipeline_handle_t p)
{
    ESP_RETURN_ON_FALSE(p, ESP_ERR_INVALID_ARG, TAG, "null");
    p->suspend_requested = true;
    /* The task closes the clip on its next pass (at most one frame interval away). */
    for (int waited = 0; !p->suspended && !p->stopped && waited < SUSPEND_TIMEOUT_MS; waited += 10) {
        if (!p->capture) { p->suspended = true; break; } /* nothing to close without a camera */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_RETURN_ON_FALSE(p->suspended, ESP_ERR_TIMEOUT, TAG, "clip did not close in time");
    return ESP_OK;
}

void app_pipeline_resume_recording(app_pipeline_handle_t p)
{
    if (p) p->suspend_requested = false;
}

esp_err_t app_pipeline_stop(app_pipeline_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "null");
    struct app_pipeline *p = *handle;
    if (!p) return ESP_OK;
    p->stop_requested = true;
    for (int waited = 0; !p->stopped && waited < STOP_TIMEOUT_MS; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_RETURN_ON_FALSE(p->stopped, ESP_ERR_TIMEOUT, TAG, "task did not stop");
    app_detect_destroy(&p->detect);
    app_metrics_destroy(&p->metrics);
    free(p);
    *handle = NULL;
    return ESP_OK;
}
