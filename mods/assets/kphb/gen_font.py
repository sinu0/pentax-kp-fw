#!/usr/bin/env python3
"""Make font8x16.h (ASCII 32..126, 8x16 1-bit, MSB = left pixel) from DejaVu Sans Mono Bold with ImageMagick.

The header is committed; run this only to change the font: python3 mods/assets/kphb/gen_font.py
"""
import subprocess
from pathlib import Path

DIR = Path(__file__).resolve().parent
FONT = "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf"


def glyph(ch):
    raw = subprocess.run(["magick", "-size", "8x16", "xc:black", "-font", FONT, "-pointsize", "13", "-fill", "white",
                          "-gravity", "center", "-annotate", "+0+0", ch, "-depth", "8", "gray:-"],
                         capture_output=True, check=True).stdout
    assert len(raw) == 128, len(raw)
    return [sum(0x80 >> x for x in range(8) if raw[y * 8 + x] >= 112) for y in range(16)]


def main():
    rows = []
    for c in range(32, 127):
        ch = chr(c)
        g = glyph("\\" + ch if ch in "\\@%" else ch) if ch != " " else [0] * 16
        rows.append("    {" + ", ".join(f"0x{b:02x}" for b in g) + f"}},  /* {c:3d} {ch if ch not in '*/' else ' '} */")
    out = DIR / "font8x16.h"
    out.write_text("/* 8x16 ASCII 32..126 from DejaVu Sans Mono Bold (Bitstream Vera license), made by gen_font.py */\n"
                   "static const unsigned char g_font8x16[95][16] = {\n" + "\n".join(rows) + "\n};\n")
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
