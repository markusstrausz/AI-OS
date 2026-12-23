#!/usr/bin/env python3
"""
Build the browser fonts in user/web/fonts from the Liberation and DejaVu families.

Usage:
  pip install fonttools
  python tools/gen_web_fonts.py --liberation <dir> --dejavu <dir>

The subsets are modified versions, so they are renamed ("Marini ...") as the
SIL Open Font License requires for fonts with a reserved name.
"""

import argparse
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont

OUT = Path(__file__).resolve().parent.parent / "user" / "web" / "fonts"
TEXT = [(0x20, 0x7E), (0xA0, 0x24F), (0x2B0, 0x2FF), (0x370, 0x3FF), (0x400, 0x45F), (0x490, 0x4FF),
        (0x1E00, 0x1EFF), (0x2010, 0x205E), (0x2070, 0x209C), (0x20A0, 0x20BF), (0x2100, 0x214F)]
SYMBOLS = [(0x250, 0x2AF), (0x300, 0x36F), (0x2190, 0x21FF), (0x2200, 0x22FF), (0x2300, 0x23FF), (0x2460, 0x24FF),
           (0x2500, 0x25FF), (0x2600, 0x27BF), (0x27C0, 0x27EF), (0x2900, 0x297F), (0x2B00, 0x2B5F), (0xFFFD, 0xFFFD)]
FONTS = {
    "sans": "LiberationSans-Regular", "sansb": "LiberationSans-Bold",
    "sansi": "LiberationSans-Italic", "sansbi": "LiberationSans-BoldItalic",
    "serif": "LiberationSerif-Regular", "serifb": "LiberationSerif-Bold",
    "serifi": "LiberationSerif-Italic", "serifbi": "LiberationSerif-BoldItalic",
    "mono": "LiberationMono-Regular", "monob": "LiberationMono-Bold",
}


def build(src: Path, dst: Path, ranges, family: str) -> None:
    font = TTFont(src)
    opt = subset.Options()
    opt.hinting = False
    opt.layout_features = []
    opt.drop_tables += ["GSUB", "GPOS", "GDEF", "kern", "FFTM", "DSIG"]
    opt.name_IDs = [0, 1, 2, 4, 6, 13, 14]
    sub = subset.Subsetter(opt)
    sub.populate(unicodes=[c for a, b in ranges for c in range(a, b + 1)])
    sub.subset(font)
    style = font["name"].getDebugName(2) or "Regular"
    for rec in font["name"].names:
        if rec.nameID in (1, 4, 6):
            text = {1: family, 4: f"{family} {style}", 6: f"{family}-{style}".replace(" ", "")}[rec.nameID]
            rec.string = text
    font.save(dst)
    print(f"{dst.name}: {dst.stat().st_size} bytes")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--liberation", required=True)
    ap.add_argument("--dejavu", required=True)
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    for name, src in FONTS.items():
        kind = "Serif" if name.startswith("serif") else "Mono" if name.startswith("mono") else "Sans"
        build(Path(args.liberation) / f"{src}.ttf", OUT / f"{name}.ttf", TEXT, f"Marini {kind}")
    build(Path(args.dejavu) / "DejaVuSans.ttf", OUT / "symbols.ttf", SYMBOLS + [(0x1D400, 0x1D7FF)], "Marini Symbols")


if __name__ == "__main__":
    main()
