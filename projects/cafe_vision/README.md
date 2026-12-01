# ESP-Mosaico cafe_vision

Café monitoring edge node: records event clips, counts visitors on-device and
hands everything to a local analysis station. Created with
`python mosaico.py project init cafe_vision`; ESP-Mosaico is the test bench,
the architecture targets a production board with an SD card.

```
camera (left slot) ─► app_capture ─► app_detect (esp-dl faces) ─► app_metrics ─► app_dashboard (GSP)
                            │                                          │
                            └─ hardware JPEG ─► app_storage (MJPEG AVI ring on NAND/SD) ─► station/
```

From the workspace root:

```sh
python mosaico.py project sim --project projects/cafe_vision --interactive   # dashboard with scripted data
python mosaico.py recover
python mosaico.py iris system-update --project projects/cafe_vision
```

Host tests (no ESP-IDF needed):

```sh
projects/cafe_vision/components/app_metrics/host/run_tests.sh
projects/cafe_vision/components/app_storage/host/run_tests.sh
```

## Components

| Component | Responsibility | Runs on host |
| --- | --- | --- |
| `app_dashboard` | Confirmed status screen (GSP scene + controller) | yes (`host/`) |
| `app_metrics` | Visits, dwell, hourly histogram from noisy face counts | yes (tests) |
| `app_storage` | FAT volume, MJPEG AVI clips, sidecars, ring pruning | `avi_writer` yes |
| `app_capture` | Camera module, hardware JPEG, PPA downscale | no |
| `app_detect` | C facade over esp-dl human face detection | no |
| `app_pipeline` | The loop: detect → count → record → publish | no |
| `app_network` | Wi-Fi STA (Vibe Mode credentials), SNTP, mDNS `cafe-node.local` | no |
| `app_station_link` | HTTP pull API for the station (`/api/clips`, `/clips/…`) | no |
| `app_usb_export` | USB mass-storage variant of the clip volume (build overlay) | no |
| `app_display`, `app_config` | Template-owned board display and Vibe Mode settings | no |
| `station/` | Python CPU analysis: ingest, analyze, daily report | yes |

Dependency direction: `main → app_pipeline → {app_capture, app_detect,
app_metrics, app_storage, app_dashboard}`, `main → app_station_link → app_storage`,
`main → app_network`, `main → app_usb_export`; no component depends on a sibling
beyond that, and none depends on `main`.

## Station transport

- **Wi-Fi (default build):** configure Wi-Fi in Vibe Mode; the node joins the
  café LAN, syncs time by SNTP and advertises `cafe-node.local`. The station
  pulls with `cafe-station ingest http://cafe-node.local --token …`. The
  optional token is the Vibe Mode shared key `station_token`.
- **USB drive (`sdkconfig.usbexport.defaults`):** the clip volume appears as a
  removable drive; recording pauses while the host has it mounted and the
  dashboard shows “USB 导出中”. ESP-Iris then runs over UART and TCP:

```sh
idf.py -B build-usbexport -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.application.defaults;sdkconfig.uart.defaults;sdkconfig.usbexport.defaults" app partition-table
```

## Hardware notes (ESP-Mosaico test bench)

- Camera module goes in the **left** slot; GPIO33 is camera D2, so the console
  is UART and USB Serial/JTAG stays disabled. Vibe Mode keeps High-Speed USB.
- Clips live on the onboard SPI NAND (FAT, formatted on first boot). The
  volume is small: expect tens of short clips, pruned oldest-first (pulled
  clips before unpulled ones). On the production board switch
  `app_storage` to `APP_STORAGE_BACKEND_SDCARD`.
- The wall clock comes from SNTP once Wi-Fi is up; before the first sync the
  clock shows `--:--` and hourly bars stay empty.

## Preview page

Swipe left from the dashboard for “镜头预览”: a 384×384 live view
(center crop of the camera frame, about 12 fps) with a crosshair for aiming the
module during installation, plus the negotiated resolution and frame rate.
Frames are only converted and pushed while that page is visible.

## Not yet implemented

- Live frame pushes to the preview canvas are unverified on screen: the
  simulator bridge accepts and releases the pushed RGB565 frames (34 frames
  per visit in the host backend), but the bundled simulator host 1.5.1 only
  displays Canvas content produced through its draw-callback path. Navigation,
  caption, layout and buffer lifecycle were validated in the simulator; the
  rendered live view is a device check.
- `iris system-update` through the USB export build has to go via TCP or
  Vibe Mode; the CLI flow for that is untested here.
- Device validation: this project has only been built and simulated.
