// SPDX-License-Identifier: Apache-2.0
#pragma once
/* Private: block-device view of the BSP's legacy NAND handle for the MSC medium. */
#include "esp_blockdev.h"
#include "esp_err.h"
#include "spi_nand_flash.h"

esp_err_t nand_blockdev_create(spi_nand_flash_device_t *nand, esp_blockdev_handle_t *out_handle);
void nand_blockdev_delete(esp_blockdev_handle_t handle);
