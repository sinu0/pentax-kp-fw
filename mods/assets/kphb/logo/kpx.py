"""The launcher's header logo KPx: heavy geometric letters after the Pentax LX badge's style (own drawing), italic,
a lower-case x whose down stroke has an inline stripe. Writes kpx.h (runs per row: count, then start/length pairs)
for menu.c and kpx-preview.png. python3 kpx.py (needs PIL)."""
from pathlib import Path
from PIL import Image, ImageDraw

H, S, SHEAR = 30, 4, 7
im = Image.new("L", (200 * S, H * S), 0)
d = ImageDraw.Draw(im)


def poly(pts, fill=255):
    d.polygon([(x * S, y * S) for x, y in pts], fill=fill)


def rect(x0, y0, x1, y1):
    poly([(x0, y0), (x1, y0), (x1, y1), (x0, y1)])


x = 1
# K: stem, a diagonal band up from its middle, the leg down from the band
rect(x, 0, x + 8, H)
poly([(x + 8, 11), (x + 17, 0), (x + 27, 0), (x + 8, 22)])
poly([(x + 12, 16), (x + 18, 10), (x + 29, H), (x + 19, H)])
x += 32
# P: stem and a rounded bowl
rect(x, 0, x + 8, H)
d.rounded_rectangle([x * S, 0, (x + 24) * S, 19 * S], radius=9 * S, fill=255)
d.rounded_rectangle([(x + 8) * S, 6 * S, (x + 16) * S, 13 * S], radius=3 * S, fill=0)
x += 29
# x (lower case, 20 px): "/" solid, "\" as two bands; the stripe between them cuts through the "/" too
top = 9
poly([(x + 19, top), (x + 29, top), (x + 10, H), (x + 0, H)])
poly([(x + 0, top), (x + 8, top), (x + 25, H), (x + 17, H)])
poly([(x + 8, top), (x + 11, top), (x + 28, H), (x + 25, H)], fill=0)
poly([(x + 11, top), (x + 15, top), (x + 32, H), (x + 28, H)])
x += 33

w = x
im = im.crop((0, 0, w * S, H * S)).resize((w, H), Image.LANCZOS)
out = Image.new("L", (w + SHEAR + 1, H), 0)
for r in range(H):   # italic: the top SHEAR px further right
    out.paste(im.crop((0, r, w, r + 1)), (round((H - 1 - r) * SHEAR / (H - 1)), r))
bits = out.point(lambda v: 255 if v > 110 else 0)
bw = bits.getbbox()[2]
bits = bits.crop((0, 0, bw, H))
here = Path(__file__).parent
bits.resize((bw * 4, H * 4), Image.NEAREST).save(here / "kpx-preview.png")
flat = []
for r in range(H):
    runs, c = [], 0
    while c < bw:
        if bits.getpixel((c, r)):
            s0 = c
            while c < bw and bits.getpixel((c, r)):
                c += 1
            runs += [s0, c - s0]
        else:
            c += 1
    flat += [len(runs) // 2] + runs
(here / "kpx.h").write_text("/* the KPx header logo, made by logo/kpx.py */\n"
                            f"#define LOGO_W {bw}\n#define LOGO_H {H}\n"
                            "static const uint8_t LOGO_RUNS[] = {" + ",".join(map(str, flat)) + "};\n")
print(f"kpx.h: {bw} x {H}, {len(flat)} bytes")
