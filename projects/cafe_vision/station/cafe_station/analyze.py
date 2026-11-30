"""CPU analysis of ingested clips. Runs entirely on the local machine.

Stage 1 (this version): people counting per clip with OpenCV's HOG person detector, sampled at
one frame per second, plus the node's own sidecar data. Stage 2 adds an ONNX face-expression
model through onnxruntime; see models/README.md for how to drop one in. Results are written as
one JSON per clip next to the AVI so re-runs are incremental.
"""
from __future__ import annotations

import json
from dataclasses import asdict, dataclass
from pathlib import Path

import cv2
import numpy as np


@dataclass
class ClipAnalysis:
    clip: str
    start: int
    frames: int
    sampled_frames: int
    max_people: int
    mean_people: float
    node_peak_people: int
    expression: dict[str, float] | None


_hog = cv2.HOGDescriptor()
_hog.setSVMDetector(cv2.HOGDescriptor_getDefaultPeopleDetector())


def _count_people(frame: np.ndarray) -> int:
    scale = 640 / max(frame.shape[1], 1)
    small = cv2.resize(frame, None, fx=scale, fy=scale) if scale < 1 else frame
    boxes, _ = _hog.detectMultiScale(small, winStride=(8, 8), padding=(8, 8), scale=1.05)
    return len(boxes)


def analyze_clip(avi: Path, *, expression_model=None) -> ClipAnalysis:
    sidecar = json.loads((avi.with_suffix(".json")).read_text(encoding="utf-8"))
    cap = cv2.VideoCapture(str(avi))
    fps = cap.get(cv2.CAP_PROP_FPS) or 10.0
    step = max(int(round(fps)), 1)
    counts: list[int] = []
    expressions: list[dict[str, float]] = []
    index = 0
    while True:
        ok, frame = cap.read()
        if not ok:
            break
        if index % step == 0:
            counts.append(_count_people(frame))
            if expression_model is not None:
                expressions.append(expression_model(frame))
        index += 1
    cap.release()
    merged = None
    if expressions:
        keys = expressions[0].keys()
        merged = {k: float(np.mean([e[k] for e in expressions])) for k in keys}
    return ClipAnalysis(
        clip=avi.name,
        start=int(sidecar.get("start", 0)),
        frames=index,
        sampled_frames=len(counts),
        max_people=max(counts, default=0),
        mean_people=float(np.mean(counts)) if counts else 0.0,
        node_peak_people=int(sidecar.get("peak_people", 0)),
        expression=merged,
    )


def analyze_store(store_root: Path, *, expression_model=None) -> list[ClipAnalysis]:
    results = []
    for avi in sorted((store_root / "clips").glob("*.avi")):
        out = avi.with_suffix(".analysis.json")
        if out.is_file():
            results.append(ClipAnalysis(**json.loads(out.read_text(encoding="utf-8"))))
            continue
        analysis = analyze_clip(avi, expression_model=expression_model)
        out.write_text(json.dumps(asdict(analysis), ensure_ascii=False, indent=2), encoding="utf-8")
        results.append(analysis)
    return results
