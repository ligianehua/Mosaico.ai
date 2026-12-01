# app_usb_export

Build variant (`sdkconfig.usbexport.defaults`) that exposes the clip volume
as a USB mass-storage drive on the High-Speed USB port.

## Documented product exception

ESP-Mosaico applications hand High-Speed USB to ESP-Iris by default. This
variant needs the port for MSC, so ESP-Iris runs over **UART** and **TCP**
(Wi-Fi from `app_network`) instead; `CONFIG_ESP_IRIS_TRANSPORT_USB` is off.
Vibe Mode is a separate firmware and still owns USB for recovery, so
`python mosaico.py recover` and `iris system-update` keep working through
Vibe Mode or the TCP transport.

## Behaviour

- NAND is initialised through the BSP (legacy driver) and wrapped as an
  `esp_blockdev` (`nand_blockdev.c`) so `esp_tinyusb` can use it as the MSC
  medium. The same object mounts the FAT volume for the application, which is
  why `app_storage` runs with `APP_STORAGE_BACKEND_PREMOUNTED` in this build.
- Auto-mount is off. A worker task sequences hand-over: attach → recorder
  closes its clip (`handover(true)`) → volume to host; detach → volume back →
  recorder resumes. The host sees `clips/` and `metrics/` directly; the
  station's `ingest` works on the mounted drive as before.
- While the host owns the volume the dashboard shows “USB 导出中”.
- Depends on `esp-mosaico-bsp`, `esp_tinyusb` (MSC), `spi_nand_flash`,
  `esp_blockdev`.
