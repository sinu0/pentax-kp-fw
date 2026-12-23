#!/usr/bin/env python3
"""kphb_stars.h (Star stack) built for the host with sanitizers: made-up full-size shots of a turning sky through a wide lens,
with noise, hot pixels, a sky gradient, a lit ground with lamps and one cloudy shot. The move found against the true one;
star size, noise and leftover hot pixels of the stack against one shot and against a perfect average (nothing moved)."""
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

SIM = r"""
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kphb_stars.h"
@COOL@
#define W 6112
#define H 4060
#define STARS 6000
#define NOISE (1 << 20)
#define HOTS 3000
static double F, SIGMA, DEC, STEP, BLUR = 0; static int N, CLOUDY = -1, GROUND = 1, LAMPS = 40;
static double sx[STARS], sy[STARS], flux[STARS];
static float gauss[NOISE];
static int hx[HOTS], hy[HOTS], hv[HOTS], lx[400], ly[400];
static double rnd(void) { return rand() / (RAND_MAX + 1.0); }
/* where a star that is at the pixel x, y (from the middle) at the start is after t seconds; barrel distortion of 2 % */
static void lens(double *x, double *y, int out) {
    const double r2 = (W / 2.) * (W / 2.) + (H / 2.) * (H / 2.); double u = *x, v = *y;
    if (out) { double r = (u * u + v * v) / r2; *x = u * (1 - .02 * r); *y = v * (1 - .02 * r); return; }
    for (int i = 0; i < 30; i++) { double r = (u * u + v * v) / r2; u = *x / (1 - .02 * r); v = *y / (1 - .02 * r); }
    *x = u; *y = v;
}
static void turn(double *x, double *y, double *z, double t) {
    const double a = 15.041 / 3600 * M_PI / 180 * t, ax = cos(DEC) * .5, ay = -cos(DEC) * sqrt(.75), az = sin(DEC), d = ax * *x + ay * *y + az * *z;
    const double cx = ay * *z - az * *y, cy = az * *x - ax * *z, cz = ax * *y - ay * *x, c = cos(a), s = sin(a);
    *x = *x * c + cx * s + ax * d * (1 - c); *y = *y * c + cy * s + ay * d * (1 - c); *z = *z * c + cz * s + az * d * (1 - c);
}
static void moved(double *x, double *y, double t) {
    double z = F; lens(x, y, 0); turn(x, y, &z, t); *x *= F / z; *y *= F / z; lens(x, y, 1);
}
static double ground(int x) { return GROUND ? H * .78 + 150 * sin(x / 700.) + 60 * sin(x / 90.) : H + 1e3; }
/* no noise: seed 0; hot = with the hot pixels */
static uint16_t *shot(double t, int seed, int hot, int cloudy) {
    static float *l; if (!l) l = malloc(W * H * 4);
    uint16_t *p = malloc(W * H * 2);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
        l[y * W + x] = (300 + 500. * y / H + 200. * x / W + (cloudy ? 2500 + 1200 * sin(x / 400. + y / 600.) * sin(y / 300.) : 0)) * (1 - .3 * ((x - W / 2.) * (x - W / 2.) + (y - H / 2.) * (y - H / 2.)) / 13.5e6);
    for (int i = 0; i < STARS && !cloudy; i++) {
        const int steps = BLUR ? 9 : 1;
        for (int k = 0; k < steps; k++) {
            double x = sx[i], y = sy[i]; moved(&x, &y, t + BLUR * (steps > 1 ? k / 8. : 0)); x += W / 2.; y += H / 2.;
            int r = 4 * SIGMA + 2, cx = floor(x), cy = floor(y);
            if (cx < r || cy < r || cx >= W - r || cy >= H - r) continue;
            double gx[64], gy[64];
            for (int j = -r; j <= r; j++) {
                gx[j + r] = .5 * (erf((cx + j + 1 - x) / SIGMA / M_SQRT2) - erf((cx + j - x) / SIGMA / M_SQRT2));
                gy[j + r] = .5 * (erf((cy + j + 1 - y) / SIGMA / M_SQRT2) - erf((cy + j - y) / SIGMA / M_SQRT2));
            }
            for (int j = -r; j <= r; j++) for (int m = -r; m <= r; m++) l[(cy + j) * W + cx + m] += flux[i] / steps * gx[m + r] * gy[j + r];
        }
    }
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (y > ground(x)) l[y * W + x] = 60 + 40 * sin(x / 3.) * sin(y / 5.) + ((x / 40 + y / 40) % 7 ? 0 : 600);
    for (int i = 0; i < LAMPS; i++) for (int j = -3; j <= 3; j++) for (int m = -3; m <= 3; m++) l[(ly[i] + j) * W + lx[i] + m] += 15000 * exp(-(j * j + m * m) / 2.);
    for (int i = 0; i < HOTS && hot; i++) l[hy[i] * W + hx[i]] += hv[i];
    uint32_t at = seed * 7919u;
    for (int i = 0; i < W * H; i++) {
        if (!(i & 4095)) at = at * 1103515245u + 12345u;
        double v = 128 + l[i]; if (seed) v += gauss[(at + i) & (NOISE - 1)] * sqrt(25 + l[i] * 1.2);
        p[i] = v < 0 ? 0 : v > 16254 ? 16254 : v + .5;
    }
    return p;
}
/* the size (sigma, from the light within 7 pixels) and the noise (between pixels of one colour) */
static void measure(const char *name, const double *p, const double *clean) {
    double size = 0, noise = 0; long n = 0, s = 0, hot = 0;
    for (int i = 0; i < STARS; i++) {
        double x = sx[i] + W / 2., y = sy[i] + H / 2.; int cx = floor(x), cy = floor(y);
        if (flux[i] < 20000 || flux[i] > 60000 * SIGMA * SIGMA || cx < 300 || cy < 300 || cx > W - 300 || cy > ground(cx) - 300 || cy > H - 300) continue;
        int alone = 1;
        for (int k = 0; k < STARS; k++) if (k != i && fabs(sx[k] - sx[i]) < 20 && fabs(sy[k] - sy[i]) < 20 && flux[k] > flux[i] * .01) alone = 0;
        if (!alone) continue;
        double back = 0, sum = 0, mx = 0, my = 0, r2 = 0; int b = 0;
        for (int j = -14; j <= 14; j++) for (int m = -14; m <= 14; m++) if (abs(j) > 11 || abs(m) > 11) { back += p[(cy + j) * W + cx + m]; b++; }
        back /= b;
        for (int j = -7; j <= 7; j++) for (int m = -7; m <= 7; m++) { double v = p[(cy + j) * W + cx + m] - back; sum += v; mx += v * m; my += v * j; }
        mx /= sum; my /= sum;
        for (int j = -7; j <= 7; j++) for (int m = -7; m <= 7; m++) r2 += (p[(cy + j) * W + cx + m] - back) * ((m - mx) * (m - mx) + (j - my) * (j - my));
        size += r2 / sum / 2; s++;
    }
    for (int y = 300; y < H - 300; y++) for (int x = 300; x < W - 300; x++) {
        const double *q = p + y * W + x, *c = clean + y * W + x;
        if (y > ground(x) - 200) continue;
        if (fabs(c[0] - c[2]) < 2) { double d = q[0] - q[2]; if (fabs(d) < 150) { noise += d * d; n++; } }   /* no star here */
        hot += fabs(c[-2] - c[2]) < 5 && fabs(c[0] - c[2]) < 5 && fabs(c[-1] - c[1]) < 5 && q[0] > c[0] + 100;
    }
    printf("%s: size %.3f of %ld stars, noise %.2f, hot %ld\n", name, sqrt(size / s), s, sqrt(noise / n / 2), hot);
}
int main(int c, char **v) {
    /* mm seconds-between shots sigma declination trail cloudy ground lamps light [full] */
    if (c < 11) return 2;
    F = atof(v[1]) / 23.5 * 6016; STEP = atof(v[2]); N = atoi(v[3]); SIGMA = atof(v[4]); DEC = atof(v[5]) * M_PI / 180; BLUR = atof(v[6]);
    CLOUDY = atoi(v[7]); GROUND = atoi(v[8]); LAMPS = atoi(v[9]);
    const int full = c > 11;
    srand(7);
    for (int i = 0; i < NOISE; i++) { double s = 0; for (int k = 0; k < 12; k++) s += rnd(); gauss[i] = s - 6; }
    for (int i = 0; i < STARS; i++) { sx[i] = (rnd() - .5) * W * 1.2; sy[i] = (rnd() - .5) * H * 1.2; flux[i] = atof(v[10]) / pow(rnd() + 1e-4, .9); }
    for (int i = 0; i < HOTS; i++) { hx[i] = 4 + rnd() * (W - 8); hy[i] = 4 + rnd() * (H - 8); hv[i] = 300 / (rnd() + .02); }
    for (int i = 0; i < LAMPS; i++) { lx[i] = 10 + rnd() * (W - 20); ly[i] = ground(lx[i]) + 20 + rnd() * (H - 40 - ground(lx[i])); }
    static st_t a[ST_MAX], b[ST_MAX]; static al_pic_t pic; static st_move_t m, last;
    uint16_t *room = malloc(al_pic_room(W, H)), *low = malloc(W * H * 2), *first = 0, *raw0 = 0;
    uint32_t *sum = calloc(W * H, 4), na = 0, was = 0, used = 1;
    memset(low, 255, W * H * 2);
    for (int i = 0; i <= N; i++) {   /* the first shot goes in last, with all that is known about hot pixels by then */
        const int k = i < N ? i : 0;
        uint16_t *p = i < N ? shot(k * STEP, k + 1, 1, k == CLOUDY) : first;
        if (!i) { first = malloc(W * H * 2); memcpy(first, p, W * H * 2); if (full) { raw0 = malloc(W * H * 2); memcpy(raw0, p, W * H * 2); } }
        for (int y = 0; y < H; y++) darkest(low + y * W, p + y * W, W);
        uint32_t hot = 0;
        for (int y = 0; y < H; y++) hot += cool_row(low, W, H, y, p + y * W);
        if (i == N) { memset(&m, 0, sizeof m); for (int y = 0; y < H; y++) st_add(&m, p, W, H, y, sum + y * W); break; }
        al_pic(&pic, room, p, W, H, 128);
        const uint32_t n = st_find(k ? b : a, &pic);
        if (!k) { na = n; printf("first: %u stars, %u hot\n", n, hot); free(p); continue; }
        m = last; st_guess(&m, was, k);
        const uint32_t fit = st_find_move(&m, a, na, b, n);
        if (!fit) { printf("shot %d: %u stars, left out\n", k + 1, n); free(p); continue; }
        last = m; was = k; used++;
        double worst = 0, s2 = 0; long cnt = 0;
        for (int y = 30; y < H; y += 100) for (int x = 30; x < W; x += 100) {
            if (y > ground(x)) continue;
            double tx = x - W / 2., ty = y - H / 2., ox = tx, oy = ty; moved(&tx, &ty, k * STEP);
            double e = hypot(st_at(m.x, 16 * ox, 16 * oy) / 65536. - (tx - ox), st_at(m.y, 16 * ox, 16 * oy) / 65536. - (ty - oy));
            s2 += e * e; cnt++; if (e > worst) worst = e;
        }
        printf("shot %d: %u stars, %u fit, %u hot, middle moved %.1f %.1f, error rms %.2f worst %.2f\n", k + 1, n, fit, hot, m.x[0] / 65536., m.y[0] / 65536., sqrt(s2 / cnt), worst);
        for (int y = 0; y < H; y++) st_add(&m, p, W, H, y, sum + y * W);
        free(p);
    }
    printf("used %u\n", used);
    if (!full) return 0;
    double *one = malloc(W * H * 8), *stack = malloc(W * H * 8), *best = calloc(W * H, 8), *clean = malloc(W * H * 8);
    uint16_t *q = shot(0, 0, 0, 0);
    for (int i = 0; i < W * H; i++) { clean[i] = q[i]; one[i] = raw0[i]; stack[i] = (sum[i] & 0xFFFFFF) / (double)(sum[i] >> 24); }
    free(q);
    for (uint32_t k = 0; k < used; k++) { q = shot(0, 50 + k, 0, 0); for (int i = 0; i < W * H; i++) best[i] += q[i] / (double)used; free(q); }
    measure("one", one, clean); measure("perfect", best, clean); measure("stack", stack, clean);
    return 0;
}
"""


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    app = (ROOT / "mods/assets/kphb/startrail.c").read_text()   # the hot pixel code sits in the app
    cool = app[app.index("/* Row y of the picture: hot"):app.index("/* Rows 0..rows-1")]
    with tempfile.TemporaryDirectory(prefix="kp-stars-") as td:
        src, exe = Path(td) / "s.c", Path(td) / "s"
        src.write_text(SIM.replace("@COOL@", re.search(r"#define HOT_MIN .*", app)[0] + "\n" + cool))
        subprocess.run(["gcc", "-O2", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", f"-I{ROOT / 'mods/assets/kphb'}", str(src), "-o", str(exe), "-lm"], check=True)

        def run(name, *args):
            r = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, env={"ASAN_OPTIONS": "detect_leaks=0"})
            assert r.returncode == 0, r.stderr[-1500:]
            print(f"  {name}\n      " + r.stdout.replace("\n", "\n      ").rstrip())
            return r.stdout

        # mm, seconds between the shots, shots, star size (sigma), declination, trail in seconds, cloudy shot, ground, lamps, light
        out = run("20 mm, 17 s apart, the third shot cloudy", 20, 17, 6, .95, 35, 0, 2, 1, 40, 400, "full")
        moves = re.findall(r"error rms ([\d.]+) worst ([\d.]+)", out)
        assert len(moves) == 4 and "shot 3: " in out and "used 5" in out and out.count("left out") == 1
        assert all(float(rms) < .2 and float(worst) < .6 for rms, worst in moves), moves
        got = {k: tuple(map(float, v)) for k, *v in re.findall(r"(\w+): size ([\d.]+) of \d+ stars, noise ([\d.]+), hot (\d+)", out)}
        one, best, stack = got["one"], got["perfect"], got["stack"]
        assert stack[0] < 1.2 * one[0] and stack[1] < 1.05 * best[1] and one[2] > 2000 and stack[2] < .03 * one[2], got

        out = run("16 mm, 200 s, trails of 20 s", 16, 66, 4, 1.2, 0, 20, -1, 1, 40, 400)
        moves = re.findall(r"error rms ([\d.]+) worst ([\d.]+)", out)
        assert len(moves) == 3 and all(float(rms) < .4 and float(worst) < 1.5 for rms, worst in moves), moves
        out = run("next to the pole, 1 s apart: hardly any move", 20, 1, 3, 1.2, 85, 0, -1, 1, 0, 400)
        assert "used 3" in out and max(float(v) for v in re.findall(r"worst ([\d.]+)", out)) < .6
    print("stars ok")


if __name__ == "__main__":
    main()
