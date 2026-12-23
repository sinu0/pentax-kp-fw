#!/usr/bin/env python3
"""kphb_hdr.h (a bracket into one 16-bit raw picture) built for the host with sanitizers: a made-up scene over 14 EV, shot
three times with noise, clipping and something that moves; the result against the scene. With LibRaw and a real KP file
there, the packed file is also read by LibRaw."""
import random
import re
import shutil
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
from dng_sample import make_kp_dng, read_kp_dng  # noqa: E402

HOST = r"""
#include <stdio.h>
#include <stdlib.h>
#include "kphb_hdr.h"
/* out.dng look.bin shot.dng ...: 3 = no common tones */
int main(int c, char **v) {
    static hdr_t h; static hdr_look_t look; static dng_t d0, d;
    uint8_t *b0 = 0, *set = 0; int32_t *sum = 0; long sz0 = 0; uint32_t n = 0;
    hdr_start(&h);
    for (int i = 3; i < c; i++) {
        FILE *f = fopen(v[i], "rb");
        fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
        uint8_t *b = malloc(sz);
        dng_t *cur = i > 3 ? &d : &d0;
        if (fread(b, 1, sz, f) != (size_t)sz || !dng_open(b, sz, cur)) return 9;
        fclose(f);
        n = cur->w * cur->h;
        if (i == 3) { b0 = b; sz0 = sz; sum = malloc(n * 4); set = malloc(n); }
        uint16_t *img = malloc(n * 2);
        dng_rd_t r; dng_read_start(&r, cur, b);
        for (uint32_t y = 0; y < cur->h; y++) dng_row(&r, cur, img + y * cur->w);
        for (uint32_t y = 0; y < cur->h; y++) {
            if (i == 3) hdr_first(cur, img + y * cur->w, sum + y * cur->w, set + y * cur->w);
            else hdr_measure(&h, cur, img + y * cur->w, sum + y * cur->w, set + y * cur->w);
        }
        if (i > 3 && !hdr_exposure(&h, i - 3)) return 3;
        for (uint32_t y = 0; i > 3 && y < cur->h; y++) hdr_add(&h, i - 3, cur, img + y * cur->w, sum + y * cur->w, set + y * cur->w);
        free(img); if (i > 3) free(b);
    }
    uint32_t w = d0.w, room = n * 4 + 4096;
    uint8_t *out = malloc(room); uint16_t *row = malloc(w * 4);
    hdr_look_start(&look, &h, &d0);
    if (!hdr_tags(&d0, b0, sz0, &h)) return 4;
    dng_wr_t o; dng_write_start16(&o, &d0, out, room);
    FILE *f = fopen(v[2], "wb");
    for (uint32_t y = 0; y < d0.h; y += 2) {
        for (uint32_t k = 0; k < 2; k++) {
            hdr_row(&h, w, sum + (y + k) * w, set + (y + k) * w, row + k * w);
            dng_put_row(&o, &d0, row + k * w);
        }
        hdr_look(&look, w, row, row + w);
        fwrite(row, 2, 2 * w, f);
    }
    fclose(f);
    uint32_t len = dng_write_end(&o);
    if (!len) return 5;
    dng_patch(b0, &d0, len);
    f = fopen(v[1], "wb");
    fwrite(b0, 1, d0.off, f); fwrite(out, 1, len, f); fwrite(b0 + d0.off + d0.len, 1, sz0 - d0.off - d0.len, f);
    fclose(f);
    printf("%u %u %u %u\n", h.t[1], h.t[2], h.shortest, hdr_ev(&h));
}
"""
ALIGN = r"""
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "kphb_focus.h"
#define W 2048u
#define H 1536u
static double noise(int x, int y) { uint32_t n = x * 374761393u + y * 668265263u; n = (n ^ n >> 13) * 1274126177u; return (n ^ n >> 16) / 4294967296.0; }
static double smooth(double x, double y) {
    int i = floor(x), j = floor(y); double u = x - i, v = y - j; u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
    return (noise(i, j) * (1 - u) + noise(i + 1, j) * u) * (1 - v) + (noise(i, j + 1) * (1 - u) + noise(i + 1, j + 1) * u) * v;
}
static double focus = -1;   /* 0..1: sharp there from left to right, blurred further away; -1: sharp everywhere */
static double left(double size, double x) {   /* of detail of that size, after the blur */
    double r = focus < 0 ? 0 : fabs(x / W - focus) * 60 / size;
    return exp(-2 * r * r);
}
static double light(double x, double y) {   /* detail of 300, 40 and 9 pixels */
    double v = .5 + (smooth(x / 300, y / 300) - .5) * .6 + (smooth(x / 40 + 99, y / 40) - .5) * .3 * left(40, x)
             + (smooth(x / 9, y / 9 + 77) - .5) * .2 * left(9, x);
    return 9000 * v * v * v;
}
static double gauss(void) { double s = 0; for (int i = 0; i < 12; i++) s += rand() / (double)RAND_MAX; return s - 6; }
static uint16_t *shot(double ev, double dx, double dy, double turn, double scale) {   /* at pixel p + move(p) lies the scene's p */
    uint16_t *p = malloc(W * H * 2);
    const double k = 1 + scale, n = k * k + turn * turn;
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
        double cx = x - W / 2. - dx, cy = y - H / 2. - dy;
        double l = light((k * cx + turn * cy) / n + W / 2., (k * cy - turn * cx) / n + H / 2.) * pow(2, ev);
        double v = 128 + l + gauss() * sqrt(9 + l * .3);
        p[y * W + x] = v < 0 ? 0 : v > 16254 ? 16254 : v;
    }
    return p;
}
int main(void) {
    static al_pic_t a, b; static al_move_t m;
    static const double t[][5] = {{0, 0, 0, 0, 0}, {0, 38, -22, 0, 0}, {-3, -61, 17, 0, 0}, {2.5, 12, 90, 0, 0}, {0, 8, -6, .004, 0},
                                  {-2, 0, 0, -.003, 0}, {1, -30, 44, .01, 0}, {0, 0, 0, 0, .03}, {-2, 21, 9, .003, -.02}, {-7, 20, 20, 0, 0}};
    uint16_t *ra = shot(0, 0, 0, 0, 0), *room = malloc(al_pic_room(W, H)), *room2 = malloc(al_pic_room(W, H)), *row = malloc(W * 2);
    uint32_t *maps = malloc(2 * al_map_room(W, H));
    al_pic(&a, room, ra, W, H, 128);
    for (uint32_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        uint16_t *rb = shot(t[i][0], t[i][1], t[i][2], t[i][3], t[i][4]);
        al_pic(&b, room2, rb, W, H, 128);
        al_find(&m, &a, &b, 4 * 16126, maps);
        double worst = 0, sum = 0; uint32_t n = 0;
        for (int32_t y = 40; y < (int32_t)H; y += 80) for (int32_t x = 40; x < (int32_t)W; x += 80) {
            double cx = x - W / 2., cy = y - H / 2.;
            int32_t u = x / 2 - (int32_t)W / 4, v = y / 2 - (int32_t)H / 4;
            double e = hypot(2 * al_round(al_x(&m, u, v)) - (t[i][1] + t[i][4] * cx - t[i][3] * cy),
                             2 * al_round(al_y(&m, u, v)) - (t[i][2] + t[i][3] * cx + t[i][4] * cy));
            sum += e; n++; if (e > worst) worst = e;
        }
        al_row(&m, rb, W, H, 700, row);
        printf("%g EV, moved %g %g, turn %g, scale %g: found %.1f %.1f %.4f %.4f, error mean %.2f worst %.2f\n", t[i][0], t[i][1], t[i][2],
               t[i][3], t[i][4], m.x / 32768., m.y / 32768., m.turn / 65536., m.scale / 65536., sum / n, worst);
        free(rb);
    }
    /* a focus stack: 5 shots, each sharp elsewhere, larger and moved */
    static fs_t f; static al_pic_t p[2]; static al_move_t s;
    uint16_t *out = 0;
    double alone = 1e9, stack;
    al_move_t all = {0, 0, 0, 0};
    uint32_t *blocks = malloc(fs_room(W, H));
    fs_start(&f, blocks, W, H);
    for (uint32_t i = 0; i < 6; i++) {
        if (i < 5) {
            focus = .1 + .2 * i;
            uint16_t *rb = shot(0, 3. * i, -2. * i, 0, .006 * i);
            al_pic(&p[i & 1], i & 1 ? room2 : room, rb, W, H, 128);
            if (i) { al_find(&s, &p[~i & 1], &p[i & 1], 4 * 16126, maps); al_then(&all, &s); }
            fs_detail(&f, &p[i & 1], &all);
            fs_choose(&f, !i);
            if (!i) { out = rb; continue; }
            for (uint32_t y = 0; y < H; y++) { al_row(&all, rb, W, H, y, row); fs_row(&f, W, y, row, out + y * W); }
            free(rb);
        }
        uint16_t *q = i < 5 ? shot(0, 0, 0, 0, 0) : out;   /* what one shot gives at best, then the stack */
        focus = -1;
        double e = 0; uint32_t n = 0;
        for (uint32_t y = 100; y < H - 100; y += 3) for (uint32_t x = 100; x < W - 100; x += 3) {
            double d = q[y * W + x] - 128 - light(x, y);
            e += d * d; n++;
        }
        e = sqrt(e / n);
        if (i < 5) { if (e < alone) alone = e; free(q); } else stack = e;
    }
    printf("focus stack of 5: scale %.4f moved %.1f %.1f, error %.1f, of the best shot alone %.1f\n", all.scale / 65536., all.x / 32768., all.y / 32768., stack, alone);
}
"""
W, H = 160, 96
MOVED = (range(40, 48), range(100, 110))   # rows and columns where only the third shot has something


def align(td):
    """Shots with other exposures, moved and turned: how many pixels the shift found for each tile is off."""
    (td / "a.c").write_text(ALIGN)
    subprocess.run(["gcc", "-O2", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", f"-I{ROOT / 'mods/assets/kphb'}", str(td / "a.c"), "-o", str(td / "a"), "-lm"], check=True)
    out = subprocess.run([str(td / "a")], capture_output=True, text=True, env={"ASAN_OPTIONS": "detect_leaks=0"})
    assert out.returncode == 0, out.stderr[-1500:]
    print("      " + out.stdout.replace("\n", "\n      ").rstrip())
    lines = out.stdout.splitlines()
    stack, alone = (float(v) for v in re.search(r"error ([\d.]+), .* ([\d.]+)$", lines.pop()).groups())
    assert stack < alone * .6, (stack, alone)
    return [float(line.rsplit(" ", 1)[1]) for line in lines]


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    rnd = random.Random(5)
    # light in the first shot's steps: 2 .. 2^16.5 from left to right, the colours of a cell differ
    scene = [[2 ** (1 + 15.5 * (x // 2) / (W // 2 - 1)) * (1, .7, .7, .5)[(y & 1) * 2 + (x & 1)] for x in range(W)] for y in range(H)]

    def shot(ev, black=128, white=16254, moved=False):
        rows = []
        for y in range(H):
            row = []
            for x in range(W):
                light = scene[y][x] * (8 if moved and y in MOVED[0] and x in MOVED[1] else 1) * 2 ** ev
                v = black + light + rnd.gauss(0, (9 + light * .3) ** .5)
                row.append(int(min(white, max(0, round(v)))))
            rows.append(row)
        return make_kp_dng(rows, black=black, white=white)

    with tempfile.TemporaryDirectory(prefix="kp-hdr-") as td:
        td = Path(td)
        worst = align(td)
        assert worst[0] == 0 and max(worst[:9]) < 3, worst
        (td / "t.c").write_text(HOST)
        subprocess.run(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra",
                        "-Werror", "-Wno-unused-function", f"-I{ROOT / 'mods/assets/kphb'}", str(td / "t.c"), "-o", str(td / "t")], check=True)

        def run(*shots):
            for i, s in enumerate(shots):
                (td / f"{i}.dng").write_bytes(s)
            r = subprocess.run([str(td / "t"), str(td / "out.dng"), str(td / "look"), *(str(td / f"{i}.dng") for i in range(len(shots)))],
                               capture_output=True, text=True, env={"ASAN_OPTIONS": "detect_leaks=0"})
            assert r.returncode in (0, 3), (r.returncode, r.stderr[-1500:])
            return [int(v) for v in r.stdout.split()]

        first = shot(0)
        t1, t2, shortest, ev = run(first, shot(-3), shot(3, 512, 15871, moved=True))
        assert abs(t1 - 128) <= 2 and abs(t2 - 8192) < 120 and shortest == t1 and abs(ev / 65536 - 3) < .03, (t1, t2, ev)
        rows = read_kp_dng((td / "out.dng").read_bytes())
        err = {"dark": [], "mid": [], "bright": [], "moved": []}
        for y in range(H):
            for x in range(W):
                got, want = (rows[y][x] - 512) / 4 * 1024 / t1, scene[y][x]
                part = "moved" if y in MOVED[0] and x in MOVED[1] else "dark" if want < 60 else "mid" if want < 12000 else "bright"
                if want < 16126 * 1024 / t1 * .95:
                    err[part].append((got - want) / (want if part != "dark" else 1))
                else:
                    assert rows[y][x] > 60000, (x, y, rows[y][x])
        rms = {k: (sum(e * e for e in v) / len(v)) ** .5 for k, v in err.items()}
        bias = {k: sum(v) / len(v) for k, v in err.items()}
        print("  ok  3 shots, 6 EV apart: " + ", ".join(f"{k} rms {rms[k]:.3f} bias {bias[k]:+.3f}" for k in rms))
        # the first shot alone has a noise of 3 steps in the dark
        assert rms["dark"] < 1.3 and abs(bias["dark"]) < .5 and rms["mid"] < .05 and rms["bright"] < .08, rms
        assert abs(bias["mid"]) < .01 and abs(bias["bright"]) < .02 and rms["moved"] < .2, bias

        look = array("H", (td / "look").read_bytes())
        for x in range(0, W, 2):   # brightness of the first shot, never past white, rising from left to right
            assert look[x] <= 16254 and (scene[0][x] > 7000 or abs(look[x] - 128 - scene[0][x]) < 12 + scene[0][x] * .15), (x, look[x], scene[0][x])
        assert look[W - 2] > look[W - 20] > look[W - 50], [look[x] for x in range(W - 60, W, 10)]

        assert run(first, shot(-9)) == [], "no common tones: refused"
        # one shot alone: 512 + 4 x light, or white. Differences of every size, also the one of 32768 that has a class of its own
        steps = [[rnd.choice((128, 129, 130, 140, 200, 500, 3000, 8062, 8062, 15000, 16254, 16254)) for _ in range(W)] for _ in range(H)]
        run(make_kp_dng(steps))
        got, want = read_kp_dng((td / "out.dng").read_bytes()), [[65016 if v == 16254 else 512 + 4 * (v - 128) for v in r] for r in steps]
        assert got == want, [(y, x, got[y][x], want[y][x]) for y in range(H) for x in range(W) if got[y][x] != want[y][x]][:4]
        real = ROOT / "ext/samples/IMGP0236.DNG"
        if real.exists() and shutil.which("unprocessed_raw"):   # LibRaw reads the 16-bit strip: a real shot alone, as above
            pix = {}
            for name, data in (("in", real.read_bytes()), ("out", None)):
                if data is None:
                    run(real.read_bytes())
                    data = (td / "out.dng").read_bytes()
                (td / f"{name}.dng").write_bytes(data)
                subprocess.run(["unprocessed_raw", f"{name}.dng"], cwd=td, check=True, capture_output=True)
                pgm = next(p for p in td.glob(f"{name}.dng*") if p.suffix == ".pgm").read_bytes()
                pix[name] = array("H", pgm[-2 * 6112 * 4060:])
                pix[name].byteswap()
            top = 16254 - (16126 >> 6)
            diff = sum(b != (65016 if a >= top else max(0, 512 + 4 * (a - 128))) for a, b in zip(pix["in"], pix["out"]))
            assert not diff and len(set(pix["out"][12_000_000:12_100_000])) > 100, diff
            print("  ok  LibRaw reads the 16-bit file of a real shot: all 24.8 million pixels right")
    print("hdr ok")


if __name__ == "__main__":
    main()
