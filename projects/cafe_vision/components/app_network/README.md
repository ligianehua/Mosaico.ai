# app_network

Wi-Fi station with exponential reconnect (1 s → 30 s), SNTP with a sync flag,
local time zone, and mDNS hostname/service advertisement. Singleton by design.

## Contract

- `app_network_start()` copies the credentials into the Wi-Fi driver (RAM
  storage, never NVS) and the caller zeroizes its own copy afterwards.
- `on_ready` fires once, from the event task, on the first IP address: use it
  to register services that need the interface (ESP-Iris mDNS, station link).
- `app_network_time_synced()` turns true after the first SNTP response; until
  then `time()` is not trustworthy and the pipeline treats the clock as unset.
- Kconfig: hostname (`cafe-node`), TZ (`CST-8`), SNTP server.
- Depends on `esp_wifi`, `esp_netif`, `esp_event`, `esp_timer`, `mdns`.
