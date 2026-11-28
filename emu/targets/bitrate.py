"""Movie H.264 bitrate table and recording limits (fw 1.31). Findings: docs/bitrate.md.

    kpemu.py bitrate [--check] [--debug-flag] [--patch FACTOR]

Runs the firmware's own functions on fake objects:
- H264BitRateTranslator::GetTargetBitRate / GetMaxBitRate(this, quality, size, fps) for every
  quality 0..3, size 1..3 and frame rate, in kbit/s;
- the MovieService getters that give `size`, `quality` and the fps enum their meaning;
- the recording-limit code: bytes per GOP, the 4 GB file cap and the 25-minute cap;
- MovieService::BootH264Codec -> H264CodecService::StartH264Encode -> codec driver, to show
  which values reach the encoder's parameter block.

--patch FACTOR applies the patch from docs/bitrate.md to the loaded code with emu.patch()
(base bitrates x FACTOR, 25-minute literal lifted) and prints before -> after.
"""
import argparse
import struct

from emu.armenc import AL, EQ, movw
from emu.core import Emu

GET_TARGET = 0x409AA9FC         # H264BitRateTranslator::GetTargetBitRate(this, quality, size, fps)
GET_MAX = 0x409AAAD0            # H264BitRateTranslator::GetMaxBitRate, same arguments
GET_DEBUG_SERVICE = 0x403EE184  # returns a package; [+4] is the debug object
DEBUG_FLAG = 0x405E7054         # DebugService flag read by both bitrate functions

# MovieService (names from assert strings; several are misleading, the comment says what it does)
MS_FPS_OF_ENUM = 0x408E631C     # "GetFrameCount"(this, fpsEnum) -> 24/25/30/50/60
MS_ENUM_OF_FPS = 0x408E7280     # "GetFrameRate"(this, fps) -> fpsEnum
MS_GOP = 0x408E71D8             # GetGopSize(this, fpsEnum)
MS_DURATION = 0x408E722C        # GetDuration(this, fpsEnum) -> 1001 (NTSC rates) or 1000
MS_TIMESCALE = 0x408E76B8       # GetTimeScale(this, fpsEnum)
MS_INTERLACED = 0x408E71A4      # (this, size, fpsEnum) -> 1 for 1080 at 50/60 (field-coded)
MS_COPY_RECT = 0x408E7434       # SetupCopyRectConfig(this): maps this[0x2570] to the codec size index
MS_GOP_BYTES = 0x408E75E4       # (this, size, quality, fps*100, [sp]=interlaced) -> worst-case bytes per GOP
MS_RECORDABLE = 0x408E72E8      # (this, &gops64, gopBytes, fps*100, [sp]=fileCap, [sp+4]=size) -> seconds
MS_TIME_CHECK = 0x408E8D9C      # per-GOP check while recording; sets this[0x24f4] bit 2 = stop
MS_BOOT_CODEC = 0x408E6420      # BootH264Codec(this): reads this[0x2570], [0x2571], [0x4d0]
MAX_FILE_SIZE = 0x408E2F94      # returns 0xFF7FFFFF (4 GiB - 8 MiB), no arguments
GET_MOVIE_RES = 0x4050766C      # ImageResolutionTranslator::GetMovieResolution(this, setting, &w, &h, [sp]=crop1080)
MAP_SIZE_V = 0x408E4A2C         # H264CodecService::GetMapSizeV(this, codecIdx, 0)
START_ENCODE = 0x408E3C8C       # H264CodecService::StartH264Encode(this, ?, params)
CODEC_REGS_PTR = 0x41012AA0     # pointer to the codec parameter block (16-bit big-endian fields)

# MovieService fields
F_SIZE, F_QUALITY, F_FPS = 0x2570, 0x2571, 0x4D0
F_INTERLACED, F_GOP_PERIOD, F_GOPS_DONE, F_STOP = 0x25D5, 0x4E0, 0x4E4, 0x24F4

QUALITY = {0: "★★★", 1: "★★", 2: "★", 3: "q3"}  # inferred, see docs/bitrate.md
SIZE = {1: "1080", 2: "720", 3: "480"}
FPS = (24, 25, 30, 50, 60)       # fps enum 0..4
TIME_UNIT = 100_000              # the recording-time code counts in 10 us

# Patch sites (docs/bitrate.md, section "Patch")
BASE_MOVW = {0x409AAA2C: (21000, AL), 0x409AAA18: (14000, EQ), 0x409AAA24: (8000, EQ)}  # movw<cond> r4, #base (q0/3, q1, q2)
TIME_LIMIT_LITERALS = (0x408E7524, 0x408E910C)  # 150_000_000 = 1500 s in 10 us units
TIME_LIMIT = 150_000_000
TIME_LIMIT_PATCHED = 0x7FFFFFFF  # ~5.96 h (0xFFFFFFFF wraps 32-bit unsigned in FUN_408e72e8 add r0, r0, r1, lsr #1)
U16 = 0xFFFF                     # every layer below GetMaxBitRate stores the rate in 16 bits


def apply_patch(emu, factor):
    for addr, (base, cond) in BASE_MOVW.items():
        new = round(base * factor)
        if new > U16:
            raise SystemExit(f"factor {factor}: base {new} does not fit movw")
        assert emu.read(addr, 4) == movw(4, base, cond), hex(addr)
        emu.patch(addr, movw(4, new, cond))
    for addr in TIME_LIMIT_LITERALS:
        assert emu.r32(addr) == TIME_LIMIT, hex(addr)
        emu.patch(addr, struct.pack("<I", TIME_LIMIT_PATCHED))


def make_emu(debug_flag=False, factor=None, emu=None):
    """Emulator with the DebugService stubs the bitrate functions need; `emu` reuses an existing one."""
    emu = emu or Emu()
    pkg = emu.alloc(16)
    emu.w32(pkg + 4, emu.alloc(16))  # non-NULL debug object, so the assert stays quiet
    emu.stub(GET_DEBUG_SERVICE, ret=pkg)
    emu.stub(DEBUG_FLAG, ret=int(debug_flag))
    if factor:
        apply_patch(emu, factor)
    return emu


def u8(emu, obj, off, v):
    emu.write(obj + off, bytes([v]))


def labels(emu):
    """What size, quality and the fps enum mean, from the firmware's own getters."""
    ms = emu.alloc(0x3000)
    codec = emu.alloc(0x40)
    emu.w32(ms + 0x48, codec)  # H264CodecService; the size getters only pass [+0x10] through
    sizes = {}
    for size in SIZE:
        u8(emu, ms, F_SIZE, size)
        emu.call(MS_COPY_RECT, ms)
        width = struct.unpack_from("<H", emu.read(ms + 0x11C + 8, 2))[0]
        idx = {1920: 0, 1280: 1, 640: 2}[width]
        sizes[size] = (width, emu.call(MAP_SIZE_V, codec, idx, 0))
    wh = emu.alloc(4)
    settings = {}
    for setting in (0, 1, 2, 3):
        emu.call(GET_MOVIE_RES, 0, setting, wh, wh + 2, 1)
        settings[setting] = struct.unpack("<HH", emu.read(wh, 4))
    fps = {}
    for e in range(5):
        f = emu.call(MS_FPS_OF_ENUM, ms, e)
        assert emu.call(MS_ENUM_OF_FPS, ms, f) == e
        fps[e] = dict(fps=f, gop=emu.call(MS_GOP, ms, e), dur=emu.call(MS_DURATION, ms, e),
                      scale=emu.call(MS_TIMESCALE, ms, e),
                      interlaced={s: emu.call(MS_INTERLACED, ms, s, e) for s in SIZE})
    return dict(sizes=sizes, settings=settings, fps=fps)


def mode_name(size, e, fps):
    scan = "i" if fps[e]["interlaced"][size] else "p"
    return f"{SIZE[size]}{scan}{fps[e]['fps']}"


def rates(emu):
    """{(quality, size, fps): (target, max)} straight from H264BitRateTranslator."""
    this = emu.alloc(4)
    return {(q, s, f): (emu.call(GET_TARGET, this, q, s, f), emu.call(GET_MAX, this, q, s, f))
            for q in QUALITY for s in SIZE for f in FPS}


def limits(emu, fps):
    """{(quality, size, fpsEnum): (bytesPerGop, recordableSeconds, stopsAt25min)} on an unlimited card."""
    ms = emu.alloc(0x3000)
    count = emu.alloc(8)
    out = {}
    for q in QUALITY:
        for s in SIZE:
            for e, info in fps.items():
                inter = info["interlaced"][s]
                gop = info["gop"] * (2 if inter else 1)
                # what SetupMovieMain stores in this[0x4e0]: GOP length in 10 us
                period = (info["dur"] * gop * 100 + info["fps"] // 2) // info["fps"]
                emu.w32(ms + F_GOP_PERIOD, period)
                gop_bytes = emu.call(MS_GOP_BYTES, ms, s, q, info["fps"] * 100, inter)
                emu.write(count, struct.pack("<Q", 1 << 40))  # free space in GOPs: never the limit
                secs = emu.call(MS_RECORDABLE, ms, count, gop_bytes, info["fps"] * 100, 1, s)
                # the runtime check, one GOP past 25:00
                u8(emu, ms, F_FPS, e)
                u8(emu, ms, F_INTERLACED, inter)
                emu.w32(ms + F_GOPS_DONE, TIME_LIMIT // period + 1)
                emu.w32(ms + F_STOP, 0)
                emu.call(MS_TIME_CHECK, ms, 0, 1, 0, 1)
                out[q, s, e] = (gop_bytes, secs, bool(emu.r32(ms + F_STOP) & 4))
    return out


def encoder_block(emu, quality, size, e):
    """Run BootH264Codec and the real StartH264Encode/driver; return (max, target) as the codec sees them."""
    regs = emu.alloc(0x3000)
    emu.w32(CODEC_REGS_PTR, regs)
    # RTOS waits, interrupts, the first codec boot and VRAM sizes are not part of the bitrate path
    for addr in (0x407410EC, 0x40741154, 0x408E3B28, 0x408E3850, 0x408E4D04, 0x408E4D94,
                 0x40707EF4, 0x403A2F40, 0x406FC9A8, 0x403A293C, 0x403A350C, 0x403A2E04,
                 0x403C3BF4, 0x403A2FAC, 0x403A360C):
        emu.stub(addr)
    codec = emu.alloc(0x40)
    for off in (0x10, 0x14):
        emu.w32(codec + off, emu.alloc(0x100))
    ms = emu.alloc(0x3000)
    emu.w32(ms + 0x44, emu.alloc(0x200))
    emu.w32(ms + 0x48, codec)
    u8(emu, ms, F_SIZE, size)
    u8(emu, ms, F_QUALITY, quality)
    u8(emu, ms, F_FPS, e)
    emu.call(MS_BOOT_CODEC, ms)
    return struct.unpack(">HH", emu.read(regs + 0x2006, 4))  # big-endian u16: max, target


def measure(emu):
    lab = labels(emu)
    return dict(labels=lab, rates=rates(emu), limits=limits(emu, lab["fps"]),
                encoder=encoder_block(emu, 0, 1, 2), max_file=emu.call(MAX_FILE_SIZE))


def mmss(s):
    return f"{s // 60}:{s % 60:02d}"


def report(before, after=None):
    lab = before["labels"]
    fps = lab["fps"]
    print("size code (this[0x2570]) -> encoded frame:",
          ", ".join(f"{s}={w}x{h}" for s, (w, h) in lab["sizes"].items()))
    print("GetMovieResolution setting -> output frame:",
          ", ".join(f"{k}={w}x{h}" for k, (w, h) in lab["settings"].items()))
    print("fps enum (this[0x4d0]) -> fps/GOP/duration:",
          ", ".join(f"{e}={i['fps']}/{i['gop']}/{i['dur']}" for e, i in fps.items()))
    print(f"max file size {before['max_file']:#x}; units kbit/s; quality = this[0x2571]: "
          + ", ".join(f"{q}={n}" for q, n in QUALITY.items()))
    runs = [before] + ([after] if after else [])

    def cell(fn, width):  # "before" or "before -> after"
        return " -> ".join(f"{fn(r):>{width}}" for r in runs)

    print("\nrec. limit = longest clip on an unlimited card; cap = which limit ends it")
    print(f"{'mode':10} {'quality':7} " + " ".join(cell(lambda r: h, w) + " " * (h == "max") for h, w in (
        ("target", 6), ("max", 6), ("MB/GOP", 6), ("rec.limit", 9), ("cap", 5))))
    for q, s, f in before["rates"]:
        e = FPS.index(f)
        key = q, s, e
        print(f"{mode_name(s, e, fps):10} {QUALITY[q]:7} "
              + cell(lambda r: r["rates"][q, s, f][0], 6) + " "
              + cell(lambda r: r["rates"][q, s, f][1], 6)
              + ("!" if after and after["rates"][q, s, f][1] > U16 else " ")
              + cell(lambda r: f"{r['limits'][key][0] / 1e6:.2f}", 6) + " "
              + cell(lambda r: mmss(r["limits"][key][1]), 9) + " "
              + cell(lambda r: "25min" if r["limits"][key][1] >= TIME_LIMIT // TIME_UNIT else "4GB", 5))
    print("\nencoder block, 1080p30 ★★★ (BootH264Codec -> driver, big-endian u16 at +0x2006/+0x2008): "
          + cell(lambda r: f"max {r['encoder'][0]} target {r['encoder'][1]}", 0))


def check(res, debug_flag):
    r = res["rates"]
    if debug_flag:  # base 800, max = 2 x target
        assert r[0, 1, 30] == (800, 1600) and r[2, 3, 24] == (800 * 24 * 381 // 30000, 2 * 243), r
    else:
        assert r[0, 1, 30] == (21000, 23333) and r[1, 1, 30] == (14000, 18200), r
        assert r[2, 1, 30] == (8000, 16000) and r[3, 1, 30] == r[0, 1, 30], r
        for (q, s, f), (t, m) in r.items():  # the formula in docs/bitrate.md
            base = {0: 21000, 1: 14000, 2: 8000, 3: 21000}[q]
            want = {1: base * (f // 2 if f > 30 else f) // 30,
                    2: base * f * 571 // 30000 if f <= 30 else base * f // 60,
                    3: base * f * 381 // 30000}[s]
            assert t == want and m == {0: t * 10 // 9, 1: t * 13 // 10, 2: t * 2, 3: t * 10 // 9}[q], (q, s, f, t, m)
        assert res["encoder"] == (23333, 21000), res["encoder"]
        assert res["limits"][0, 1, 2][1] == 1081  # 1080p30 ★★★: the 4 GB cap ends the clip at 18:01
        assert res["limits"][2, 3, 0][1] == 1500                                       # 480p24 ★: 25:00
        assert all(stop for *_, stop in res["limits"].values())  # runtime check stops at 25:00 everywhere
    lab = res["labels"]
    assert lab["sizes"] == {1: (1920, 1088), 2: (1280, 720), 3: (640, 480)}, lab["sizes"]
    assert [i["fps"] for i in lab["fps"].values()] == list(FPS)
    assert [i["interlaced"][1] for i in lab["fps"].values()] == [0, 0, 0, 1, 1]
    assert res["max_file"] == 0xFF7FFFFF
    print("ok  bitrate table, labels, limits and encoder block match docs/bitrate.md")


def main(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py bitrate", description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="assert the known values")
    ap.add_argument("--debug-flag", action="store_true", help="DebugService flag set (base 800)")
    ap.add_argument("--patch", type=float, metavar="FACTOR",
                    help="scale base bitrates and lift the 25-minute limit, print before -> after")
    opts = ap.parse_args(argv)
    before = measure(make_emu(opts.debug_flag))
    after = measure(make_emu(opts.debug_flag, opts.patch)) if opts.patch else None
    report(before, after)
    if opts.check:
        check(before, opts.debug_flag)
        if after:
            f = opts.patch
            want = round(21000 * f)
            assert after["rates"][0, 1, 30][0] == want and after["encoder"] == (want * 10 // 9, want)
            assert after["limits"][2, 3, 0][1] > 1500 and not any(stop for *_, stop in after["limits"].values())
            print(f"ok  patch x{f}: 1080p30 ★★★ target {want}, encoder sees it, 25-minute cap gone")
    if after and any(m > U16 for _, m in after["rates"].values()):
        print("error: a max bitrate exceeds 65535 and would wrap in the 16-bit fields ('!' rows)")
        return 1
    return 0
