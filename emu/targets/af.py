"""Contrast-AF (live view / movie) parameters and the phase-AF point map (fw 1.31). Findings: docs/af.md.

    kpemu.py af [--check] [--patch]

Runs the firmware's own functions on fake objects:
- ContrastAfService search-speed calculation 0x405ca3b0 for every mode flag, aperture and frame rate;
- ContrastAfLensInfo per-lens speed getters (tables 0x40aaa6f4 and 0x40aaa73c) for each lens in the tables;
- Wobbling per-lens amplitude lookup 0x4091e35c (tables 0x40aaa90c / 0x40aaa94c);
- the phase-AF point tables used by FocusPositionCalculator and CameraInformation (33 entries).

--check asserts the values quoted in docs/af.md. --patch applies the patch proposals from
docs/af.md with emu.patch() and prints before -> after.
"""
import argparse
import struct

from emu.armenc import AL, EQ, movw
from emu.core import Emu

# ContrastAfService (this = the service object; the lens parameter block is embedded at +0x3f00)
CALC_SPEED = 0x405CA3B0         # (this, av, frameRate as float bits) -> search speed in pulses/s
F_LENSINFO = 0x6C               # ContrastAfLensInfo *
F_STEP = 0x3F02                 # u16 step per frame in pulses (output, cached)
F_MAX, F_MIN, F_MOVIE_MAX, F_MOVIE_MIN = 0x3F10, 0x3F12, 0x3F14, 0x3F16  # u16 pulses/s
F_MOVIE = 0x3EDC                # 1 while GetDisplayState() is 0x1a or 0x27 (movie)
F_RECALC = 0xC00E               # 1 = recompute the step, 0 = reuse F_STEP
F_QUICK = 0x1311A               # "ElegantQuickSearch" in the tag dump
F_BFC7 = 0xBFC7                 # set by 0x405cc2e4; lifts the 7000 pulses/s cap of body-driven lenses
F_BF93, F_C011, F_C013, F_BFA7, F_BF7E, F_BF74 = 0xBF93, 0xC011, 0xC013, 0xBFA7, 0xBF7E, 0xBF74
F_OVERRIDE = 0x15D68            # CAF_SetSearchParam / CAF_SearchTest debug override, 0 = off

# ContrastAfLensInfo (this = lens info object; lens type and number are cached in it)
LI_K = 0x406C91A0               # (this, 1) -> K value, pulses per mm of image-plane travel
LI_IS_PULSE_LENS = 0x406C8594   # LensInformation(3) & 1: lens with its own AF motor driven by pulse commands (inferred)
LI_HALF_K = 0x406C9C9C
LI_FLAGS = 0x406C87F8           # bit 1: speed limits come from the lens ROM instead of the tables
LI_ROM_MAX, LI_ROM_MIN = 0x406C9E60, 0x406C9F40
LI_MAX_SPEED, LI_MIN_SPEED = 0x406C9EC8, 0x406C9FA8          # table 0x40aaa6f4 -> pulses/s
LI_MOVIE_MAX, LI_MOVIE_MIN = 0x406CA020, 0x406CA074          # table 0x40aaa73c -> pulses/s
LI_TYPE_CACHE, LI_NUM_CACHE = (0xDC, 0x8C), (0xDD, 0x8E)     # (valid byte, u16 value)
SPEED_TABLE, SPEED_ROWS = 0x40AAA6F4, 9     # {u16 type, u16 number, u16 min period us, u16 max period us}
MOVIE_TABLE, MOVIE_ROWS = 0x40AAA73C, 5     # same layout, movie mode
MOVIE_DEFAULTS = (0x406CA02C, 0x406CA0D4)  # movw r5, #1250: movie period for lenses that are not in MOVIE_TABLE
BODY_DRIVE_CAP = 0x405CA6E8     # movweq r6, #7000: still search-speed cap of body-driven lenses

# Wobbling (movie AF-C)
WOB_SET_BACKLASH = 0x4091E35C   # (this, backlash, x): per-lens amplitude -> this[0xd6]
WOB_LENS_TABLE, WOB_FOCAL_TABLE, WOB_ROWS = 0x40AAA90C, 0x40AAA94C, 8
WOB_F_FOCAL, WOB_F_AMPL = 0xF8, 0xD6
WOB_CALC_STEPS = 0x4091DE10     # (this): wobble steps this[0xd0], [0xd2], [0xd4] in pulses, from F and K
WOB_STEP_LITERAL = 0x4091E7B0   # float 1275.0: step [0xd2] = F x K x 1275 / 100000 pulses; only 0x4091df74 loads it
WOB_F_FNUMBER, WOB_F_K, WOB_F_STEPS = 0xF0, 0xFC, 0xD0
GET_SERVICE_A, COPY_LENS_INFO = 0x4073C05C, 0x4072A2B4
LENS_IS_INFO, LENS_GET_INFO = 0x4072A52C, 0x4072A470

# Phase-AF point tables (playback and makernote side; the AF itself runs in the CC image)
PAF_DEFINE_TO_INDEX = 0x40991EF0   # FocusPositionCalculator::ConvertPhaseAfPointDefineToIndex(this, define)
PAF_BITS_TO_INDEX = 0x40991DD4     # ...::ConvertPhaseAfPointBitPatternToIndex(this, ?, lo, hi)
PAF_INDEX_TO_AREA = 0x40737438     # CameraInformation::PhaseAfPointToAfSettingArea(this, index)
PAF_DEFINES, PAF_BITS, PAF_POINTS = 0x40D8FC50, 0x40D8FCD8, 33

LENSES = {  # names from the public lens-ID lists, not from the firmware
    (4, 226): "DA* 55/1.4 SDM", (4, 227): "DA* 60-250/4 SDM", (4, 232): "DA 17-70/4 SDM",
    (4, 234): "DA* 300/4 SDM", (4, 235): "DA* 200/2.8 SDM", (4, 241): "DA* 50-135/2.8 SDM",
    (4, 242): "DA* 16-50/2.8 SDM", (8, 210): "DA* 70-200/2.8 DC", (8, 215): "DA 18-135 DC",
    (8, 209): "DA 16-85 DC", (8, 61): "D FA 28-105 DC", (8, 199): "DA 18-50 DC RE", (8, 198): "DA 18-50 DC RE",
}
BODY_DRIVE_CAP_PATCH = 9000
MOVIE_PERIOD_PATCH = 800        # us per pulse (1250 pulses/s) instead of 1250 us (800 pulses/s)
WOB_STEP_PATCH = 956.0          # x0.75


def f32(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def u16(emu, addr):
    return struct.unpack("<H", emu.read(addr, 2))[0]


def w16(emu, addr, v):
    emu.write(addr, struct.pack("<H", v))


def w8(emu, addr, v):
    emu.write(addr, bytes([v]))


def lens_info(emu, lens_type=0, number=0):
    info = emu.alloc(0x100)
    for (valid, value), v in ((LI_TYPE_CACHE, lens_type), (LI_NUM_CACHE, number)):
        w8(emu, info + valid, 1)
        w16(emu, info + value, v)
    return info


def search_speed(emu, av, fps, k=1000, pulse_lens=1, limits=(60000, 1, 60000, 1), override=0, **flags):
    """One call of the search-speed function; returns (speed pulses/s, step pulses/frame)."""
    emu.stub(LI_K, ret=k)
    emu.stub(LI_IS_PULSE_LENS, ret=pulse_lens)
    emu.stub(LI_HALF_K, ret=0)
    this = emu.alloc(0x16000)
    emu.w32(this + F_LENSINFO, lens_info(emu))
    w8(emu, this + F_RECALC, 1)
    for off, v in zip((F_MAX, F_MIN, F_MOVIE_MAX, F_MOVIE_MIN), limits):
        w16(emu, this + off, v)
    for name, v in flags.items():
        w8(emu, this + globals()["F_" + name.upper()], v)
    emu.w32(this + F_OVERRIDE, override)
    speed = emu.call(CALC_SPEED, this, av, f32(fps))
    return speed, u16(emu, this + F_STEP)


def lens_speeds(emu):
    """Per-lens limits in pulses/s, through the firmware's getters: {(type, number): (max, min, movie max, movie min)}."""
    for fn in (LI_FLAGS, LI_ROM_MAX, LI_ROM_MIN):
        emu.stub(fn, ret=0)
    ids = []
    for table, rows in ((SPEED_TABLE, SPEED_ROWS), (MOVIE_TABLE, MOVIE_ROWS)):
        ids += [struct.unpack("<HH", emu.read(table + 8 * i, 4)) for i in range(rows)]
    out = {}
    for lens in dict.fromkeys(ids + [(8, 999)]):  # 999: a lens that is in no table
        info = lens_info(emu, *lens)
        out[lens] = tuple(emu.call(fn, info) for fn in (LI_MAX_SPEED, LI_MIN_SPEED, LI_MOVIE_MAX, LI_MOVIE_MIN))
    return out


def wobble_amplitudes(emu):
    """Wobbling amplitude this[0xd6] in pulses at the short and long end of each lens in the table."""
    number = [0]
    emu.stub(GET_SERVICE_A, ret=emu.alloc(16))
    emu.stub(COPY_LENS_INFO)
    emu.stub(LENS_IS_INFO, ret=1)
    emu.stub(LENS_GET_INFO, fn=lambda e: number[0] if e.arg(1) == 0xF else 0)
    out = {}
    for i in range(WOB_ROWS):
        lens = struct.unpack("<HH", emu.read(WOB_LENS_TABLE + 8 * i, 4))
        focal = struct.unpack("<HH", emu.read(WOB_FOCAL_TABLE + 4 * i, 4))
        number[0] = lens[1]
        ampl = []
        for f in focal:
            wob = emu.alloc(0x1100)
            emu.w32(wob + WOB_F_FOCAL, f)
            emu.call(WOB_SET_BACKLASH, wob, 0, 0)
            ampl.append(u16(emu, wob + WOB_F_AMPL))
        out[lens] = (focal, tuple(ampl))
    return out


def wobble_steps(emu, fnumber, k):
    """Wobble steps (this[0xd0], [0xd2], [0xd4]) in pulses for an aperture and a K value; needs the stubs of wobble_amplitudes."""
    wob = emu.alloc(0x1100)
    samples = emu.alloc(8, struct.pack("<II", 1000, 1000))  # one AF-value sample; the result does not depend on it
    for off, v in ((0x18C, samples), (0x190, samples), (0xE8, 1), (0x10C, 33333), (WOB_F_FNUMBER, f32(fnumber)),
                   (0x184, 6), (0x118, 33333)):
        emu.w32(wob + off, v)
    w8(emu, wob + 0xC6, 1)
    w16(emu, wob + WOB_F_K, k)
    w16(emu, wob + 0xCE, 800)
    emu.call(WOB_CALC_STEPS, wob)
    return struct.unpack("<3H", emu.read(wob + WOB_F_STEPS, 6))


def phase_points(emu):
    """[(index, define, bit mask)] with the define and mask checked through the firmware's converters."""
    points = []
    for i in range(PAF_POINTS):
        define = emu.r32(PAF_DEFINES + 4 * i)
        lo, hi = struct.unpack("<II", emu.read(PAF_BITS + 8 * i, 8))
        assert emu.call(PAF_DEFINE_TO_INDEX, 0, define) == i
        assert emu.call(PAF_BITS_TO_INDEX, 0, 0, lo, hi) == i
        points.append((i, define, hi << 32 | lo, emu.call(PAF_INDEX_TO_AREA, 0, i)))
    return points


def apply_patch(emu):
    for i in range(MOVIE_ROWS):  # movie speed cap of the listed DC lenses
        w = MOVIE_TABLE + 8 * i + 4
        if u16(emu, w) > MOVIE_PERIOD_PATCH:
            emu.patch(w, struct.pack("<H", MOVIE_PERIOD_PATCH))
    for addr in MOVIE_DEFAULTS:
        assert emu.read(addr, 4) == movw(5, 1250, AL), hex(addr)
        emu.patch(addr, movw(5, MOVIE_PERIOD_PATCH, AL))
    assert emu.read(BODY_DRIVE_CAP, 4) == movw(6, 7000, EQ)
    emu.patch(BODY_DRIVE_CAP, movw(6, BODY_DRIVE_CAP_PATCH, EQ))
    assert emu.r32(WOB_STEP_LITERAL) == f32(1275.0)
    emu.patch(WOB_STEP_LITERAL, struct.pack("<f", WOB_STEP_PATCH))


AV = (16, 32, 48, 64, 80)   # 1/16 EV: F = 2 ** (av / 32) -> f/1.4, 2, 2.8, 4, 5.6
MODES = (  # label, flags
    ("still, coarse", {}),
    ("still, quick search", dict(quick=1)),
    ("still, bfc7", dict(bfc7=1)),
    ("movie", dict(movie=1)),
    ("movie, quick search", dict(movie=1, quick=1)),
    ("movie, c013=3", dict(movie=1, c011=1, c013=3)),
    ("movie, c013=4", dict(movie=1, c011=1, c013=4)),
)


def speed_table(emu, **kw):
    return {(label, av, fps): search_speed(emu, av, fps, **kw, **flags)
            for label, flags in MODES for av in AV for fps in (30.0, 60.0)}


def print_speed(table, title):
    print(f"\n{title}\n{'mode':22s}" + "".join(f"  f/{2 ** (av / 32):<4.1f} 30/60fps" for av in AV))
    for label, _ in MODES:
        cells = []
        for av in AV:
            (s30, step), (s60, _) = table[label, av, 30.0], table[label, av, 60.0]
            cells.append(f"{step:4d}p {s30:5d}/{s60:<5d}")
        print(f"{label:22s}" + " ".join(cells))


def main(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py af", description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="assert the values quoted in docs/af.md")
    ap.add_argument("--patch", action="store_true", help="apply the docs/af.md patch proposals and print before -> after")
    opts = ap.parse_args(argv)
    emu = Emu()

    free = speed_table(emu)
    print_speed(free, "Search step (pulses/frame) and speed (pulses/s), K = 1000 pulses/mm, no lens limits")
    capped = speed_table(emu, limits=(6944, 250, 800, 503))
    print_speed(capped, "Same with the DA 18-135 DC limits (6944/250, movie 800/503)")
    print("\ndebug override (CAF_SetSearchParam 1234):", search_speed(emu, 48, 30.0, override=1234)[0])
    def body_driven():
        return {label: search_speed(emu, 48, 30.0, pulse_lens=0, limits=(15000, 600, 4500, 600), **flags)[0] for label, flags in MODES}
    body = body_driven()
    print("body-driven lens (no pulse motor), limits 15000/600 and movie 4500/600, f/2.8 30 fps:", body)

    speeds = lens_speeds(emu)
    print("\nPer-lens speed limits, pulses/s (max, min, movie max, movie min)")
    movie_ids = {struct.unpack("<HH", emu.read(MOVIE_TABLE + 8 * i, 4)) for i in range(MOVIE_ROWS)}
    for lens, v in speeds.items():  # the movie-min getter has no default: outside its table it returns a leftover register
        shown = v if lens in movie_ids else v[:3] + ("-",)
        print(f"  {lens[0]} {lens[1]:<3d} {LENSES.get(lens, 'not in any table'):22s} {shown}")

    wob = wobble_amplitudes(emu)
    print("\nWobbling amplitude, pulses, at (short, long) focal length x100")
    for lens, (focal, ampl) in wob.items():
        print(f"  {lens[0]} {lens[1]:<3d} {LENSES.get(lens, '?'):22s} {focal} -> {ampl}")

    steps = {(f, k): wobble_steps(emu, f, k) for f in (2.8, 5.6) for k in (300, 1000)}
    print("\nWobble steps [0xd0], [0xd2], [0xd4] in pulses: " + ", ".join(f"f/{f} K={k}: {v}" for (f, k), v in steps.items()))

    points = phase_points(emu)
    print(f"\nPhase-AF point table: {len(points)} entries (index: define, bit, setting area)")
    print("  " + "  ".join(f"{i}:{d:#x},b{m.bit_length() - 1},{a:#x}" for i, d, m, a in points))

    if opts.check:
        # step = K x 0.06 mm x F x m with m = 4.8 (coarse), 1.2 (quick, c013=4), 2.4 (c013=3)
        for label, m in (("still, coarse", 4.8), ("still, quick search", 1.2), ("movie", 4.8), ("movie, c013=3", 2.4), ("movie, c013=4", 1.2)):
            for av in AV:
                assert abs(free[label, av, 30.0][1] - 1000 * 0.06 * 2 ** (av / 32) * m) <= 1, (label, av)
        assert free["still, coarse", 48, 30.0] == (24420, 814) and free["still, coarse", 48, 60.0][0] == 48840  # step x fps
        assert free["movie", 48, 60.0][0] == 24420  # movie: step x 30 whatever the frame rate
        assert capped["movie", 48, 30.0][0] == 800 and capped["still, coarse", 48, 30.0][0] == 6944
        assert speeds[8, 215] == (6944, 250, 800, 503) and speeds[8, 999][2] == 800
        assert speeds[4, 242][:2] == (6944, 3003) and speeds[8, 61][2:] == (500, 333)
        assert search_speed(emu, 48, 30.0, override=1234)[0] == 1234
        assert body["still, coarse"] == 7000 and body["still, bfc7"] == 15000 and body["movie"] == 4500
        assert wob[4, 232][1] == (22, 64) and wob[8, 215][1] == (93, 93)
        assert steps[2.8, 1000] == (36, 36, 36) and steps[5.6, 1000] == (71, 71, 71)  # 0.01275 x F x K
        print("\ncheck: ok")

    if opts.patch:
        apply_patch(emu)
        after = lens_speeds(emu)
        print(f"\nPatch: movie period {MOVIE_PERIOD_PATCH} us, wobble step literal {WOB_STEP_PATCH}")
        for lens in speeds:
            if speeds[lens] != after[lens]:
                print(f"  {lens[0]} {lens[1]:<3d} {LENSES.get(lens, 'not in any table'):22s} movie max {speeds[lens][2]} -> {after[lens][2]}")
        before = capped["movie", 48, 30.0][0]
        now = search_speed(emu, 48, 30.0, limits=after[8, 215], movie=1)[0]
        print(f"  DA 18-135 DC movie search speed at f/2.8: {before} -> {now} pulses/s")
        assert now == after[8, 215][2] == 1250 and after[8, 999][2] == 1250
        print(f"  body-driven lens, still coarse: {body['still, coarse']} -> {body_driven()['still, coarse']} pulses/s")
        assert body_driven()["still, coarse"] == BODY_DRIVE_CAP_PATCH
        new_steps = {key: wobble_steps(emu, *key) for key in steps}
        print("  wobble steps: " + ", ".join(f"f/{f} K={k}: {steps[f, k]} -> {new_steps[f, k]}" for f, k in steps))
        assert new_steps[2.8, 1000] == (27, 27, 27)
    return 0
