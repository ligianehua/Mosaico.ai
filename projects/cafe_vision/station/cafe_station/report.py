"""Daily report: merges the node's metrics lines with clip analyses into one Markdown file."""
from __future__ import annotations

import json
from collections import defaultdict
from datetime import datetime, timezone
from pathlib import Path

from .analyze import ClipAnalysis

HOURS = list(range(8, 20))


def _last_metrics_line(day_file: Path) -> dict | None:
    last = None
    for line in day_file.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line:
            last = json.loads(line)
    return last


def daily_report(store_root: Path, day: str, analyses: list[ClipAnalysis]) -> str:
    """day: YYYYMMDD as written by the node."""
    metrics = _last_metrics_line(store_root / "metrics" / f"{day}.jsonl") if (store_root / "metrics" / f"{day}.jsonl").is_file() else None
    day_start = datetime.strptime(day, "%Y%m%d").replace(tzinfo=timezone.utc).timestamp()
    todays = [a for a in analyses if day_start <= a.start < day_start + 86400]
    by_hour: dict[int, list[ClipAnalysis]] = defaultdict(list)
    for a in todays:
        by_hour[datetime.fromtimestamp(a.start, tz=timezone.utc).hour].append(a)

    lines = [f"# cafe_vision 日报 {day[:4]}-{day[4:6]}-{day[6:]}", ""]
    if metrics:
        lines += [
            f"- 今日客流（设备计数）: **{metrics['visitors']}** 人次，{metrics['sessions']} 次到访，平均停留 {metrics['avg_dwell_min']} 分钟",
            f"- 片段: {metrics['clips']} 段，设备存储占用 {metrics['storage_pct']}%",
            "",
            "| 时段 | 到访 | 片段 | 画面内峰值 (站点复核) |",
            "| --- | ---: | ---: | ---: |",
        ]
        for i, h in enumerate(HOURS):
            clips = by_hour.get(h, [])
            peak = max((c.max_people for c in clips), default=0)
            lines.append(f"| {h:02d}:00 | {metrics['hourly'][i]} | {len(clips)} | {peak} |")
    else:
        lines.append("_设备当天没有上传指标（时钟未同步或尚未拉取）。_")
    if todays:
        lines += ["", f"复核片段 {len(todays)} 段，站点 HOG 人数与设备人脸计数的最大偏差: "
                  f"{max(abs(a.max_people - a.node_peak_people) for a in todays)}。"]
        if any(a.expression for a in todays):
            agg: dict[str, list[float]] = defaultdict(list)
            for a in todays:
                for k, v in (a.expression or {}).items():
                    agg[k].append(v)
            lines += ["", "氛围（表情模型均值，聚合、不记名）:"]
            lines += [f"- {k}: {sum(v) / len(v):.2f}" for k, v in sorted(agg.items())]
    lines += ["", "_所有分析在本地完成，未上传任何画面。_"]
    return "\n".join(lines) + "\n"
