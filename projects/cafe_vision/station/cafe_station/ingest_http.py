"""Pull clips and metrics from a node over its HTTP station link (see app_station_link).

Standard library only, so the station works on any Python 3.10+ without extra wheels.
"""
from __future__ import annotations

import json
import shutil
import urllib.parse
import urllib.request
from pathlib import Path

from .ingest import IngestResult

TIMEOUT_S = 30


class NodeClient:
    def __init__(self, base_url: str, token: str | None = None):
        self.base_url = base_url.rstrip("/")
        self.token = token

    def _request(self, path: str, method: str = "GET") -> urllib.request.Request:
        req = urllib.request.Request(self.base_url + path, method=method)
        if self.token:
            req.add_header("Authorization", f"Bearer {self.token}")
        return req

    def get_json(self, path: str):
        with urllib.request.urlopen(self._request(path), timeout=TIMEOUT_S) as resp:
            return json.loads(resp.read().decode("utf-8"))

    def download(self, path: str, target: Path) -> int:
        tmp = target.with_suffix(target.suffix + ".part")
        with urllib.request.urlopen(self._request(path), timeout=TIMEOUT_S) as resp, tmp.open("wb") as out:
            shutil.copyfileobj(resp, out, length=64 * 1024)
            expected = resp.headers.get("X-File-Size")
        size = tmp.stat().st_size
        if expected is not None and int(expected) != size:
            tmp.unlink(missing_ok=True)
            raise OSError(f"{path}: got {size} bytes, node reported {expected}")
        tmp.replace(target)
        return size

    def mark_pulled(self, clip_name: str) -> None:
        query = urllib.parse.urlencode({"clip": clip_name})
        with urllib.request.urlopen(self._request(f"/api/pulled?{query}", method="POST"), timeout=TIMEOUT_S) as resp:
            resp.read()


def ingest_http(base_url: str, store_root: Path, *, token: str | None = None, mark_pulled: bool = True) -> IngestResult:
    node = NodeClient(base_url, token)
    clips_dst = store_root / "clips"
    metrics_dst = store_root / "metrics"
    clips_dst.mkdir(parents=True, exist_ok=True)
    metrics_dst.mkdir(parents=True, exist_ok=True)
    clips = skipped = 0
    for meta in node.get_json("/api/clips"):
        name = meta["clip"]
        target = clips_dst / name
        if target.is_file() and target.stat().st_size == int(meta["bytes"]):
            if mark_pulled and not meta.get("pulled"):
                node.mark_pulled(name)
            continue
        try:
            size = node.download(f"/clips/{name}", target)
        except OSError:
            skipped += 1
            continue
        if size != int(meta["bytes"]):
            skipped += 1  # still being written on the node
            target.unlink(missing_ok=True)
            continue
        sidecar = {k: v for k, v in meta.items() if k != "pulled"}
        (clips_dst / (Path(name).stem + ".json")).write_text(json.dumps(sidecar), encoding="utf-8")
        clips += 1
        if mark_pulled:
            node.mark_pulled(name)
    metrics_files = 0
    for day_file in node.get_json("/api/metrics"):
        target = metrics_dst / day_file
        node.download(f"/metrics/{day_file}", target)
        metrics_files += 1
    return IngestResult(clips=clips, metrics_files=metrics_files, skipped=skipped)
