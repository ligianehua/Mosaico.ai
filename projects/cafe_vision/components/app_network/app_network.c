// SPDX-License-Identifier: Apache-2.0
/* Station-mode Wi-Fi with exponential reconnect, SNTP with a sync flag, mDNS hostname.
 * ESP-Iris never touches Wi-Fi; its TCP transport attaches to the interface this creates. */
#include "app_network.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "sdkconfig.h"

static const char *TAG = "app_network";

#define RECONNECT_MIN_MS 1000
#define RECONNECT_MAX_MS 30000
#define SERVICE_INSTANCE "cafe_vision node"

static struct {
    bool started;
    volatile bool connected;
    volatile bool time_synced;
    bool ready_fired;
    uint32_t backoff_ms;
    esp_timer_handle_t reconnect_timer;
    esp_netif_t *netif;
    app_network_ready_cb_t on_ready;
    void *ready_ctx;
    char ip[16];
} s_net;

static void reconnect_fire(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "reconnecting");
    (void)esp_wifi_connect();
}

static void schedule_reconnect(void)
{
    (void)esp_timer_stop(s_net.reconnect_timer);
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_timer_start_once(s_net.reconnect_timer, (uint64_t)s_net.backoff_ms * 1000));
    s_net.backoff_ms = s_net.backoff_ms * 2 > RECONNECT_MAX_MS ? RECONNECT_MAX_MS : s_net.backoff_ms * 2;
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        s_net.connected = false;
        strcpy(s_net.ip, "-");
        schedule_reconnect();
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id != IP_EVENT_STA_GOT_IP) return;
    const ip_event_got_ip_t *event = data;
    snprintf(s_net.ip, sizeof(s_net.ip), IPSTR, IP2STR(&event->ip_info.ip));
    s_net.connected = true;
    s_net.backoff_ms = RECONNECT_MIN_MS;
    ESP_LOGI(TAG, "connected, ip %s", s_net.ip);
    if (!s_net.ready_fired && s_net.on_ready) {
        s_net.ready_fired = true;
        s_net.on_ready(s_net.ready_ctx);
    }
}

static void on_time_sync(struct timeval *tv)
{
    (void)tv;
    s_net.time_synced = true;
    ESP_LOGI(TAG, "time synchronized");
}

esp_err_t app_network_start(const app_network_credentials_t *credentials,
                            app_network_ready_cb_t on_ready, void *ctx)
{
    ESP_RETURN_ON_FALSE(credentials && credentials->ssid[0], ESP_ERR_INVALID_ARG, TAG, "missing ssid");
    ESP_RETURN_ON_FALSE(!s_net.started, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_net.on_ready = on_ready;
    s_net.ready_ctx = ctx;
    s_net.backoff_ms = RECONNECT_MIN_MS;
    strcpy(s_net.ip, "-");

    setenv("TZ", CONFIG_CAFE_VISION_TZ, 1);
    tzset();

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_err_t err = esp_event_loop_create_default();
    ESP_RETURN_ON_FALSE(err == ESP_OK || err == ESP_ERR_INVALID_STATE, err, TAG, "event loop");
    s_net.netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(s_net.netif, ESP_FAIL, TAG, "sta netif");
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(s_net.netif, CONFIG_CAFE_VISION_HOSTNAME), TAG, "hostname");

    const esp_timer_create_args_t timer_args = { .callback = reconnect_fire, .name = "wifi_reconnect" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &s_net.reconnect_timer), TAG, "timer");

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL), TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip_event, NULL), TAG, "ip events");

    /* The driver fields are fixed-width and need no terminator at full length. */
    wifi_config_t config = { 0 };
    memcpy(config.sta.ssid, credentials->ssid, strnlen(credentials->ssid, sizeof(config.sta.ssid)));
    memcpy(config.sta.password, credentials->password, strnlen(credentials->password, sizeof(config.sta.password)));
    config.sta.threshold.authmode = credentials->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "wifi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &config), TAG, "wifi config");
    memset(&config, 0, sizeof(config)); /* never keep a second copy of the password */

    /* mDNS before start so the hostname is claimed as soon as the link is up. */
    ESP_RETURN_ON_ERROR(mdns_init(), TAG, "mdns");
    ESP_RETURN_ON_ERROR(mdns_hostname_set(CONFIG_CAFE_VISION_HOSTNAME), TAG, "mdns hostname");
    (void)mdns_instance_name_set(SERVICE_INSTANCE);

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_CAFE_VISION_SNTP_SERVER);
    sntp.sync_cb = on_time_sync;
    ESP_RETURN_ON_ERROR(esp_netif_sntp_init(&sntp), TAG, "sntp");

    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    s_net.started = true;
    ESP_LOGI(TAG, "station %s, hostname %s.local, TZ %s", credentials->ssid, CONFIG_CAFE_VISION_HOSTNAME,
             CONFIG_CAFE_VISION_TZ);
    return ESP_OK;
}

bool app_network_is_connected(void)
{
    return s_net.connected;
}

bool app_network_time_synced(void)
{
    return s_net.time_synced;
}

esp_err_t app_network_get_ip(char *out, size_t out_size)
{
    ESP_RETURN_ON_FALSE(out && out_size >= sizeof(s_net.ip), ESP_ERR_INVALID_ARG, TAG, "buffer");
    strncpy(out, s_net.connected ? s_net.ip : "-", out_size);
    return ESP_OK;
}

esp_err_t app_network_advertise(const char *service_type, const char *proto, uint16_t port)
{
    ESP_RETURN_ON_FALSE(service_type && proto && port, ESP_ERR_INVALID_ARG, TAG, "service");
    return mdns_service_add(SERVICE_INSTANCE, service_type, proto, port, NULL, 0);
}
