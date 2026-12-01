#!/usr/bin/env python3
"""Regenerate the dashboard's Noto Sans SC subsets from the system Noto CJK collection.

Usage: python3 tools/subset_fonts.py [--source-dir /usr/share/fonts/opentype/noto]
Requires fontTools (pip install fonttools). The glyph list is every CJK character used by
components/app_dashboard/ui/main.json (static text and font_charset) plus ASCII.
"""
from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCENE = HERE.parent / "components" / "app_dashboard" / "ui" / "main.json"
FONTS = SCENE.parent / "fonts"
FACE_INDEX_SC = 2  # 'Noto Sans CJK SC' inside NotoSansCJK-*.ttc


def scene_characters(scene: Path) -> str:
    chars: set[str] = set()
    for path in sorted(scene.parent.glob("*.json")):  # every scene sharing the fonts directory
        data = json.loads(path.read_text(encoding="utf-8"))
        for obj in data["objects"]:
            for key in ("text", "font_charset"):
                chars.update(obj.get(key, ""))
    return "".join(sorted(c for c in chars if ord(c) > 0x7E))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, default=Path("/usr/share/fonts/opentype/noto"))
    args = parser.parse_args()
    text = scene_characters(SCENE)
    for weight in ("Regular", "Bold"):
        source = args.source_dir / f"NotoSansCJK-{weight}.ttc"
        target = FONTS / f"NotoSansSC-{weight}-subset.otf"
        subprocess.run([
            "pyftsubset", str(source), f"--font-number={FACE_INDEX_SC}", f"--text={text}",
            "--unicodes=U+0020-007E,U+00B7,U+2022,U+2026", "--layout-features=", "--no-hinting",
            "--desubroutinize", f"--output-file={target}",
        ], check=True)
        print(f"{target.name}: {target.stat().st_size} bytes, {len(text)} CJK glyphs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
