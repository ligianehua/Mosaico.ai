"""cafe-station command line: ingest, analyze, report."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
from pathlib import Path

from .analyze import analyze_store
from .ingest import ingest
from .ingest_http import ingest_http
from .report import daily_report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="cafe-station", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    p_ingest = sub.add_parser("ingest", help="copy new clips/metrics from a node volume")
    p_ingest.add_argument("node", help="mounted node volume (USB drive) or http://cafe-node.local")
    p_ingest.add_argument("--store", type=Path, default=Path("store"))
    p_ingest.add_argument("--token", default=None, help="station token configured on the node")
    p_ingest.add_argument("--no-mark", action="store_true", help="do not write .pulled markers back")
    p_analyze = sub.add_parser("analyze", help="run CPU analysis on un-analyzed clips")
    p_analyze.add_argument("--store", type=Path, default=Path("store"))
    p_report = sub.add_parser("report", help="write the Markdown daily report")
    p_report.add_argument("--store", type=Path, default=Path("store"))
    p_report.add_argument("--day", default=datetime.now(timezone.utc).strftime("%Y%m%d"))
    args = parser.parse_args(argv)

    if args.command == "ingest":
        if args.node.startswith(("http://", "https://")):
            r = ingest_http(args.node, args.store, token=args.token, mark_pulled=not args.no_mark)
        else:
            r = ingest(Path(args.node), args.store, mark_pulled=not args.no_mark)
        print(f"ingested {r.clips} clips, {r.metrics_files} metrics files, skipped {r.skipped}")
    elif args.command == "analyze":
        results = analyze_store(args.store)
        print(f"{len(results)} clips analyzed (incremental)")
    elif args.command == "report":
        results = analyze_store(args.store)
        text = daily_report(args.store, args.day, results)
        out = args.store / "reports" / f"{args.day}.md"
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text, encoding="utf-8")
        print(text)
        print(f"written {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
