// SPDX-License-Identifier: Apache-2.0
/* cafe_vision composition root: boot services, display + dashboard, storage, pipeline. */
#include "app_config.h"
#include "app_dashboard.h"
#include "app_display.h"
#include "app_pipeline.h"
#include "app_storage.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui_bundle.h"

static const char *TAG = "cafe_vision";

/* The composition root retains owned handles, never component internals. */
static struct {
    esp_gsp_handle_t ui;
    app_dashboard_handle_t dashboard;
    app_storage_handle_t storage;
    app_pipeline_handle_t pipeline;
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

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();

    /* Shared Wi-Fi credentials are provisioned in Vibe Mode. The station transport
     * (Wi-Fi + SNTP) consumes them here once it exists; for now log availability. */
    app_config_wifi_t wifi;
    const esp_err_t wifi_err = app_config_load_wifi(&wifi);
    ESP_LOGI(TAG, "Shared Wi-Fi configuration %s", wifi_err == ESP_OK ? "available" : "not configured");
    mbedtls_platform_zeroize(&wifi, sizeof(wifi));

    start_dashboard();

    const app_storage_config_t storage_config = APP_STORAGE_DEFAULT_CONFIG();
    esp_err_t err = app_storage_init(&storage_config, &application.storage);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "storage unavailable (%s); nothing will be recorded", esp_err_to_name(err));
        return;
    }
    const app_pipeline_config_t pipeline_config = APP_PIPELINE_DEFAULT_CONFIG();
    err = app_pipeline_start(&pipeline_config, application.dashboard, application.storage, &application.pipeline);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pipeline failed to start: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "cafe_vision ready");
}
