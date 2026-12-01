// SPDX-License-Identifier: Apache-2.0

#include "app_dashboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bundle_gsp.h"

/* Only this implementation can observe or mutate screen state. */
struct app_dashboard {
    esp_gsp_handle_t ui;
    app_dashboard_metrics_t metrics;
    app_dashboard_capture_state_t capture;
    app_dashboard_sync_state_t sync;
    esp_gsp_err_t last_error;
};

#define VISITORS_MAX 9999U
#define IN_FRAME_MAX 99U
#define DWELL_MAX 999U
#define CLIPS_MAX 9999U
#define PERCENT_MAX 100U
#define TEXT_MAX 24

typedef esp_gsp_err_t (*visible_fn_t)(esp_gsp_handle_t, bool);
typedef esp_gsp_err_t (*value_fn_t)(esp_gsp_handle_t, int32_t);

/* Each capture state owns a pill, a dot and a text; exactly one triple is visible. */
static const visible_fn_t capture_visible[][3] = {
    [APP_DASHBOARD_CAPTURE_RECORDING] = {
        gsp_dashboard_rec_pill_set_visible, gsp_dashboard_rec_dot_set_visible,
        gsp_dashboard_rec_text_set_visible },
    [APP_DASHBOARD_CAPTURE_STANDBY] = {
        gsp_dashboard_idle_pill_set_visible, gsp_dashboard_idle_dot_set_visible,
        gsp_dashboard_idle_text_set_visible },
    [APP_DASHBOARD_CAPTURE_NO_CAMERA] = {
        gsp_dashboard_nocam_pill_set_visible, gsp_dashboard_nocam_dot_set_visible,
        gsp_dashboard_nocam_text_set_visible },
    [APP_DASHBOARD_CAPTURE_EXPORTING] = {
        gsp_dashboard_usb_pill_set_visible, gsp_dashboard_usb_dot_set_visible,
        gsp_dashboard_usb_text_set_visible },
};
#define CAPTURE_STATES (sizeof(capture_visible) / sizeof(capture_visible[0]))

static const visible_fn_t sync_dot_visible[] = {
    [APP_DASHBOARD_SYNC_OK] = gsp_dashboard_sync_ok_dot_set_visible,
    [APP_DASHBOARD_SYNC_PENDING] = gsp_dashboard_sync_pending_dot_set_visible,
    [APP_DASHBOARD_SYNC_OFFLINE] = gsp_dashboard_sync_offline_dot_set_visible,
};
static const char *const sync_text[] = {
    [APP_DASHBOARD_SYNC_OK] = "已同步",
    [APP_DASHBOARD_SYNC_PENDING] = "待同步",
    [APP_DASHBOARD_SYNC_OFFLINE] = "离线",
};
#define SYNC_STATES (sizeof(sync_dot_visible) / sizeof(sync_dot_visible[0]))

static const value_fn_t bar_value[APP_DASHBOARD_HOURLY_BUCKETS] = {
    gsp_dashboard_bar_0_set_value, gsp_dashboard_bar_1_set_value, gsp_dashboard_bar_2_set_value,
    gsp_dashboard_bar_3_set_value, gsp_dashboard_bar_4_set_value, gsp_dashboard_bar_5_set_value,
    gsp_dashboard_bar_6_set_value, gsp_dashboard_bar_7_set_value, gsp_dashboard_bar_8_set_value,
    gsp_dashboard_bar_9_set_value, gsp_dashboard_bar_10_set_value, gsp_dashboard_bar_11_set_value,
};
static const value_fn_t peak_value[APP_DASHBOARD_HOURLY_BUCKETS] = {
    gsp_dashboard_peak_0_set_value, gsp_dashboard_peak_1_set_value, gsp_dashboard_peak_2_set_value,
    gsp_dashboard_peak_3_set_value, gsp_dashboard_peak_4_set_value, gsp_dashboard_peak_5_set_value,
    gsp_dashboard_peak_6_set_value, gsp_dashboard_peak_7_set_value, gsp_dashboard_peak_8_set_value,
    gsp_dashboard_peak_9_set_value, gsp_dashboard_peak_10_set_value, gsp_dashboard_peak_11_set_value,
};
static const visible_fn_t peak_visible[APP_DASHBOARD_HOURLY_BUCKETS] = {
    gsp_dashboard_peak_0_set_visible, gsp_dashboard_peak_1_set_visible, gsp_dashboard_peak_2_set_visible,
    gsp_dashboard_peak_3_set_visible, gsp_dashboard_peak_4_set_visible, gsp_dashboard_peak_5_set_visible,
    gsp_dashboard_peak_6_set_visible, gsp_dashboard_peak_7_set_visible, gsp_dashboard_peak_8_set_visible,
    gsp_dashboard_peak_9_set_visible, gsp_dashboard_peak_10_set_visible, gsp_dashboard_peak_11_set_visible,
};

static void remember(struct app_dashboard *state, esp_gsp_err_t err)
{
    if (err != ESP_GSP_OK && state->last_error == ESP_GSP_OK) {
        state->last_error = err;
    }
}

static uint32_t clamp_u32(uint32_t value, uint32_t max)
{
    return value > max ? max : value;
}

static esp_gsp_err_t set_number(struct app_dashboard *state,
                                esp_gsp_err_t (*setter)(esp_gsp_handle_t, const char *), uint32_t value)
{
    char text[TEXT_MAX];
    snprintf(text, sizeof(text), "%lu", (unsigned long)value);
    const esp_gsp_err_t err = setter(state->ui, text);
    remember(state, err);
    return err;
}

static esp_gsp_err_t apply_capture(struct app_dashboard *state)
{
    esp_gsp_err_t first = ESP_GSP_OK;
    for (size_t s = 0; s < CAPTURE_STATES; ++s) {
        const bool visible = (s == (size_t)state->capture);
        for (size_t i = 0; i < 3; ++i) {
            const esp_gsp_err_t err = capture_visible[s][i](state->ui, visible);
            remember(state, err);
            if (err != ESP_GSP_OK && first == ESP_GSP_OK) {
                first = err;
            }
        }
    }
    return first;
}

static esp_gsp_err_t apply_sync(struct app_dashboard *state)
{
    esp_gsp_err_t first = ESP_GSP_OK;
    for (size_t s = 0; s < SYNC_STATES; ++s) {
        const esp_gsp_err_t err = sync_dot_visible[s](state->ui, s == (size_t)state->sync);
        remember(state, err);
        if (err != ESP_GSP_OK && first == ESP_GSP_OK) {
            first = err;
        }
    }
    const esp_gsp_err_t err = gsp_dashboard_sync_text_set_text(state->ui, sync_text[state->sync]);
    remember(state, err);
    return first != ESP_GSP_OK ? first : err;
}

static esp_gsp_err_t apply_hourly(struct app_dashboard *state)
{
    const uint16_t *hourly = state->metrics.hourly;
    uint16_t peak = 0;
    size_t peak_index = 0;
    for (size_t i = 0; i < APP_DASHBOARD_HOURLY_BUCKETS; ++i) {
        if (hourly[i] > peak) {
            peak = hourly[i];
            peak_index = i;
        }
    }
    esp_gsp_err_t first = ESP_GSP_OK;
    for (size_t i = 0; i < APP_DASHBOARD_HOURLY_BUCKETS; ++i) {
        /* Bars are relative to the busiest hour; an empty day shows a flat baseline. */
        const int32_t percent = peak ? (int32_t)((hourly[i] * PERCENT_MAX) / peak) : 0;
        const bool is_peak = peak && i == peak_index;
        esp_gsp_err_t err = bar_value[i](state->ui, percent);
        remember(state, err);
        if (err == ESP_GSP_OK) {
            err = peak_value[i](state->ui, percent);
            remember(state, err);
        }
        if (err == ESP_GSP_OK) {
            err = peak_visible[i](state->ui, is_peak);
            remember(state, err);
        }
        if (err != ESP_GSP_OK && first == ESP_GSP_OK) {
            first = err;
        }
    }
    char text[TEXT_MAX];
    if (peak) {
        snprintf(text, sizeof(text), "峰值 %02u:00", (unsigned)(APP_DASHBOARD_FIRST_HOUR + peak_index));
    } else {
        snprintf(text, sizeof(text), "峰值 --:--");
    }
    const esp_gsp_err_t err = gsp_dashboard_peak_set_text(state->ui, text);
    remember(state, err);
    return first != ESP_GSP_OK ? first : err;
}

static esp_gsp_err_t apply_metrics(struct app_dashboard *state)
{
    const app_dashboard_metrics_t *m = &state->metrics;
    char text[TEXT_MAX];
    esp_gsp_err_t first = set_number(state, gsp_dashboard_visitors_set_text, clamp_u32(m->visitors_today, VISITORS_MAX));
    esp_gsp_err_t err = set_number(state, gsp_dashboard_in_frame_set_text, clamp_u32(m->in_frame, IN_FRAME_MAX));
    if (first == ESP_GSP_OK) first = err;

    snprintf(text, sizeof(text), "停留 %u 分", (unsigned)clamp_u32(m->dwell_minutes, DWELL_MAX));
    err = gsp_dashboard_dwell_set_text(state->ui, text);
    remember(state, err);
    if (first == ESP_GSP_OK) first = err;

    err = apply_hourly(state);
    if (first == ESP_GSP_OK) first = err;

    const uint32_t percent = clamp_u32(m->storage_percent, PERCENT_MAX);
    snprintf(text, sizeof(text), "%lu%%", (unsigned long)percent);
    err = gsp_dashboard_storage_text_set_text(state->ui, text);
    remember(state, err);
    if (first == ESP_GSP_OK) first = err;
    err = gsp_dashboard_storage_bar_set_value(state->ui, (int32_t)percent);
    remember(state, err);
    if (first == ESP_GSP_OK) first = err;

    err = set_number(state, gsp_dashboard_clips_set_text, clamp_u32(m->clips_today, CLIPS_MAX));
    if (first == ESP_GSP_OK) first = err;
    snprintf(text, sizeof(text), "待分析 %lu", (unsigned long)clamp_u32(m->clips_pending, CLIPS_MAX));
    err = gsp_dashboard_pending_set_text(state->ui, text);
    remember(state, err);
    if (first == ESP_GSP_OK) first = err;
    return first;
}

esp_gsp_err_t app_dashboard_create(esp_gsp_handle_t ui, app_dashboard_handle_t *out_handle)
{
    if (!out_handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    if (!ui) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_dashboard *state = calloc(1, sizeof(*state));
    if (!state) {
        return ESP_GSP_ERR_NO_MEM;
    }
    state->ui = ui;
    state->capture = APP_DASHBOARD_CAPTURE_STANDBY;
    state->sync = APP_DASHBOARD_SYNC_OFFLINE;
    /* Start from an honest empty day rather than the authored placeholder numbers. */
    esp_gsp_err_t err = apply_metrics(state);
    if (err == ESP_GSP_OK) err = apply_capture(state);
    if (err == ESP_GSP_OK) err = apply_sync(state);
    if (err == ESP_GSP_OK) err = gsp_dashboard_clock_set_text(ui, "--:--");
    if (err != ESP_GSP_OK) {
        free(state);
        return err;
    }
    *out_handle = state;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_dashboard_set_metrics(app_dashboard_handle_t handle, const app_dashboard_metrics_t *metrics)
{
    if (!handle || !metrics) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    handle->metrics = *metrics;
    return apply_metrics(handle);
}

esp_gsp_err_t app_dashboard_set_capture_state(app_dashboard_handle_t handle, app_dashboard_capture_state_t state)
{
    if (!handle || (size_t)state >= CAPTURE_STATES) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    handle->capture = state;
    return apply_capture(handle);
}

esp_gsp_err_t app_dashboard_set_sync_state(app_dashboard_handle_t handle, app_dashboard_sync_state_t state)
{
    if (!handle || (size_t)state >= SYNC_STATES) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    handle->sync = state;
    return apply_sync(handle);
}

esp_gsp_err_t app_dashboard_set_clock(app_dashboard_handle_t handle, uint8_t hour, uint8_t minute)
{
    if (!handle || hour > 23 || minute > 59) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    char text[TEXT_MAX];
    snprintf(text, sizeof(text), "%02u:%02u", (unsigned)hour, (unsigned)minute);
    const esp_gsp_err_t err = gsp_dashboard_clock_set_text(handle->ui, text);
    remember(handle, err);
    return err;
}

esp_gsp_err_t app_dashboard_read(app_dashboard_handle_t handle, app_dashboard_snapshot_t *out_snapshot)
{
    if (!handle || !out_snapshot) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_snapshot = (app_dashboard_snapshot_t) {
        .metrics = handle->metrics,
        .capture = handle->capture,
        .sync = handle->sync,
        .last_error = handle->last_error,
    };
    return ESP_GSP_OK;
}

esp_gsp_err_t app_dashboard_destroy(app_dashboard_handle_t *handle)
{
    if (!handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    free(*handle);
    *handle = NULL;
    return ESP_GSP_OK;
}
