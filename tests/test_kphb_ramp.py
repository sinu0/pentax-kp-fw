"""mods/assets/kphb/kphb_ramp.h (the ramping rule of the in-camera time-lapse app) on the host, with the cases of the Rust
rule's own tests (studio/server/src/ramp.rs): sunset and sunrise, clouds, a lamp, steady light, limits. On top: the same
steps, frame for frame, as that rule written with floats. Skips without a C compiler."""
import ctypes
import math
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = shutil.which("clang") or shutil.which("cc")
HOLD, LIMIT, SLOWER, FASTER, ISO = range(5)
SRC = """#include "kphb_ramp.h"
static ramp_t r;
void init(uint32_t every, uint32_t us, uint32_t iso, int per) { ramp_init(&r, every, us, iso, per); }
int next(int tv, int sv, int light, int *iso) { return ramp_next(&r, tv, sv, light, iso); }
int trend(void) { return ramp_trend(&r); }
int light_ev10(void) { return (r.light - r.first) / 65536 * 10 / 8; }
int neighbour(int base, int code, int dir, int per) { return ramp_neighbour(base, code, dir, per); }
int tv_min(void) { return r.tv_min; }
int sv_max(void) { return r.sv_max; }
"""


def main():
    if not CC:
        print("skip: needs a C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="kphb-ramp-") as td:
        src, lib = Path(td) / "r.c", Path(td) / "r.so"
        src.write_text(SRC)
        subprocess.run([CC, "-O1", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
                        "-fsanitize-undefined-trap-on-error", f"-I{ROOT / 'mods/assets/kphb'}", str(src), "-o", str(lib)], check=True)
        c = ctypes.CDLL(str(lib))

    def near(base, code, direction, per=3):
        return c.neighbour(base, code, direction, per)

    def run(light, frames, start=(140, 32), shutter_s=4.0, iso_max=3200, every=10, per=3):
        """The exposures and steps of a camera under `light(i)` (EV from the start), checked against the float rule."""
        c.init(every, round(shutter_s * 1e6), iso_max, per)
        alpha, keep, fl, new = 1 - math.exp(-every / 60), None, 0.0, ctypes.c_int()
        (tv, sv), seen, steps = start, [], []
        for i in range(frames):
            seen.append((tv, sv))
            lv = 100 + math.floor(light(i) * 8 + 0.5)   # the meter counts in 1/8 EV
            s = c.next(tv, sv, lv << 16, ctypes.byref(new))
            if keep is None:
                keep, fl, want = tv - sv - lv, float(lv), 0
            else:
                fl += alpha * (lv - fl)
                dark = tv - sv - keep - fl
                want = 0 if abs(dark) <= 6 / per else math.copysign(1, dark)
                if abs(abs(dark) - 6 / per) < 1e-3:   # on the edge of the dead band both answers are right
                    want = None
            if want is not None:
                assert (s != HOLD) == (want != 0), f"frame {i}: step {s}, the float rule {want}"
                assert not want or s == LIMIT or (s == SLOWER or s == ISO and new.value > sv) == (want > 0), (i, s, want)
            if s in (SLOWER, FASTER):
                tv = near(68, tv, 1 if s == FASTER else -1, per)
            elif s == ISO:
                sv = new.value
            steps.append(s)
        return seen, steps

    def exposures(seen):
        return [t - s for t, s in seen]

    def moves(seen):
        e = exposures(seen)
        return [b - a for a, b in zip(e, e[1:])]

    # camera lists
    def walk(base, code, direction, per):
        out = []
        for _ in range(4):
            out.append(code := near(base, code, direction, per))
        return out
    assert walk(68, 124, -1, 3) == [121, 119, 116, 113] and walk(68, 124, -1, 2) == [120, 116, 112, 108]
    assert walk(32, 32, 1, 3) == [35, 37, 40, 43] and (near(68, 128, 1), near(68, 128, -1)) == (129, 127)

    # sunset and sunrise: 10 EV in 50 minutes
    def fall(i):
        return -min(i, 300) / 30
    seen, _ = run(fall, 340)
    assert all(-3 <= m <= 0 for m in moves(seen)), seen
    off = [(x - 108) / 8 - fall(i) for i, x in enumerate(exposures(seen))]
    assert min(off) >= -0.3 and max(off) <= 0.7, (min(off), max(off))
    assert seen[-1][1] == 32 and c.light_ev10() in (-100, -99, -98), (seen[-1], c.light_ev10())
    seen, _ = run(fall, 340, shutter_s=0.25)
    turn = next(i for i, s in enumerate(seen) if s[1] > 32)
    assert all(s[1] == 32 for s in seen[:turn]) and all(s[0] == 84 for s in seen[turn:]), seen
    seen, _ = run(lambda i: -fall(i), 340, start=seen[-1], shutter_s=0.25)
    turn = next(i for i, s in enumerate(seen) if s[0] > 84)
    assert all(0 <= m <= 3 for m in moves(seen)) and seen[turn][1] == 32 and seen[-1][0] >= 137, seen

    # passing clouds: a short one changes nothing, a long one goes down once and back once
    assert set(run(lambda i: -0.7 if i in (10, 11) else 0, 60)[1]) == {HOLD}
    seen, _ = run(lambda i: -2.0 if 10 <= i < 40 else 0, 120)
    signs = [m > 0 for m in moves(seen) if m]
    e = exposures(seen)
    assert signs == sorted(signs) and set(signs) == {False, True} and abs(e[0] - e[119]) <= 3 and e[0] - min(e) <= 18, e

    # a light switched on: no jump, no overshoot
    seen, _ = run(lambda i: 5.0 if i >= 5 else 0, 60, start=(52, 56))
    assert all(0 <= m <= 3 for m in moves(seen)) and abs(exposures(seen)[59] - exposures(seen)[0] - 40) <= 2, seen

    # steady light, +-1/8 EV of noise, also on the first reading
    x, noise = 7, []
    for _ in range(1000):
        x = (x * 1_664_525 + 1_013_904_223) & 0xFFFFFFFF
        noise.append((x >> 16) % 3 / 8 - 0.125)
    for first in (-0.125, 0, 0.125):
        assert set(run(lambda i: noise[i] if i else first, 1000, start=(124, 40))[1]) == {HOLD} and c.trend() == 0

    # limits: 1 s ISO 400, held there until the light is back above what they could expose for
    seen, steps = run(lambda i: -i / 10 if i < 100 else min(-10 + (i - 100) / 10, 0), 230, start=(76, 32), shutter_s=1, iso_max=400)
    assert (seen[99], steps[99]) == ((68, 48), LIMIT) and min(s[0] for s in seen) == 68 and max(s[1] for s in seen) == 48
    assert all(s == (68, 48) for s in seen[100:165]) and seen[229][1] == 32 and seen[229][0] >= 73, seen
    seen, steps = run(lambda i: i / 5, 60, start=(159, 32))
    assert (seen[59], steps[59]) == ((167, 32), LIMIT)                # 1/5000: the last 1/3 step below 1/6000
    assert run(lambda i: -i / 5, 100, start=(52, 32), shutter_s=15, iso_max=100)[0][99] == (36, 32)   # 15" is 16 s long

    # the limits as codes, for the names on the camera
    for secs, code in ((30, 28), (15, 36), (4, 52), (1, 68), (0.5, 76), (1 / 60, 116), (1 / 125, 124), (1 / 5000, 167)):
        c.init(10, round(secs * 1e6), 100, 3)
        assert near(68, c.tv_min() - 1, 1) == code, (secs, c.tv_min())
    for iso, code in ((100, 32), (125, 35), (640, 53), (3200, 72), (20000, 93), (819200, 136)):
        c.init(10, 1_000_000, iso, 3)
        assert near(32, c.sv_max() + 1, -1) == code, (iso, c.sv_max())

    # other intervals, up to an hour, and 1/2 EV steps against the float rule
    for every in (5, 60, 600, 3600):
        for per in (2, 3):
            seen, _ = run(lambda i: -4 + 4 * math.cos(i / 40), 500, every=every, per=per, start=(124, 32))
            assert all(abs(m) <= (4 if per == 2 else 3) for m in moves(seen)), (every, per)
    print("ok")


if __name__ == "__main__":
    main()
