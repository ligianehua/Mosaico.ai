"""Copy new clips and metrics from a mounted node volume (USB drive or network share) into the local store.

The node writes clips/<name>.avi + <name>.json and metrics/YYYYMMDD.jsonl. After a clip is copied
and verified by size, a <name>.pulled marker is written back so the node may prune it.
"""
from __future__ import annotations

import json
import shutil
from dataclasses import dataclass
from pathlib import Path


@dataclass
class IngestResult:
    clips: int
    metrics_files: int
    skipped: int


def ingest(node_root: Path, store_root: Path, *, mark_pulled: bool = True) -> IngestResult:
    clips_src = node_root / "clips"
    clips_dst = store_root / "clips"
    metrics_src = node_root / "metrics"
    metrics_dst = store_root / "metrics"
    clips_dst.mkdir(parents=True, exist_ok=True)
    metrics_dst.mkdir(parents=True, exist_ok=True)
    clips = skipped = 0
    for sidecar in sorted(clips_src.glob("*.json")) if clips_src.is_dir() else []:
        meta = json.loads(sidecar.read_text(encoding="utf-8"))
        avi = clips_src / meta["clip"]
        if not avi.is_file() or avi.stat().st_size != int(meta["bytes"]):
            skipped += 1  # still being written, or truncated by a power loss
            continue
        target = clips_dst / avi.name
        if not target.is_file() or target.stat().st_size != avi.stat().st_size:
            shutil.copy2(avi, target)
            shutil.copy2(sidecar, clips_dst / sidecar.name)
            clips += 1
        if mark_pulled:
            (clips_src / (avi.stem + ".pulled")).touch()
    metrics_files = 0
    for day in sorted(metrics_src.glob("*.jsonl")) if metrics_src.is_dir() else []:
        target = metrics_dst / day.name
        if not target.is_file() or target.stat().st_size < day.stat().st_size:
            shutil.copy2(day, target)
            metrics_files += 1
    return IngestResult(clips=clips, metrics_files=metrics_files, skipped=skipped)
