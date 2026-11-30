# Station models

Stage 1 ships with OpenCV's built-in HOG person detector (no download).

Stage 2 (facial expression, aggregate only) is intentionally not bundled:
drop an ONNX classifier into this folder and wire it through
`cafe_station.analyze.analyze_store(expression_model=...)` as a callable that
maps a BGR frame to `{label: probability}`. Candidate open-weights models
include the HSEmotion family (ONNX exports run on CPU with onnxruntime).
Keep the output aggregated per day; never store per-person results.
