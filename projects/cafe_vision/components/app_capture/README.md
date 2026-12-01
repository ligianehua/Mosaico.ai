# app_capture

Owns the left-slot camera module (`mosaico_module_camera`), one hardware JPEG
encoder engine and one PPA client. Produces two derived views of a borrowed
UYVY frame without copying it: a JPEG for the clip writer and a downscaled
BGR888 image for the detector.

## Contract

- `init` discovers the camera; `ESP_ERR_NOT_FOUND` means no module answered and
  the caller may retry later (hot-plug). `ESP_ERR_NO_MEM` is final.
- Single consumer task: acquire, derive, release, in that order; one borrowed
  frame at a time. The JPEG and BGR buffers are reused per call, so copy or
  consume them before the next call.
- The detector input is `frame / detect_downscale`, rotated 90° when
  `detect_rotate_90` is set (the module sits portrait on ESP-Mosaico; upright
  faces then match the detector).
- `app_capture_to_preview()` center-crops `preview_crop` px, scales to
  `preview_size` RGB565 and rotates 270° like the BSP LCD preview, into one of
  two handle-owned buffers; the caller tracks which buffer the renderer holds.
- Depends on `mosaico_module_camera`, `esp_driver_jpeg`, `esp_driver_ppa`.
  GPIO33 is camera D2: the console must stay on UART (`sdkconfig.defaults`).
