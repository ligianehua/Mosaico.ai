// SPDX-License-Identifier: Apache-2.0
/* cafe_vision composition root: boot services, display + dashboard, network, storage,
 * station link, optional USB export, pipeline. Only wiring lives here. */
#include <string.h>

#include "app_config.h"
#include "esp_check.h"
#include "app_dashboard.h"
#include "app_display.h"
#include "app_network.h"
#include "app_pipeline.h"
#include "app_station_link.h"
#include "app_storage.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "mbedtls/platform_util.h"
#include "mosaico_shared.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "ui_bundle.h"
#if CONFIG_CAFE_VISION_USB_EXPORT
#include "app_usb_export.h"
#endif

static const char *TAG = "cafe_vision";

#define STATION_LINK_PORT 80
#define STATION_SEEN_WINDOW_MS (5 * 60 * 1000)
#define STATION_TOKEN_MAX 64
#define STORAGE_MOUNT_POINT "/store"

/* The composition root retains owned handles, never component internals. */
static struct {
    esp_gsp_handle_t ui;
    app_dashboard_handle_t dashboard;
    app_storage_handle_t storage;
    app_station_link_handle_t station;
    app_pipeline_handle_t pipeline;
    char station_token[STATION_TOKEN_MAX];
} application;

static void start_dashboard(void)
{
    esp_gsp_config_t config;
    esp_err_t err = ui_bundle_open(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI unavailable (0x%x); running headless", err);
        return;
    }
    esp_gsp_esp_lcd_config_t display;
    err = app_display_init(&display);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable (0x%x); running headless", err);
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    const esp_gsp_err_t gsp_err = app_dashboard_create(application.ui, &application.dashboard);
    if (gsp_err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "dashboard controller failed (%d); running headless", (int)gsp_err);
        application.dashboard = NULL;
    }
}

/* First IP address: register the discovery records that need an interface. */
static void on_network_ready(void *ctx)
{
    (void)ctx;
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_mdns_register(NULL));
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_network_advertise("_cafe-node", "_tcp", STATION_LINK_PORT));
}

static void start_network(void)
{
    /* Shared credentials are provisioned in Vibe Mode; this adapter consumes them once. */
    app_config_wifi_t wifi;
    const esp_err_t err = app_config_load_wifi(&wifi);
    if (err == ESP_OK) {
        app_network_credentials_t credentials;
        memcpy(credentials.ssid, wifi.ssid, sizeof(credentials.ssid));
        memcpy(credentials.password, wifi.password, sizeof(credentials.password));
        const esp_err_t net_err = app_network_start(&credentials, on_network_ready, NULL);
        mbedtls_platform_zeroize(&credentials, sizeof(credentials));
        if (net_err != ESP_OK) {
            ESP_LOGW(TAG, "network not started: %s", esp_err_to_name(net_err));
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "Wi-Fi unconfigured; set it up in Vibe Mode (clock and station link stay offline)");
    } else {
        ESP_LOGW(TAG, "shared Wi-Fi configuration unavailable (%s)", esp_err_to_name(err));
    }
    mbedtls_platform_zeroize(&wifi, sizeof(wifi));
    /* Optional station token: Vibe Mode > Settings > Shared information > station_token. */
    if (mosaico_shared_get("station_token", application.station_token, sizeof(application.station_token)) != ESP_OK) {
        application.station_token[0] = '\0';
    }
}

static bool station_online(void *ctx)
{
    (void)ctx;
    return application.station != NULL && app_station_link_seen_within(application.station, STATION_SEEN_WINDOW_MS);
}

#if CONFIG_CAFE_VISION_USB_EXPORT
static esp_err_t usb_handover(bool give_to_host, void *ctx)
{
    (void)ctx;
    if (!application.pipeline) {
        return ESP_OK;
    }
    if (give_to_host) {
        return app_pipeline_suspend_recording(application.pipeline);
    }
    app_pipeline_resume_recording(application.pipeline);
    return ESP_OK;
}
#endif

static esp_err_t start_storage(void)
{
    app_storage_config_t config = APP_STORAGE_DEFAULT_CONFIG();
    config.mount_point = STORAGE_MOUNT_POINT;
#if CONFIG_CAFE_VISION_USB_EXPORT
    const app_usb_export_config_t usb = {
        .mount_point = STORAGE_MOUNT_POINT,
        .format_if_mount_failed = true,
        .handover = usb_handover,
    };
    ESP_RETURN_ON_ERROR(app_usb_export_init(&usb), TAG, "USB export");
    config.backend = APP_STORAGE_BACKEND_PREMOUNTED;
#endif
    return app_storage_init(&config, &application.storage);
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();

    start_dashboard();
    start_network();

    esp_err_t err = start_storage();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "storage unavailable (%s); nothing will be recorded", esp_err_to_name(err));
        return;
    }

    app_station_link_config_t link = APP_STATION_LINK_DEFAULT_CONFIG();
    link.port = STATION_LINK_PORT;
    link.token = application.station_token[0] ? application.station_token : NULL;
    link.device_name = CONFIG_CAFE_VISION_HOSTNAME;
    err = app_station_link_start(&link, application.storage, &application.station);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "station link not started: %s", esp_err_to_name(err));
    }

    app_pipeline_config_t pipeline = APP_PIPELINE_DEFAULT_CONFIG();
    pipeline.station_online = station_online;
    err = app_pipeline_start(&pipeline, application.dashboard, application.storage, &application.pipeline);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pipeline failed to start: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "cafe_vision ready");
}
