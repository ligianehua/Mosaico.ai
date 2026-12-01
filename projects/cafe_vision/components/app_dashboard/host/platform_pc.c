// SPDX-License-Identifier: Apache-2.0
/* Desktop adapter: drives the shared dashboard controller with a scripted day so
 * every binding (texts, bars, pills, clock) is exercised without hardware. */
#include <stdio.h>
#include "app_dashboard.h"
#include "esp_gsp.h"

#define TICK_MS 500
#define TICKS_PER_SIM_HOUR 6

/* The bridge ABI has no caller context. Keep only owned opaque state here. */
static struct {
    app_dashboard_handle_t controller;
    void *timer;
    unsigned tick;
    app_dashboard_metrics_t metrics;
} backend;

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
    return backend.timer ? ESP_GSP_OK : ESP_GSP_ERR_NO_MEM;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    if (backend.timer) {
        esp_gsp_timer_delete(ui, backend.timer);
        backend.timer = NULL;
    }
    app_dashboard_snapshot_t snapshot;
    if (app_dashboard_read(backend.controller, &snapshot) == ESP_GSP_OK) {
        fprintf(stderr, "dashboard_backend: ticks=%u visitors=%lu clips=%u last_error=%d\n",
                backend.tick, (unsigned long)snapshot.metrics.visitors_today,
                (unsigned)snapshot.metrics.clips_today, (int)snapshot.last_error);
    }
    const esp_gsp_err_t err = app_dashboard_destroy(&backend.controller);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "dashboard_backend: cleanup failed (%d)\n", err);
    }
}
