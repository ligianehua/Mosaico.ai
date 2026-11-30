// SPDX-License-Identifier: Apache-2.0
/* Host regression test for app_metrics: run with `host/run_tests.sh`. */
#include <assert.h>
#include <stdio.h>
#include "app_metrics.h"

static uint32_t clock_ms;
static app_metrics_event_t feed(app_metrics_handle_t m, uint8_t faces, uint32_t step_ms, uint8_t hour)
{
    app_metrics_event_t ev;
    clock_ms += step_ms;
    app_metrics_observe(m, &(app_metrics_observation_t){ .faces = faces, .now_ms = clock_ms, .hour = hour }, &ev);
    return ev;
}

static void test_single_glitch_frame_is_ignored(void)
{
    app_metrics_handle_t m = app_metrics_create(NULL);
    assert(m);
    for (int i = 0; i < 10; ++i) assert(feed(m, 0, 100, 10).present == 0);
    app_metrics_event_t ev = feed(m, 1, 100, 10); /* one spurious face */
    assert(ev.present == 0 && !ev.presence_started && ev.new_visits == 0);
    app_metrics_snapshot_t s;
    app_metrics_snapshot(m, &s);
    assert(s.visitors_today == 0);
    app_metrics_destroy(&m);
    puts("ok: glitch ignored");
}

static void test_visit_dwell_and_hour_bucket(void)
{
    app_metrics_handle_t m = app_metrics_create(NULL);
    bool started = false;
    for (int i = 0; i < 5; ++i) started |= feed(m, 2, 100, 11).presence_started;
    assert(started);
    app_metrics_snapshot_t s;
    app_metrics_snapshot(m, &s);
    assert(s.present == 2 && s.visitors_today == 2 && s.hourly[11 - APP_METRICS_FIRST_HOUR] == 2);
    for (int i = 0; i < 60; ++i) feed(m, 2, 1000, 11);            /* stay one minute */
    bool ended = false;
    for (int i = 0; i < 5; ++i) ended |= feed(m, 0, 100, 11).presence_ended;
    assert(ended);
    app_metrics_snapshot(m, &s);
    assert(s.sessions_today == 0);                                  /* still in cooldown */
    for (int i = 0; i < 25; ++i) feed(m, 0, 1000, 11);              /* cooldown expires */
    app_metrics_snapshot(m, &s);
    assert(s.sessions_today == 1 && s.avg_dwell_minutes == 1 && s.visitors_today == 2);
    app_metrics_destroy(&m);
    puts("ok: visit, dwell and hour bucket");
}

static void test_brief_occlusion_is_not_a_new_visit(void)
{
    app_metrics_handle_t m = app_metrics_create(NULL);
    for (int i = 0; i < 5; ++i) feed(m, 1, 100, 9);
    for (int i = 0; i < 5; ++i) feed(m, 0, 100, 9);               /* turns away 5 s */
    for (int i = 0; i < 45; ++i) feed(m, 0, 100, 9);
    for (int i = 0; i < 5; ++i) feed(m, 1, 100, 9);               /* back within cooldown */
    app_metrics_snapshot_t s;
    app_metrics_snapshot(m, &s);
    assert(s.visitors_today == 1 && s.present == 1);
    for (int i = 0; i < 5; ++i) feed(m, 2, 100, 9);               /* a friend joins */
    app_metrics_snapshot(m, &s);
    assert(s.visitors_today == 2);
    app_metrics_destroy(&m);
    puts("ok: occlusion and growth");
}

static void test_reset_and_clock_wrap(void)
{
    app_metrics_handle_t m = app_metrics_create(NULL);
    clock_ms = 0xFFFFFFF0u;                                        /* wraps during the session */
    for (int i = 0; i < 5; ++i) feed(m, 1, 100, 15);
    for (int i = 0; i < 40; ++i) feed(m, 1, 1000, 15);
    for (int i = 0; i < 30; ++i) feed(m, 0, 1000, 15);
    app_metrics_snapshot_t s;
    app_metrics_snapshot(m, &s);
    assert(s.sessions_today == 1 && s.avg_dwell_minutes == 1);
    app_metrics_reset_day(m);
    app_metrics_snapshot(m, &s);
    assert(s.visitors_today == 0 && s.sessions_today == 0 && s.hourly[7] == 0);
    assert(app_metrics_create(&(app_metrics_config_t){ .window_frames = 0 }) == NULL);
    app_metrics_destroy(&m);
    puts("ok: reset and wrap");
}

int main(void)
{
    test_single_glitch_frame_is_ignored();
    clock_ms = 0; test_visit_dwell_and_hour_bucket();
    clock_ms = 0; test_brief_occlusion_is_not_a_new_visit();
    test_reset_and_clock_wrap();
    puts("app_metrics: all tests passed");
    return 0;
}
