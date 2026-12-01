# app_station_link

HTTP pull API the analysis station uses over the café LAN. The node never
pushes anything; the station decides when to fetch.

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/status` | device name, unix time, clip counts, storage |
| GET | `/api/clips` | JSON array of clip sidecars with `"pulled"` |
| GET | `/api/metrics` | JSON array of metrics file names |
| GET | `/clips/<name>.avi` / `.json` | clip or sidecar (chunked, `X-File-Size`) |
| GET | `/metrics/<day>.jsonl` | one day of metrics lines |
| POST | `/api/pulled?clip=<name>` | mark a clip as copied so it may be pruned |

## Contract

- Optional bearer token (`Authorization: Bearer …` or `?token=`), read by
  `main` from the Vibe Mode shared key `station_token`. Without a token the API
  is open on the LAN and the log says so at start.
- Names are validated as flat file names; the server never walks outside the
  `clips/` and `metrics/` directories.
- `seen_within(ms)` reports whether an authenticated request arrived recently;
  the pipeline maps it to the dashboard sync state.
- Advertise with `app_network_advertise("_cafe-node", "_tcp", port)` so the
  station finds the node as `cafe-node.local`.
- Depends on `app_storage`, `esp_http_server`, `esp_timer`.
