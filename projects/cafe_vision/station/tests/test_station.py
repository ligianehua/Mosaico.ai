import json
from pathlib import Path

import cv2
import numpy as np

from cafe_station.analyze import analyze_store
from cafe_station.ingest import ingest
from cafe_station.report import daily_report


def make_node(tmp: Path) -> Path:
    node = tmp / "node"
    (node / "clips").mkdir(parents=True)
    (node / "metrics").mkdir()
    avi = node / "clips" / "1764496800_00.avi"
    writer = cv2.VideoWriter(str(avi), cv2.VideoWriter_fourcc(*"MJPG"), 10, (320, 240))
    for i in range(25):
        frame = np.full((240, 320, 3), 40 + i, np.uint8)
        writer.write(frame)
    writer.release()
    (node / "clips" / "1764496800_00.json").write_text(json.dumps(
        {"clip": avi.name, "start": 1764496800, "frames": 25, "peak_people": 1, "bytes": avi.stat().st_size}))
    (node / "metrics" / "20251130.jsonl").write_text(json.dumps(
        {"t": 1764496860, "visitors": 3, "present": 0, "sessions": 2, "avg_dwell_min": 4, "clips": 1,
         "pending": 1, "storage_pct": 2, "hourly": [0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0]}) + "\n")
    return node


def test_ingest_analyze_report(tmp_path: Path):
    node = make_node(tmp_path)
    store = tmp_path / "store"
    r = ingest(node, store)
    assert r.clips == 1 and r.metrics_files == 1 and (node / "clips" / "1764496800_00.pulled").is_file()
    assert ingest(node, store).clips == 0  # idempotent
    results = analyze_store(store)
    assert len(results) == 1 and results[0].sampled_frames == 3 and results[0].frames == 25
    text = daily_report(store, "20251130", results)
    assert "**3** 人次" in text and "| 10:00 | 3 | 1 |" in text
