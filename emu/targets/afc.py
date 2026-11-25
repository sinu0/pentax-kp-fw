"""Run phase-AF-C (CC image) helper functions in the level-1 emulator on fake globals.

    cd ~/Projekty/pentax-kp-fw && .venv/bin/python -I <this> [--patch]
"""
import struct

from emu.core import Emu  # noqa: E402

G_ALG = 0x402005B8      # AfOperationAlgorithm statics
G_MOV = 0x40205F54      # lens-travel block (+4 overlap flag, +3 skip, +0x19c previous copy)
G_TRK = 0x40205F15      # tracking counters
HOLD_TIME = 0x400850EC
HOLD_CAPS = 0x40085144
RANGE = 0x40085170
WINDOWS = 0x4008537C
STATIC_STATE = 0x4008B9E8
DYN_STATE = 0x4008B6CC
AFA_CLASS = 0x4005581C

PATCH = False  # set by main(argv)


def u16(e, a):
    return struct.unpack("<H", e.read(a, 2))[0]


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def new():
    e = Emu()
    if PATCH:
        e.patch(0x40085404, bytes.fromhex("0a5083e2"))           # add r5, r3, #10 (was #15)
        e.patch(0x40085114, bytes.fromhex("d0170003"))           # movweq r1, #2000 (was #1200)
        e.patch(0x40055824, bytes.fromhex("0a30a0e3"))           # AF.A: mov r3, #10 (was #13)
    e.write(G_ALG, bytes(0x100))
    e.write(G_MOV, bytes(0x340))
    e.write(G_TRK, bytes(0x40))
    e.ccom = e.alloc(0x100)
    e.acc = e.alloc(0x1000)
    e.lens = e.alloc(0x100)
    e.w32(G_ALG + 0x38, e.ccom)
    e.w32(G_ALG + 0x30, e.acc)
    e.w32(G_ALG + 0x4C, e.lens)
    e.w32(G_ALG + 0x54, e.alloc(0x40))
    return e


def hold_ms(level, overlap):
    e = new()
    e.write(e.ccom + 0x45, bytes([level]))
    e.write(G_MOV + 4, bytes([overlap]))
    e.call(HOLD_TIME)
    return u16(e, G_ALG + 0x20)


def windows(focal_mm, lens48, width, moving):
    e = new()
    e.stub(0x40066A04, ret=focal_mm * 8)       # AfLens: focal length x 8 (inferred unit)
    e.stub(0x40090AF4, ret=0)
    e.write(e.lens + 0x48, bytes([lens48]))
    e.write(e.acc + 0xD40, bytes([width]))
    e.write(G_MOV + 4, bytes([moving]))
    e.call(WINDOWS)
    return [u16(e, G_ALG + o) for o in (0x20, 0x22, 0x24, 0x26, 0x28, 0x2A, 0x2C)]


def states(defocus_now, defocus_prev, travel=0, width=12, moving=0, prev_dyn=0, high_contrast=0):
    """Static and dynamic state of block 0 for the given defocus pair (1/256 mm); windows of a 200 mm lens."""
    e = new()
    e.write(G_MOV + 4, bytes([moving]))
    e.write(e.acc + 0xD40, bytes([width]))
    e.stub(0x40090AF4, ret=0)
    e.stub(0x40066A04, ret=200 * 8)  # range +0x22 = 600
    e.call(WINDOWS)                  # the firmware fills +0x22..+0x2c (patched code included)
    e.w32(G_TRK + 0x87, travel)
    sign = {1: defocus_now, 2: defocus_prev}
    e.stub("AfOperationAccessor::IsBackupPredictorOk", ret=1)
    e.stub("AfOperationAccessor::IsExeAfOperation", ret=1)
    e.stub("AfOperationAccessor::IsBackupHighContrast", ret=high_contrast)
    e.stub("AfOperationAccessor::IsBackupReliabilityOk", ret=1)
    e.stub("AfOperationAccessor::IsBackupPredictorOk3D", ret=0)
    e.stub("AfOperationAccessor::GetObjectDynamicState", ret=prev_dyn)
    e.stub("AfOperationAccessor::GetBackupSignDefocus", lambda em: sign[em.arg(2)] & 0xFFFFFFFF)
    e.stub(0x400547A4, ret=0)  # block -> travel slot
    st = e.call(STATIC_STATE, 0, 0) & 0xFF
    dy = e.call(DYN_STATE, 0, 0) & 0xFF
    return st, dy


def afa(change, reversed_, moved_before=0):
    e = new()
    obj = e.alloc(0x60)
    e.w32(obj + 4, e.acc)
    e.write(e.acc + 0xDAD, bytes([0]))
    e.write(obj + 0x25, bytes([moved_before]))
    return e.call(AFA_CLASS, obj, change, reversed_)


def main(argv=()):
    """`kpemu.py afc [--patch]`: run CC AF-C functions with fake globals; --patch applies the docs/af.md proposals."""
    global PATCH
    PATCH = "--patch" in argv
    print("patched" if PATCH else "stock")
    print("AF hold time [ms] (CoreCom 0x181 = 0..3), overlap off / on:")
    for lv in range(4):
        print(f"  level {lv}: {hold_ms(lv, 0):5d} {hold_ms(lv, 1):5d}")
    print("windows +0x20 hold, +0x22 range, +0x24 far cap, +0x26 near cap, +0x28 static, +0x2a move, +0x2c jump:")
    for f in (20, 35, 50, 100, 200, 300):
        for mv in (0, 1):
            print(f"  f={f:3d} mm lens48=0 width=12 overlap={mv}: {windows(f, 0, 12, mv)}")
    print("per-block states (static, dynamic) for defocus now/prev [1/256 mm], range 600, width 12:")
    for now, prev in ((0, 0), (10, 0), (20, 0), (30, 0), (-30, 0), (100, 0), (200, 0), (400, 0), (-400, 0)):
        print(f"  now {now:5d} prev {prev:4d}: {states(now, prev)}  overlap: {states(now, prev, moving=1)}")
    print("smallest image-plane motion per cycle [1/256 mm] seen as moving (width 12, previous state static):")
    thr = {}
    for hc in (1, 0):
        for prev in (0, 1):
            thr[hc, prev] = next(m for m in range(1, 300) if states(m, 0, high_contrast=hc, prev_dyn=prev)[1] == 1)
            print(f"  high contrast {hc}, previous state {'moving' if prev else 'static'}: {thr[hc, prev]}")
    print("AF.A move class (change [1/256 mm], reversed): 0 move, 1 reverse, 2 still, 3 jump")
    for ch in (12, 13, 25, 26, 256, 257):
        print(f"  {ch:4d}: {afa(ch, 0)} {afa(ch, 1)}  after first move: {afa(ch, 0, 1)}")
    if not PATCH:
        assert [hold_ms(lv, 0) for lv in range(4)] == [0, 400, 800, 1200]
        assert [hold_ms(lv, 1) for lv in range(4)] == [0, 300, 600, 900]
        assert thr == {(1, 0): 28, (1, 1): 14, (0, 0): 55, (0, 1): 28}, thr
        assert afa(12, 0) == 2 and afa(13, 0) == 0 and afa(13, 1) == 1 and afa(25, 0, 1) == 2 and afa(257, 0) == 0
        print("asserts ok")
