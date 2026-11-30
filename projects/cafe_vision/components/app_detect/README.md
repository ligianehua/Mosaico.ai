# app_detect

C facade over `espressif/human_face_detect` (esp-dl). Keeps C++ out of the
rest of the application and copies results into a fixed-size struct, so no
heap use crosses the boundary.

## Contract

- `create` loads the Kconfig-selected model eagerly; the default
  `MSRMNP_S8_V1` runs in about 25 ms on ESP32-S31 and lives in flash rodata.
- `run` is blocking and must be called from one task at a time; the input is
  BGR888 as produced by `app_capture_to_bgr()`.
- Boxes are in detector-input coordinates; scale by `detect_downscale` and
  undo the rotation to map them back to the camera frame.
- Depends on `human_face_detect`, `esp-dl`, `esp_timer`.
