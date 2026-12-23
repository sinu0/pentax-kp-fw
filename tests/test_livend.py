#!/usr/bin/env python3
"""Live ND (`mods/assets/kphb/kphb_livend.h`) without QEMU.

- Arithmetic: the ARM code the camera runs, in Unicorn, against a plain reference: the sums up to 256 white frames, halving, the
  mean (8 bits and 16-bit RGB), lighten with its colour. Row lengths with a partial last word; nothing is written past the row.
  Prints the instructions per 2992x2000 frame.
- When to read: the real rule in a simulated camera whose ColorProcess writes one slot row by row, with jitter, a slow
  processor, stolen CPU time and VSYNC counter restarts: every band used comes whole from one frame, no frame is used twice
  for a band, and all bands have the same number of samples.
Skips without clang."""
import random
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "mods/assets/kphb"))
import build  # noqa: E402

CODE, DATA, STACK, RET = 0x10000, 0x100000, 0x800000, 0x900000
W, H = 2992, 2000

ARM = """#include "kphb_livend.h"
uint32_t f_add(uint32_t *s, const uint32_t *p, uint32_t n) { nd_add(s, p, n); return 0; }
uint32_t f_copy(uint32_t *d, const uint32_t *p, uint32_t n) { nd_copy(d, p, n); return 0; }
uint32_t f_halve(uint32_t *s, uint32_t n) { nd_halve(s, n); return 0; }
uint32_t f_k(uint32_t w) { return nd_k(w); }
uint32_t f_mean(uint32_t *d, const uint32_t *s, uint32_t n, uint32_t k) { nd_mean(d, s, n, k); return 0; }
uint32_t f_rgb16(uint16_t *d, const uint32_t *y, const uint32_t *uv, uint32_t n, uint32_t k) { nd_rgb16(d, y, uv, n, k); return 0; }
uint32_t f_max(uint32_t *d, const uint32_t *p, uint32_t n) { nd_max(d, p, n); return 0; }
uint32_t f_max_uv(uint32_t *d, uint32_t *duv, const uint32_t *p, const uint32_t *uv, uint32_t n) { nd_max_uv(d, duv, p, uv, n); return 0; }
"""


class Arm:
    def __init__(self, td: Path):
        from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, Uc
        from unicorn import arm_const as reg
        self.reg = reg
        src, obj, elf, raw = (td / f"nd.{e}" for e in ("c", "o", "elf", "raw"))
        src.write_text(ARM)
        build.run(["clang", *build.CFLAGS_COMMON, "-mthumb", "-O2", "-c", str(src), "-o", str(obj)])   # as build.py builds livend
        ld = td / "nd.ld"
        ld.write_text(build.APP_LD.replace("@BASE@", hex(CODE)))
        build.run(["ld.lld", "-T", str(ld), "-e", "f_add", str(obj), "-o", str(elf)])
        build.run(["llvm-objcopy", "-O", "binary", str(elf), str(raw)])
        self.sym = {f[2]: int(f[0], 16) for f in (line.split() for line in build.run(["llvm-nm", str(elf)]).stdout.splitlines())}
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.ctl_set_cpu_model(reg.UC_CPU_ARM_CORTEX_A9)
        for at, size in ((CODE, 0x10000), (DATA, 0x100000), (STACK, 0x10000), (RET, 0x1000)):
            self.uc.mem_map(at, size)
        self.uc.mem_write(CODE, raw.read_bytes())
        self.count = 0
        self.uc.hook_add(UC_HOOK_CODE, self._step)

    def _step(self, *_):
        self.count += 1

    def call(self, name, *args):
        """r0 after the function; bytes go into memory first, and `self.out` has every buffer back"""
        r, at, bufs, regs = self.reg, DATA, [], []
        for a in args:
            if isinstance(a, (bytes, bytearray)):
                self.uc.mem_write(at, bytes(a) + b"\xA5" * 64)   # a guard: a write past the buffer shows
                bufs.append((at, len(a)))
                regs.append(at)
                at += (len(a) + 64 + 31) & ~31
            else:
                regs.append(a)
        sp = STACK + 0xFF00
        for i, v in enumerate(regs):
            if i < 4:
                self.uc.reg_write(r.UC_ARM_REG_R0 + i, v)
            else:
                self.uc.mem_write(sp + 4 * (i - 4), struct.pack("<I", v))
        self.uc.reg_write(r.UC_ARM_REG_SP, sp)
        self.uc.reg_write(r.UC_ARM_REG_LR, RET | 1)
        self.count = 0
        self.uc.emu_start(self.sym[name] | 1, RET)
        self.out = []
        for a, n in bufs:
            assert self.uc.mem_read(a + n, 64) == b"\xA5" * 64, f"{name}: wrote past its buffer"
            self.out.append(bytes(self.uc.mem_read(a, n)))
        return self.uc.reg_read(r.UC_ARM_REG_R0)


def pad(b: bytes, fill=0xEE) -> bytes:
    """a row padded to a whole word with bytes that must not count"""
    return b + bytes([fill]) * (-len(b) % 4)


def unsum(s: bytes, n: int) -> list:
    """the 16-bit sums in pixel order; what lies past the row must be 0"""
    h = struct.unpack(f"<{len(s) // 2}H", s)
    v = [h[(x & ~3) | (x & 1) << 1 | (x >> 1 & 1)] for x in range(len(h))]
    assert not any(v[n:]), "the sums past the row are not 0"
    return v[:n]


def arithmetic(arm: Arm) -> None:
    rnd = random.Random(6)
    sizes = [*range(1, 21), 45, 46, 47, W]
    for n in sizes:
        words = (n + 3) // 4
        rows = [bytes(rnd.choice((0, 255, rnd.randrange(256))) for _ in range(n)) for _ in range(5)]
        s = bytes(8 * words)
        for p in rows:
            arm.call("f_add", s, pad(p), n)
            s = arm.out[0]
        want = [sum(c) for c in zip(*rows)]
        assert unsum(s, n) == want, n
        k = arm.call("f_k", 256 * 5)
        arm.call("f_mean", bytes(4 * words), s, n, k)
        got = arm.out[0][:n]
        assert all(abs(g - v / 5) <= 0.5 + 1 / 256 for g, v in zip(got, want)), n
        d = duv = bytes(4 * words)
        ref, col = [0] * (n + 1), [0] * (n + 1)
        for p in rows + rows[:1]:
            uv = bytes(rnd.randrange(256) for _ in range(n))
            arm.call("f_max_uv", d, duv, pad(p), pad(uv), n)
            d, duv = arm.out[:2]
            for x in range(0, n, 2):   # the colour of the frame whose pair of pixels is brighter than all before
                if sum(p[x:x + 2]) >= sum(ref[x:x + 2]):
                    col[x:x + 2] = (uv[x:x + 2] + b"\0")[:2]
                ref[x:x + 2] = (max(a, b) for a, b in zip(ref[x:x + 2], p[x:x + 2] + b"\0"))
            assert (d[:n], duv[:n]) == (bytes(ref[:n]), bytes(col[:n])) and not any(d[n:] + duv[n:]), n
        m = bytes(4 * words)
        for p in rows:
            arm.call("f_max", m, pad(p), n)
            m = arm.out[0]
        assert m == d, n
    # 256 white frames just fit; then the halved sums and their weight still give white, and take 128 frames more
    s = bytes(8 * 4)
    white = bytes([255, 254, 1, 0] * 4)
    for i in range(256):
        arm.call("f_add", s, white, 15)
        s = arm.out[0]
    assert max(unsum(s, 15)) == 65280
    weight = 65536
    for _ in range(3):
        arm.call("f_mean", bytes(16), s, 15, arm.call("f_k", weight))
        assert arm.out[0][:15] == white[:15], (weight, arm.out[0])
        arm.call("f_halve", s, len(s) // 4)
        s, weight = arm.out[0], weight // 2
        assert unsum(s, 15) == [128 * v for v in white[:15]]
        for i in range(128):
            arm.call("f_add", s, white, 15)
            s = arm.out[0]
        weight += 128 * 256
    # every weight: the mean is the rounded one for sums from 0 to white
    for frames in (1, 2, 3, 7, 77, 181, 255, 256):
        k = arm.call("f_k", 256 * frames)
        v = [rnd.randrange(255 * frames + 1) for _ in range(62)] + [0, 255 * frames]
        arm.call("f_mean", bytes(64), struct.pack("<64H", *v), 64, k)
        got = [arm.out[0][(i & ~3) | (i & 1) << 1 | (i >> 1 & 1)] for i in range(64)]
        assert all(abs(g - o / frames) <= 0.5 + 1 / 128 for g, o in zip(got, v)), frames
        # 16 bits per colour, against the JFIF formulas
        y, uv = [rnd.randrange(255 * frames + 1) for _ in range(16)], [rnd.randrange(255 * frames + 1) for _ in range(16)]
        def pack(p):
            return struct.pack("<16H", *(p[(i & ~3) | (i & 1) << 1 | (i >> 1 & 1)] for i in range(16)))
        arm.call("f_rgb16", bytes(16 * 6), pack(y), pack(uv), 16, k)
        rgb = struct.unpack("<48H", arm.out[0])
        for x in range(16):
            l, cb, cr = y[x] / frames * 257, uv[x & ~1] / frames * 257 - 32896, uv[x | 1] / frames * 257 - 32896
            ref3 = (l + 1.402 * cr, l - 0.344136 * cb - 0.714136 * cr, l + 1.772 * cb)
            for g, r in zip(rgb[3 * x:3 * x + 3], ref3):
                assert abs(g - min(max(r, 0), 65535)) < 8, (frames, x, g, r)
    row = bytes(W)
    cost = {}
    for name, args in (("f_copy", (row + bytes(16), row + bytes(16), W)), ("f_add", (row + row, row, W)),
                       ("f_max", (row, row, W)), ("f_max_uv", (row, row, row, row, W))):
        arm.call(name, *args)
        cost[name] = arm.count
    avg = H * 3 // 2 * (cost["f_copy"] + cost["f_add"])
    light = H * 3 // 2 * cost["f_copy"] + H // 2 * (cost["f_max"] + cost["f_max_uv"])
    assert avg < 25e6 and light < 25e6, (avg, light)
    arm.call("f_mean", row, row + row, W, 1 << 24)
    print(f"  ok  arithmetic; instructions per 2992x2000 frame: average {avg / 1e6:.1f} M, lighten {light / 1e6:.1f} M, "
          f"the mean at the end {H * 3 // 2 * arm.count / 1e6:.1f} M")


SIM = r"""
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "kphb_livend.h"
#define ROWS 2000u
#define BAND 4u
static uint32_t dv(uint32_t a, uint32_t b) { return a / b; }
static double t, per, row, vd0;           /* true time, us */
static uint32_t miss_f;                   /* the LV task puts the counter back to 0 in this frame */
static double miss_t;
static double rnd(void) { return rand() / (RAND_MAX + 1.0); }
static uint32_t frame(void) { return (uint32_t)((t - vd0) / per); }
static double late[256];                  /* how much later than the VSYNC the LV task counts it */
static uint32_t counter(void) {
    uint32_t f = frame();
    if (t < vd0 + f * per + late[f & 255u]) f--;
    return (t >= miss_t ? f - miss_f : f + 65500u) & 0xFFFFu;
}
static uint32_t ms(void) { return (uint32_t)(t / 1000.0); }
static double steal;                      /* chance per step that another task takes the processor */
static double stolen;
static void spend(double us) {
    t += us;
    if (rnd() < steal) { const double x = rnd() * (rnd() < 0.05 ? 150000.0 : 4000.0); t += x; stolen += x; }
}
static nd_t s;
static void poll(uint32_t *m0, uint32_t *m1) {
    *m0 = ms(); spend(0.3); uint32_t v = counter(); spend(0.3); *m1 = ms();
    nd_poll(&s, *m0, v, *m1);
}
int main(void) {
    static const double pass_ms[] = { 5, 30, 60, 75, 95, 140, 400 };
    for (uint32_t seed = 1; seed <= 1050; seed++) {
        srand(seed);
        const uint32_t hd = 758, vd = seed % 2 ? 6348 : 4240;
        const double cost = pass_ms[seed % 7] * 1000.0 / (ROWS / BAND);
        steal = seed % 3 == 0 ? 0.0 : seed % 3 == 1 ? 0.0005 : 0.01;
        per = hd * vd / 72.115 * (1 + (rnd() - 0.5) * 2e-4); row = hd * 2 / 72.115;
        t = 5e6 + rnd() * 1e5 + (seed % 5 == 0 ? 4290e6 : 0);   /* the us clock wraps */
        vd0 = t - rnd() * per;
        for (uint32_t i = 0; i < 256; i++) late[i] = rnd() < (seed % 6 < 3 ? 0.0 : 0.2) ? rnd() * 6000 : rnd() * 100;
        miss_f = seed % 4 == 0 ? 40 : 1u << 30;
        miss_t = vd0 + (miss_f + rnd()) * per;
        static uint32_t last[ROWS / BAND], n[ROWS / BAND];
        for (uint32_t i = 0; i < ROWS / BAND; i++) last[i] = n[i] = 0;
        nd_start(&s, counter());
        nd_rate(&s, hd, vd, 2, ROWS, dv);
        assert(s.per > per - 20 && s.per < per + 20 && s.row256 / 256.0 > row - 0.01 && s.row256 / 256.0 < row + 0.01);
        const double t0 = t;
        double p0 = t, slept = 0;
        stolen = 0;
        uint32_t r = 0, passes = 0, changes = 0, m0, m1, step = 1 + seed % 11 / 10;
        while (t - t0 < 8e6) {
            poll(&m0, &m1);
            if (!nd_ready(&s, r, r + BAND, m0)) { const double z = t; t = (ms() + 1) * 1000.0 + 20; spend(2); slept += t - z; continue; }
            s.fresh = 0;
            const double ta = t;
            spend(cost * 0.3);
            const double tb = t;
            poll(&m0, &m1);
            if (!nd_intact(&s, r, m1)) { s.redo++; continue; }
            /* the true frame in these rows when the copy began was still there when it ended, and was not used before */
            const uint32_t k = (uint32_t)((ta - vd0 - 700 - (r + BAND) * row) / per);
            if (tb > vd0 + (k + 1.0) * per + 700 + r * row) { printf("seed %u: torn at row %u, pass %u\n", seed, r, passes); return 1; }
            if (n[r / BAND] && k <= last[r / BAND]) { printf("seed %u: frame %u twice at row %u\n", seed, k, r); return 1; }
            if (r && k != last[r / BAND - 1]) changes++;
            last[r / BAND] = k; n[r / BAND]++;
            spend(cost * 0.7);
            r += BAND;
            if (r == ROWS) {
                r = 0; passes++;
                nd_next(&s, step, (uint32_t)((t - p0 - slept) / 1000));
                p0 = t; slept = 0;
            }
        }
        for (uint32_t i = 0; i < ROWS / BAND; i++) assert(n[i] == passes + (i * BAND < r));
        const double pass = cost * (ROWS / BAND), every = per * step, could = (8e6 - stolen) / (every * (1 + (int)(pass / every)));
        if (passes < (steal == 0.0 ? 0.8 : 0.5) * could - 3 || (steal == 0.0 && pass < per + 35e3 && s.splits)) {
            printf("seed %u: %u passes of %.0f, %u splits\n", seed, passes, could, s.splits); return 1;
        }
        if (changes > s.splits) { printf("seed %u: %u frame changes inside passes, %u counted\n", seed, changes, s.splits); return 1; }
        if (s.rst > (miss_f == 40)) { printf("seed %u: %u counter restarts\n", seed, s.rst); return 1; }
        if (!steal && vd == 6348 && step == 1 && miss_f != 40 && seed < 45)
            printf("      a pass of %3.0f ms at 15 frames/s: %4.1f passes/s, %u frame changes in %u passes\n", pass_ms[seed % 7], passes / 8.0, s.splits, passes);
    }
    return 0;
}
"""


def timing(td: Path) -> None:
    src, exe = td / "sim.c", td / "sim"
    src.write_text(SIM)
    # the ARM kernels are unused here, so their instructions never reach the host's assembler
    subprocess.run(["clang", "-O1", "-Wall", "-Wno-unused-function", "-fsanitize=undefined", "-fno-sanitize-recover", f"-I{ROOT / 'mods/assets/kphb'}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout, end="")
    assert r.returncode == 0, r.stdout[-500:] + r.stderr[-1500:]
    print("  ok  no torn band, none twice, equal counts: 1050 simulated exposures of 8 s")


def main():
    if not shutil.which("clang") or not shutil.which("ld.lld"):
        print("skip: needs clang and ld.lld")
        return
    with tempfile.TemporaryDirectory(prefix="kp-livend-") as td:
        arithmetic(Arm(Path(td)))
        timing(Path(td))
    print("livend ok")


if __name__ == "__main__":
    main()
