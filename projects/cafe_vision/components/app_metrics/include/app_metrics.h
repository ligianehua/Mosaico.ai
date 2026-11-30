// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque visit/dwell accumulator; contracts in ../README.md. Pure C, no RTOS. */
typedef struct app_metrics *app_metrics_handle_t;

#define APP_METRICS_HOURLY_BUCKETS 12
#define APP_METRICS_FIRST_HOUR 8
#define APP_METRICS_MAX_PRESENT 16

typedef struct {
    uint8_t window_frames;        /**< 1..15 observations in the presence majority window. */
    uint32_t rejoin_cooldown_ms;  /**< A return within this time after leaving is the same visit. */
    uint32_t min_session_ms;      /**< Sessions shorter than this do not count as visits. */
} app_metrics_config_t;

#define APP_METRICS_DEFAULT_CONFIG() { \
    .window_frames = 5, .rejoin_cooldown_ms = 20000, .min_session_ms = 3000 }

typedef struct {
    uint8_t faces;      /**< Faces detected in this frame, 0..255. */
    uint32_t now_ms;    /**< Monotonic milliseconds; may wrap. */
    uint8_t hour;       /**< Wall-clock hour 0..23, or 0xFF when unknown. */
} app_metrics_observation_t;

/** What changed because of one observation; drives the recorder. */
typedef struct {
    uint8_t present;        /**< Smoothed people count after this observation. */
    uint32_t new_visits;    /**< Visits credited by this observation. */
    bool presence_started;  /**< present went 0 -> >0 and no cooldown was active. */
    bool presence_ended;    /**< present went >0 -> 0 (cooldown starts now). */
} app_metrics_event_t;

typedef struct {
    uint32_t visitors_today;
    uint8_t present;
    uint16_t avg_dwell_minutes;                      /**< Mean closed-session dwell, rounded. */
    uint32_t sessions_today;
    uint16_t hourly[APP_METRICS_HOURLY_BUCKETS];     /**< Visits per hour from FIRST_HOUR. */
} app_metrics_snapshot_t;

/** Allocate an accumulator; NULL config selects APP_METRICS_DEFAULT_CONFIG(). Returns NULL on
 * invalid config or allocation failure. */
app_metrics_handle_t app_metrics_create(const app_metrics_config_t *config);

/** Feed one frame result in monotonic time order; out_event may be NULL. */
void app_metrics_observe(app_metrics_handle_t handle, const app_metrics_observation_t *observation,
                         app_metrics_event_t *out_event);

/** Copy today's totals; out must be non-NULL. */
void app_metrics_snapshot(app_metrics_handle_t handle, app_metrics_snapshot_t *out);

/** Clear daily totals but keep the presence window and any open session. */
void app_metrics_reset_day(app_metrics_handle_t handle);

void app_metrics_destroy(app_metrics_handle_t *handle);

#ifdef __cplusplus
}
#endif
