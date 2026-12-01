# app_pipeline

The application loop. One pinned task owns the camera and sequences
`app_capture` → `app_detect` → `app_metrics` → `app_storage`, and pushes a
snapshot to `app_dashboard` once per second.

## Policy

- Detector runs on every Nth frame (default 5 ⇒ 3–5 inferences/s).
- A clip starts when presence starts, ends `post_roll_ms` after the last person
  leaves, and splits at `max_clip_ms` while people stay. Frames are written at
  `record_fps`, hardware-JPEG encoded. No pre-roll buffer.
- A missing camera is not fatal: the dashboard shows “相机未接” and discovery is
  retried every `camera_retry_ms` (hot-plug).
- Without a valid wall clock (unix time before 2023-11-14) clip names use the
  raw counter, the hour histogram is skipped and the clock shows `--:--`.
  Provide time through SNTP or an RTC before trusting daily numbers.
- One JSON metrics line is appended per `metrics_period_ms`.
- `suspend_recording()` closes the clip and stops touching the volume until
  `resume_recording()`; the USB export build calls these around hand-over.
- `config.station_online` (optional callback) feeds the dashboard sync state.
- While the dashboard's preview page is visible, frames are center-cropped to
  RGB565 and pushed to its canvas at about 12 fps using two borrowed buffers;
  the camera is never torn down while the renderer still holds one.

## Dependencies

`app_dashboard` (optional at runtime), `app_storage` (required), `app_capture`,
`app_detect`, `app_metrics`, `esp_timer`, FreeRTOS. No component depends on
`app_pipeline` except `main`.
