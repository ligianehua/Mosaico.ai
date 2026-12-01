# app_storage

Clip and metrics storage with a ring policy on a FAT volume. `avi_writer` is a
portable Motion-JPEG muxer (tested on the host via `host/run_tests.sh`);
`app_storage` mounts the volume and owns the directory layout:

| Path | Content |
| --- | --- |
| `clips/<unix10>_<seq2>.avi` | MJPEG clip, hardware JPEG frames |
| `clips/<base>.json` | sidecar: start time, frames, peak people, bytes |
| `clips/<base>.pulled` | marker written once the station copied the clip |
| `metrics/YYYYMMDD.jsonl` | one JSON object per line |

## Responsibilities and dependencies

- Owns mount/unmount, naming, sidecars, pruning and the per-clip size cap.
- Backend `PREMOUNTED` trusts another owner's mount (the USB export build,
  where `app_usb_export` mounts the same volume for the application).
- Backend `NAND` uses the BSP SPI NAND driver and `spi_nand_flash_fatfs`
  (legacy FatFS path, `CONFIG_NAND_FLASH_ENABLE_BDL` off). `SDCARD` is a
  placeholder for the production board: add an `esp_vfs_fat_sdmmc_mount` branch
  in `app_storage_init()`; nothing above it changes.
- Depends on `esp-mosaico-bsp`, `fatfs`, `vfs`, `spi_nand_flash_fatfs`.

## Contract

- One open clip per handle; `clip_begin` returns `ESP_ERR_INVALID_STATE` otherwise.
- Before a clip opens, pruning removes the oldest pulled clips, then the oldest
  unpulled ones, until `reserve_percent` plus one `max_clip_bytes` is free;
  `ESP_ERR_NO_MEM` means even that failed.
- `clip_write` returns `ESP_ERR_NO_MEM` once the cap would be exceeded; the
  caller ends the clip and may begin another.
- An ended clip with zero frames is deleted. Finished clips are visible to
  `app_storage_stats()`; the clip being written is not counted.
- Threading: a single recorder task calls the clip API; `stats` and
  `metrics_append` may be called from another task because FatFS serializes
  file operations, but `clip_begin`/`clip_end` and `deinit` must not overlap.
- Times are unix seconds supplied by the caller (SNTP or RTC); names sort by time.

## Minimal usage

```c
app_storage_handle_t store;
app_storage_config_t cfg = APP_STORAGE_DEFAULT_CONFIG();
ESP_ERROR_CHECK(app_storage_init(&cfg, &store));
app_storage_clip_handle_t clip;
ESP_ERROR_CHECK(app_storage_clip_begin(store, now, 1280, 720, 15, &clip));
app_storage_clip_write(clip, jpeg, jpeg_size);
app_storage_clip_end(clip, 2);
```
