from PIL import Image, ImageDraw
H = 30; S = 4           # draw at 4x, then shrink
W = 140
im = Image.new("L", (W * S, H * S), 0); d = ImageDraw.Draw(im)
def P(pts): d.polygon([(x * S, y * S) for x, y in pts], fill=255)
def R(x0, y0, x1, y1): P([(x0, y0), (x1, y0), (x1, y1), (x0, y1)])
w = 7   # stroke
x = 2
# K
R(x, 0, x + w, H)
P([(x + w, 12), (x + w + 12, 0), (x + w + 21, 0), (x + w + 4, 17)])
P([(x + w + 2, 13), (x + w + 8, 11), (x + w + 22, H), (x + w + 13, H)])
x += w + 24
# P
R(x, 0, x + w, H)
d.rounded_rectangle([x * S, 0, (x + 22) * S, 19 * S], radius=8 * S, fill=255)
d.rounded_rectangle([(x + w) * S, 5 * S, (x + 15) * S, 14 * S], radius=3 * S, fill=0)
x += 26
# X: "/" solid, "\" as two bands with a gap (inline stripe)
P([(x + 18, 0), (x + 27, 0), (x + 9, H), (x + 0, H)])
P([(x + 0, 0), (x + 6, 0), (x + 24, H), (x + 18, H)])
P([(x + 9, 0), (x + 13, 0), (x + 31, H), (x + 27, H)])
x += 35
# +
R(x + 6, 5, x + 12, 25); R(x, 12, x + 18, 18)
x += 20
im = im.resize((W, H), Image.LANCZOS)
# italic: shear, the top 7 px further right
out = Image.new("L", (W + 8, H), 0)
for r in range(H):
    sh = round((H - 1 - r) * 7 / (H - 1))
    out.paste(im.crop((0, r, W, r + 1)), (sh, r))
bits = out.point(lambda v: 255 if v > 110 else 0)
bb = bits.getbbox(); bits = bits.crop((0, 0, bb[2], H)); bw = bits.size[0]
bits.resize((bw * 4, H * 4), Image.NEAREST).save("preview.png")
rows = []
for r in range(H):
    runs, c = [], 0
    while c < bw:
        if bits.getpixel((c, r)):
            s = c
            while c < bw and bits.getpixel((c, r)): c += 1
            runs += [s, c - s]
        else: c += 1
    rows.append(runs)
# packed: per row: n_runs, then (start, len) pairs
flat = []
for runs in rows: flat += [len(runs) // 2] + runs
print(bw, len(flat))
open("logo.inc", "w").write(f"#define LOGO_W {bw}\n#define LOGO_H {H}\nstatic const uint8_t LOGO_RUNS[] = {{" + ",".join(map(str, flat)) + "};\n")
