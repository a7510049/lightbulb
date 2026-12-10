#!/usr/bin/env python3
"""Subset a static Noto Sans CJK TC font for Studio's translated UI."""

import argparse
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont

studio = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=Path, help="Static Noto Sans CJK TC OTF or TTC")
parser.add_argument("--face", type=int, default=0, help="Face index (3 for NotoSansCJK-Regular.ttc)")
args = parser.parse_args()

characters = {
    char
    for source in (studio / "src/ui").glob("*.[ch]*")
    for char in source.read_text(encoding="utf-8")
    if ord(char) >= 0x2E80
}
with TTFont(args.source, fontNumber=args.face, recalcTimestamp=False) as font:
    if "CFF " not in font or "CJK TC" not in (font["name"].getDebugName(1) or ""):
        parser.error("expected a static Noto Sans CJK TC face")
    missing = characters - {chr(codepoint) for codepoint in font.getBestCmap()}
    if missing:
        parser.error(f"font is missing characters: {''.join(sorted(missing))}")

    options = subset.Options()
    options.name_IDs = [0, 1, 2, 3, 4, 6, 13, 14]
    sub = subset.Subsetter(options=options)
    sub.populate(text="".join(sorted(characters)))
    sub.subset(font)

    license_text = (studio / "assets/fonts/LightbulbTC-LICENSE.txt").read_text(encoding="utf-8")
    names = font["name"]
    for name_id, value in {
        1: "Lightbulb TC",
        3: "Lightbulb TC Regular",
        4: "Lightbulb TC Regular",
        6: "LightbulbTC-Regular",
        13: license_text,
    }.items():
        names.removeNames(nameID=name_id)
        names.setName(value, name_id, 3, 1, 0x409)
    font["CFF "].cff.fontNames = ["LightbulbTC-Regular"]
    top = font["CFF "].cff.topDictIndex[0]
    top.FamilyName = "Lightbulb TC"
    top.FullName = "Lightbulb TC Regular"
    font.save(studio / "assets/fonts/LightbulbTC-Regular.otf")
