# cafe_station (analysis station, CPU)

Runs on the café's existing computer. Nothing leaves the machine.

```bash
python -m pip install -e .
cafe-station ingest http://cafe-node.local --token "$STATION_TOKEN"   # over the café LAN
cafe-station ingest /media/CAFE_NODE                                   # or the USB drive
cafe-station analyze
cafe-station report --day 20261130
```

Pipeline: `ingest` copies finished clips (size-verified against the sidecar)
and metrics, and writes `.pulled` markers back so the node can prune.
`analyze` samples one frame per second per clip and counts people with HOG
(CPU), caching one `.analysis.json` per clip. `report` merges the node's own
metrics with the clip analyses into `store/reports/YYYYMMDD.md`.

Tests: `python -m pytest tests` (synthetic AVI generated with OpenCV).
