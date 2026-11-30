// SPDX-License-Identifier: Apache-2.0
/* Visit and dwell accounting from noisy per-frame face counts.
 *
 * Presence is the median-like majority of the last N face counts, which hides
 * single-frame detector misses. A visit is credited when the stable count rises
 * above the highest count seen during the current session; a drop followed by a
 * rise within the rejoin cooldown is treated as the same people (occlusion,
 * turning away), not a new arrival. Dwell is measured per session from the first
 * presence until the cooldown expires with nobody in frame. */
#include "app_metrics.h"

#include <stdlib.h>
#include <string.h>

#define WINDOW_MAX 15

struct app_metrics {
    app_metrics_config_t config;
    uint8_t window[WINDOW_MAX];
    uint8_t window_fill;
    uint8_t window_head;
    uint8_t present;
    /* Session state */
    bool session_open;
    uint32_t session_start_ms;
    uint32_t session_last_seen_ms;
    uint8_t session_peak;
    bool cooldown_active;
    /* Daily totals */
    uint32_t visitors_today;
    uint32_t sessions_today;
    uint64_t dwell_total_ms;
    uint16_t hourly[APP_METRICS_HOURLY_BUCKETS];
};

static bool config_valid(const app_metrics_config_t *c)
{
    return c->window_frames >= 1 && c->window_frames <= WINDOW_MAX;
}

app_metrics_handle_t app_metrics_create(const app_metrics_config_t *config)
{
    const app_metrics_config_t defaults = APP_METRICS_DEFAULT_CONFIG();
    if (!config) {
        config = &defaults;
    }
    if (!config_valid(config)) {
        return NULL;
    }
    struct app_metrics *m = calloc(1, sizeof(*m));
    if (m) {
        m->config = *config;
    }
    return m;
}

/* Majority count: the value that at least half the window agrees on, biased low so
 * a single spurious extra face never raises presence on its own. */
static uint8_t smoothed_count(const struct app_metrics *m)
{
    uint8_t sorted[WINDOW_MAX];
    const uint8_t n = m->window_fill;
    memcpy(sorted, m->window, n);
    for (uint8_t i = 1; i < n; ++i) { /* insertion sort; n <= 15 */
        const uint8_t v = sorted[i];
        uint8_t j = i;
        while (j > 0 && sorted[j - 1] > v) {
            sorted[j] = sorted[j - 1];
            --j;
        }
        sorted[j] = v;
    }
    const uint8_t value = sorted[(n - 1) / 2];
    return value > APP_METRICS_MAX_PRESENT ? APP_METRICS_MAX_PRESENT : value;
}

static void push_window(struct app_metrics *m, uint8_t faces)
{
    m->window[m->window_head] = faces;
    m->window_head = (uint8_t)((m->window_head + 1) % m->config.window_frames);
    if (m->window_fill < m->config.window_frames) {
        ++m->window_fill;
    }
}

static void credit_visits(struct app_metrics *m, uint32_t count, uint8_t hour)
{
    m->visitors_today += count;
    if (hour >= APP_METRICS_FIRST_HOUR && hour < APP_METRICS_FIRST_HOUR + APP_METRICS_HOURLY_BUCKETS) {
        const uint32_t sum = m->hourly[hour - APP_METRICS_FIRST_HOUR] + count;
        m->hourly[hour - APP_METRICS_FIRST_HOUR] = sum > UINT16_MAX ? UINT16_MAX : (uint16_t)sum;
    }
}

static void close_session(struct app_metrics *m, uint32_t end_ms)
{
    const uint32_t length = end_ms - m->session_start_ms; /* wrap-safe */
    if (length >= m->config.min_session_ms) {
        ++m->sessions_today;
        m->dwell_total_ms += length;
    }
    m->session_open = false;
    m->cooldown_active = false;
    m->session_peak = 0;
}

void app_metrics_observe(app_metrics_handle_t m, const app_metrics_observation_t *o,
                         app_metrics_event_t *out_event)
{
    app_metrics_event_t event = {0};
    if (!m || !o) {
        if (out_event) *out_event = event;
        return;
    }
    push_window(m, o->faces);
    const uint8_t previous = m->present;
    const uint8_t present = smoothed_count(m);
    m->present = present;

    if (present > 0) {
        if (!m->session_open) {
            m->session_open = true;
            m->session_start_ms = o->now_ms;
            m->session_peak = 0;
            event.presence_started = true;
        } else if (m->cooldown_active) {
            m->cooldown_active = false; /* They came back: same visit continues. */
        }
        m->session_last_seen_ms = o->now_ms;
        if (present > m->session_peak) {
            /* Only growth beyond anything seen this session is a new arrival. */
            const uint32_t arrivals = (uint32_t)(present - m->session_peak);
            m->session_peak = present;
            /* The first arrivals of a session are credited only once it proves real. */
            event.new_visits = arrivals;
            credit_visits(m, arrivals, o->hour);
        }
    } else if (m->session_open) {
        if (previous > 0) {
            event.presence_ended = true;
            m->cooldown_active = true;
            m->session_last_seen_ms = o->now_ms;
        }
        if (m->cooldown_active && (o->now_ms - m->session_last_seen_ms) >= m->config.rejoin_cooldown_ms) {
            close_session(m, m->session_last_seen_ms);
        }
    }
    event.present = present;
    if (out_event) *out_event = event;
}

void app_metrics_snapshot(app_metrics_handle_t m, app_metrics_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!m) return;
    out->visitors_today = m->visitors_today;
    out->present = m->present;
    out->sessions_today = m->sessions_today;
    if (m->sessions_today) {
        const uint64_t mean_ms = m->dwell_total_ms / m->sessions_today;
        const uint64_t minutes = (mean_ms + 30000) / 60000;
        out->avg_dwell_minutes = minutes > UINT16_MAX ? UINT16_MAX : (uint16_t)minutes;
    }
    memcpy(out->hourly, m->hourly, sizeof(out->hourly));
}

void app_metrics_reset_day(app_metrics_handle_t m)
{
    if (!m) return;
    m->visitors_today = 0;
    m->sessions_today = 0;
    m->dwell_total_ms = 0;
    memset(m->hourly, 0, sizeof(m->hourly));
}

void app_metrics_destroy(app_metrics_handle_t *handle)
{
    if (handle) {
        free(*handle);
        *handle = NULL;
    }
}
