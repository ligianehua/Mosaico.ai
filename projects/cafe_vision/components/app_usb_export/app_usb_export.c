// SPDX-License-Identifier: Apache-2.0
/* USB mass-storage export with explicit hand-over:
 *   host attaches  -> worker: handover(true) [recorder closes its clip] -> volume to USB
 *   host detaches  -> worker: volume to app -> handover(false) [recorder resumes]
 * Auto-mount is disabled so the application never loses the filesystem mid-write. */
#include "app_usb_export.h"

#include "bsp/esp_mosaico.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nand_blockdev.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"

static const char *TAG = "usb_export";

#define WORKER_STACK 4096
#define WORKER_PRIORITY 4
#define EVT_ATTACHED BIT0
#define EVT_DETACHED BIT1
#define ALLOC_UNIT_BYTES (16 * 1024)
#define MAX_OPEN_FILES 4

static struct {
    app_usb_export_config_t config;
    spi_nand_flash_device_t *nand;
    esp_blockdev_handle_t blockdev;
    tinyusb_msc_storage_handle_t storage;
    EventGroupHandle_t events;
    volatile bool host_has_volume;
    bool initialized;
} s_usb;

static void usb_event(tinyusb_event_t *event, void *arg)
{
    (void)arg;
    if (!s_usb.events) return;
    if (event->id == TINYUSB_EVENT_ATTACHED) {
        xEventGroupSetBits(s_usb.events, EVT_ATTACHED);
    } else if (event->id == TINYUSB_EVENT_DETACHED) {
        xEventGroupSetBits(s_usb.events, EVT_DETACHED);
    }
}

static void msc_event(tinyusb_msc_storage_handle_t handle, tinyusb_msc_event_t *event, void *arg)
{
    (void)handle; (void)arg;
    if (event->id == TINYUSB_MSC_EVENT_MOUNT_FAILED) {
        ESP_LOGE(TAG, "mount to %s failed", event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB ? "USB" : "app");
    }
}

static void give_volume(bool to_host)
{
    if (to_host == s_usb.host_has_volume) return;
    if (to_host) {
        const esp_err_t err = s_usb.config.handover(true, s_usb.config.handover_ctx);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "recorder refused hand-over (%s); keeping the volume", esp_err_to_name(err));
            return;
        }
        if (tinyusb_msc_set_storage_mount_point(s_usb.storage, TINYUSB_MSC_STORAGE_MOUNT_USB) == ESP_OK) {
            s_usb.host_has_volume = true;
            ESP_LOGI(TAG, "volume handed to USB host; recording paused");
        } else {
            (void)s_usb.config.handover(false, s_usb.config.handover_ctx);
        }
    } else {
        const esp_err_t err = tinyusb_msc_set_storage_mount_point(s_usb.storage, TINYUSB_MSC_STORAGE_MOUNT_APP);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "volume did not return to the app: %s", esp_err_to_name(err));
            return;
        }
        s_usb.host_has_volume = false;
        (void)s_usb.config.handover(false, s_usb.config.handover_ctx);
        ESP_LOGI(TAG, "volume back with the application; recording resumed");
    }
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        const EventBits_t bits = xEventGroupWaitBits(s_usb.events, EVT_ATTACHED | EVT_DETACHED, pdTRUE, pdFALSE,
                                                     portMAX_DELAY);
        /* Coalesce: the last event wins. */
        if (bits & EVT_DETACHED) give_volume(false);
        if (bits & EVT_ATTACHED) give_volume(true);
    }
}

esp_err_t app_usb_export_init(const app_usb_export_config_t *config)
{
    ESP_RETURN_ON_FALSE(config && config->mount_point && config->handover, ESP_ERR_INVALID_ARG, TAG, "config");
    ESP_RETURN_ON_FALSE(!s_usb.initialized, ESP_ERR_INVALID_STATE, TAG, "already initialized");
    s_usb.config = *config;

    const bsp_nand_flash_config_t nand_config = BSP_NAND_FLASH_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(bsp_nand_flash_init(&nand_config, &s_usb.nand), TAG, "NAND init");
    ESP_RETURN_ON_ERROR(nand_blockdev_create(s_usb.nand, &s_usb.blockdev), TAG, "block device");

    const tinyusb_msc_driver_config_t driver = {
        .user_flags.auto_mount_off = 1,
        .callback = msc_event,
    };
    ESP_RETURN_ON_ERROR(tinyusb_msc_install_driver(&driver), TAG, "MSC driver");
    const tinyusb_msc_storage_config_t storage = {
        .medium.blockdev = s_usb.blockdev,
        .fat_fs = {
            .base_path = (char *)config->mount_point,
            .config = {
                .max_files = MAX_OPEN_FILES,
                .format_if_mount_failed = config->format_if_mount_failed,
                .allocation_unit_size = ALLOC_UNIT_BYTES,
            },
            .do_not_format = !config->format_if_mount_failed,
        },
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP,
    };
    ESP_RETURN_ON_ERROR(tinyusb_msc_new_storage_blockdev(&storage, &s_usb.storage), TAG, "MSC storage");

    s_usb.events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_usb.events, ESP_ERR_NO_MEM, TAG, "events");
    ESP_RETURN_ON_FALSE(xTaskCreate(worker, "usb_export", WORKER_STACK, NULL, WORKER_PRIORITY, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "worker");

    /* Default descriptors: with CDC disabled in this build the device is a plain MSC drive. */
    const tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG(usb_event, NULL);
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&usb), TAG, "TinyUSB");
    s_usb.initialized = true;
    ESP_LOGI(TAG, "USB mass storage ready at %s (recording pauses while a host mounts it)", config->mount_point);
    return ESP_OK;
}

bool app_usb_export_host_has_volume(void)
{
    return s_usb.host_has_volume;
}
