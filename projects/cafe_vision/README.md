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
| `app_display`, `app_config` | Template-owned board display and Vibe Mode settings | no |
| `station/` | Python CPU analysis: ingest, analyze, daily report | yes |

Dependency direction: `main → app_pipeline → {app_capture, app_detect,
app_metrics, app_storage, app_dashboard}`; no component depends on a sibling
beyond that, and none depends on `main`.

## Hardware notes (ESP-Mosaico test bench)

- Camera module goes in the **left** slot; GPIO33 is camera D2, so the console
  is UART and USB Serial/JTAG stays disabled. Vibe Mode keeps High-Speed USB.
- Clips live on the onboard SPI NAND (FAT, formatted on first boot). The
  volume is small: expect tens of short clips, pruned oldest-first (pulled
  clips before unpulled ones). On the production board switch
  `app_storage` to `APP_STORAGE_BACKEND_SDCARD`.
- The wall clock comes from SNTP/RTC; until a transport component provides
  it, the clock shows `--:--` and hourly bars stay empty.

## Not yet implemented

- Station transport from the node (USB MSC export or Wi-Fi share). Today the
  station ingests from a mounted copy of the volume.
- Networking/SNTP consumer for the Vibe Mode Wi-Fi credentials.
- Camera preview page (install-time aiming).
- Device validation: this project has only been built and simulated.
