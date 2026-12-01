// SPDX-License-Identifier: Apache-2.0
/* Desktop adapter: drives the shared dashboard controller with a scripted day so
 * every binding (texts, bars, pills, clock) is exercised without hardware. */
#include <stdint.h>
#include <stdio.h>
#include "app_dashboard.h"
#include "esp_gsp.h"

#define TICK_MS 500
#define TICKS_PER_SIM_HOUR 6
#define PREVIEW_TICK_MS 100
#define PREVIEW_W APP_DASHBOARD_PREVIEW_WIDTH
#define PREVIEW_H APP_DASHBOARD_PREVIEW_HEIGHT

/* The bridge ABI has no caller context. Keep only owned opaque state here. */
static struct {
    app_dashboard_handle_t controller;
    void *timer;
    void *preview_timer;
    unsigned tick;
    unsigned preview_frame;
    app_dashboard_metrics_t metrics;
    /* Two borrowed preview buffers, as a camera producer would use. */
    uint16_t frames[2][PREVIEW_W * PREVIEW_H] __attribute__((aligned(64)));
    bool busy[2];
    unsigned pushed;
    unsigned push_errors;
} backend;

static void release_frame(void *ctx)
{
    backend.busy[(size_t)(uintptr_t)ctx] = false;
}

/* Synthetic "camera": a moving gradient with a bright square, so a reviewer can see
 * the canvas update in the browser preview without hardware. */
static void preview_tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ui; (void)ctx;
    if (!app_dashboard_preview_visible(backend.controller)) {
        return;
    }
    const size_t slot = backend.busy[0] ? (backend.busy[1] ? 2 : 1) : 0;
    if (slot == 2) {
        return; /* both frames still borrowed by the renderer */
    }
    uint16_t *px = backend.frames[slot];
    const unsigned t = backend.preview_frame++;
    for (unsigned y = 0; y < PREVIEW_H; ++y) {
        for (unsigned x = 0; x < PREVIEW_W; ++x) {
            const unsigned r = ((x + t * 3) >> 4) & 0x1F, g = (y >> 3) & 0x3F, b = ((x ^ y) >> 5) & 0x1F;
            px[y * PREVIEW_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    const unsigned sx = (t * 5) % (PREVIEW_W - 40);
    for (unsigned y = 160; y < 200; ++y) {
        for (unsigned x = sx; x < sx + 40; ++x) {
            px[y * PREVIEW_W + x] = 0xFFFF;
        }
    }
    backend.busy[slot] = true;
    const esp_gsp_err_t err = app_dashboard_push_preview(backend.controller, px, PREVIEW_W * sizeof(uint16_t),
                                                         release_frame, (void *)(uintptr_t)slot);
    if (err == ESP_GSP_OK) {
        ++backend.pushed;
    } else {
        backend.busy[slot] = false;
        if (backend.push_errors++ == 0) {
            fprintf(stderr, "dashboard_backend: canvas push unavailable in this simulator (code %d)\n", (int)err);
        }
    }
}

static void page_changed(bool preview_visible, void *ctx)
{
    (void)ctx;
    const esp_gsp_err_t info_err =
        app_dashboard_set_preview_info(backend.controller, preview_visible ? "1024×768 · 25 fps" : "相机未接");
    if (info_err != ESP_GSP_OK) {
        fprintf(stderr, "dashboard_backend: preview caption setter returned %d\n", (int)info_err);
    }
    fprintf(stderr, "dashboard_backend: preview %s\n", preview_visible ? "shown" : "hidden");
}

static void scripted_day(esp_gsp_handle_t ui, void *ctx)
{
    (void)ctx;
    const unsigned tick = backend.tick++;
    const unsigned hour = APP_DASHBOARD_FIRST_HOUR + (tick / TICKS_PER_SIM_HOUR) % APP_DASHBOARD_HOURLY_BUCKETS;
    const unsigned bucket = hour - APP_DASHBOARD_FIRST_HOUR;
    app_dashboard_metrics_t *m = &backend.metrics;

    if (bucket == 0 && tick % (TICKS_PER_SIM_HOUR * APP_DASHBOARD_HOURLY_BUCKETS) == 0) {
        *m = (app_dashboard_metrics_t) {0}; /* midnight reset */
    }
    /* Lunch rush between 11:00 and 13:00, quiet evening. */
    const unsigned arrivals = (hour >= 11 && hour <= 13) ? 3 : (hour >= 18 ? 0 : 1);
    m->visitors_today += arrivals;
    m->hourly[bucket] += arrivals;
    m->in_frame = (uint8_t)((tick * 7) % 5);
    m->dwell_minutes = (uint16_t)(4 + (tick % 9));
    m->storage_percent = (uint8_t)((tick / 2) % 101);
    m->clips_today += (m->in_frame > 0);
    m->clips_pending = (uint16_t)(m->clips_today % 13);
    app_dashboard_set_metrics(backend.controller, m);
    app_dashboard_set_clock(backend.controller, (uint8_t)hour, (uint8_t)((tick % TICKS_PER_SIM_HOUR) * 10));
    app_dashboard_set_capture_state(backend.controller,
        tick % 20 == 18 ? APP_DASHBOARD_CAPTURE_EXPORTING
        : m->in_frame ? APP_DASHBOARD_CAPTURE_RECORDING
        : (tick % 20 == 19 ? APP_DASHBOARD_CAPTURE_NO_CAMERA : APP_DASHBOARD_CAPTURE_STANDBY));
    app_dashboard_set_sync_state(backend.controller,
        m->clips_pending == 0 ? APP_DASHBOARD_SYNC_OK
                              : (tick % 15 < 5 ? APP_DASHBOARD_SYNC_OFFLINE : APP_DASHBOARD_SYNC_PENDING));
    (void)ui;
}

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    const esp_gsp_err_t err = app_dashboard_create(ui, &backend.controller);
    if (err != ESP_GSP_OK) {
        return err;
    }
    backend.timer = esp_gsp_timer_create(ui, TICK_MS, scripted_day, NULL);
    backend.preview_timer = esp_gsp_timer_create(ui, PREVIEW_TICK_MS, preview_tick, NULL);
    app_dashboard_set_page_observer(backend.controller, page_changed, NULL);
    return backend.timer && backend.preview_timer ? ESP_GSP_OK : ESP_GSP_ERR_NO_MEM;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    if (backend.timer) {
        esp_gsp_timer_delete(ui, backend.timer);
        backend.timer = NULL;
    }
    if (backend.preview_timer) {
        esp_gsp_timer_delete(ui, backend.preview_timer);
        backend.preview_timer = NULL;
    }
    app_dashboard_snapshot_t snapshot;
    if (app_dashboard_read(backend.controller, &snapshot) == ESP_GSP_OK) {
        fprintf(stderr, "dashboard_backend: ticks=%u visitors=%lu clips=%u preview_frames=%u last_error=%d\n",
                backend.tick, (unsigned long)snapshot.metrics.visitors_today,
                (unsigned)snapshot.metrics.clips_today, backend.pushed, (int)snapshot.last_error);
    }
    const esp_gsp_err_t err = app_dashboard_destroy(&backend.controller);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "dashboard_backend: cleanup failed (%d)\n", err);
    }
}
