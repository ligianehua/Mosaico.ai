"""Exercise ingest_http against an in-process imitation of app_station_link."""
import json
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from cafe_station.ingest_http import ingest_http

TOKEN = "s3cret"


def serve(node: Path):
    class Handler(BaseHTTPRequestHandler):
        def _auth(self):
            if self.headers.get("Authorization") != f"Bearer {TOKEN}":
                self.send_response(401); self.end_headers(); return False
            return True

        def _json(self, obj):
            body = json.dumps(obj).encode()
            self.send_response(200); self.send_header("Content-Type", "application/json"); self.end_headers()
            self.wfile.write(body)

        def _file(self, path: Path):
            data = path.read_bytes()
            self.send_response(200); self.send_header("X-File-Size", str(len(data))); self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if not self._auth(): return
            url = urlparse(self.path)
            if url.path == "/api/clips":
                entries = []
                for sc in sorted((node / "clips").glob("*.json")):
                    meta = json.loads(sc.read_text()); meta["pulled"] = (node / "clips" / (sc.stem + ".pulled")).exists()
                    entries.append(meta)
                self._json(entries)
            elif url.path == "/api/metrics":
                self._json([p.name for p in (node / "metrics").glob("*.jsonl")])
            elif url.path.startswith("/clips/"):
                self._file(node / "clips" / url.path[7:])
            elif url.path.startswith("/metrics/"):
                self._file(node / "metrics" / url.path[9:])
            else:
                self.send_response(404); self.end_headers()

        def do_POST(self):
            if not self._auth(): return
            url = urlparse(self.path)
            name = parse_qs(url.query)["clip"][0]
            (node / "clips" / (Path(name).stem + ".pulled")).touch()
            self._json({"ok": True})

        def log_message(self, *a): pass

    server = HTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def test_ingest_http_round_trip(tmp_path: Path):
    node = tmp_path / "node"
    (node / "clips").mkdir(parents=True); (node / "metrics").mkdir()
    avi = node / "clips" / "1764496800_00.avi"; avi.write_bytes(b"RIFF" + b"\0" * 1000)
    (node / "clips" / "1764496800_00.json").write_text(json.dumps(
        {"clip": avi.name, "start": 1764496800, "frames": 10, "peak_people": 2, "bytes": avi.stat().st_size}))
    (node / "metrics" / "20251130.jsonl").write_text('{"t":1}\n')
    server = serve(node)
    try:
        url = f"http://127.0.0.1:{server.server_port}"
        r = ingest_http(url, tmp_path / "store", token=TOKEN)
        assert r.clips == 1 and r.metrics_files == 1 and r.skipped == 0
        assert (tmp_path / "store" / "clips" / avi.name).stat().st_size == 1004
        assert json.loads((tmp_path / "store" / "clips" / "1764496800_00.json").read_text())["peak_people"] == 2
        assert (node / "clips" / "1764496800_00.pulled").exists()
        assert ingest_http(url, tmp_path / "store", token=TOKEN).clips == 0  # idempotent
    finally:
        server.shutdown()
