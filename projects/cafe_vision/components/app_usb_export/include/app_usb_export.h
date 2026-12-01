// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** USB mass-storage export of the clip volume; contracts in ../README.md.
 * Only built with CONFIG_CAFE_VISION_USB_EXPORT. */

/** Called from the export worker task before the volume is handed to the host (give=true) and
 * after it has been handed back (give=false). Return ESP_OK to proceed; on error the hand-over
 * is skipped and retried on the next attach. */
typedef esp_err_t (*app_usb_export_handover_cb_t)(bool give_to_host, void *ctx);

typedef struct {
    const char *mount_point;              /**< FAT mount for the application, e.g. "/store". */
    bool format_if_mount_failed;
    app_usb_export_handover_cb_t handover; /**< Required: pauses/resumes the recorder. */
    void *handover_ctx;
} app_usb_export_config_t;

/** Initialize NAND, wrap it as a block device, create the MSC storage mounted to the app and
 * install the TinyUSB device. After this the mount point holds the FAT volume. */
esp_err_t app_usb_export_init(const app_usb_export_config_t *config);

/** True while the USB host owns the volume (application I/O fails meanwhile). */
bool app_usb_export_host_has_volume(void);

#ifdef __cplusplus
}
#endif
