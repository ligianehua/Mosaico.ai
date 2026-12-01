// SPDX-License-Identifier: Apache-2.0
/* esp_blockdev adapter over the legacy spi_nand_flash (Dhara) sector API used by the BSP.
 * Sectors are wear-levelled logical sectors: no erase-before-write, no AND semantics. */
#include "nand_blockdev.h"

#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "spi_nand_flash.h"

static const char *TAG = "nand_bdl";

typedef struct {
    esp_blockdev_t dev;        /* must stay first: handle == &dev */
    spi_nand_flash_device_t *nand;
    uint32_t sector_size;
} nand_blockdev_t;

static esp_err_t bdl_read(esp_blockdev_handle_t h, uint8_t *dst, size_t dst_size, uint64_t src_addr, size_t len)
{
    nand_blockdev_t *b = (nand_blockdev_t *)h;
    ESP_RETURN_ON_FALSE(dst && len <= dst_size && (src_addr % b->sector_size) == 0 && (len % b->sector_size) == 0,
                        ESP_ERR_INVALID_ARG, TAG, "unaligned read");
    uint32_t sector = (uint32_t)(src_addr / b->sector_size);
    for (size_t done = 0; done < len; done += b->sector_size, ++sector) {
        ESP_RETURN_ON_ERROR(spi_nand_flash_read_sector(b->nand, dst + done, sector), TAG, "read sector %lu",
                            (unsigned long)sector);
    }
    return ESP_OK;
}

static esp_err_t bdl_write(esp_blockdev_handle_t h, const uint8_t *src, uint64_t dst_addr, size_t len)
{
    nand_blockdev_t *b = (nand_blockdev_t *)h;
    ESP_RETURN_ON_FALSE(src && (dst_addr % b->sector_size) == 0 && (len % b->sector_size) == 0,
                        ESP_ERR_INVALID_ARG, TAG, "unaligned write");
    uint32_t sector = (uint32_t)(dst_addr / b->sector_size);
    for (size_t done = 0; done < len; done += b->sector_size, ++sector) {
        ESP_RETURN_ON_ERROR(spi_nand_flash_write_sector(b->nand, src + done, sector), TAG, "write sector %lu",
                            (unsigned long)sector);
    }
    return ESP_OK;
}

static esp_err_t bdl_erase(esp_blockdev_handle_t h, uint64_t start, size_t len)
{
    /* Dhara remaps on write; "erase" only hints that the sectors are free. */
    nand_blockdev_t *b = (nand_blockdev_t *)h;
    ESP_RETURN_ON_FALSE((start % b->sector_size) == 0 && (len % b->sector_size) == 0, ESP_ERR_INVALID_ARG, TAG,
                        "unaligned erase");
    return ESP_OK;
}

static esp_err_t bdl_sync(esp_blockdev_handle_t h)
{
    nand_blockdev_t *b = (nand_blockdev_t *)h;
    return spi_nand_flash_sync(b->nand);
}

static const esp_blockdev_ops_t s_ops = {
    .read = bdl_read,
    .write = bdl_write,
    .erase = bdl_erase,
    .sync = bdl_sync,
    .ioctl = NULL,
    .release = NULL,
};

esp_err_t nand_blockdev_create(spi_nand_flash_device_t *nand, esp_blockdev_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(nand && out_handle, ESP_ERR_INVALID_ARG, TAG, "args");
    *out_handle = NULL;
    uint32_t sector_size = 0, sectors = 0;
    ESP_RETURN_ON_ERROR(spi_nand_flash_get_sector_size(nand, &sector_size), TAG, "sector size");
    ESP_RETURN_ON_ERROR(spi_nand_flash_get_capacity(nand, &sectors), TAG, "capacity");
    ESP_RETURN_ON_FALSE(sector_size && sectors, ESP_ERR_INVALID_STATE, TAG, "empty geometry");
    nand_blockdev_t *b = calloc(1, sizeof(*b));
    ESP_RETURN_ON_FALSE(b, ESP_ERR_NO_MEM, TAG, "alloc");
    b->nand = nand;
    b->sector_size = sector_size;
    b->dev.ctx = b;
    b->dev.ops = &s_ops;
    b->dev.device_flags.read_only = false;
    b->dev.device_flags.erase_before_write = false;
    b->dev.device_flags.and_type_write = false;
    b->dev.geometry.disk_size = (uint64_t)sectors * sector_size;
    b->dev.geometry.read_size = sector_size;
    b->dev.geometry.write_size = sector_size;
    b->dev.geometry.erase_size = sector_size;
    b->dev.geometry.recommended_read_size = sector_size;
    b->dev.geometry.recommended_write_size = sector_size;
    b->dev.geometry.recommended_erase_size = sector_size;
    *out_handle = &b->dev;
    ESP_LOGI(TAG, "NAND block device: %lu sectors x %lu bytes", (unsigned long)sectors, (unsigned long)sector_size);
    return ESP_OK;
}

void nand_blockdev_delete(esp_blockdev_handle_t handle)
{
    free(handle);
}
