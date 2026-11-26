"""AF.C Focus Sensitivity (K-3 Mark III v2.00 style 5-level preset; default Level 5 = snappy action).

Backports K-3 Mark III's 5-level `AF.C Focus Sensitivity` onto KP's CC Phase AF-C
(`AfOperationAlgorithm::SetHoldTime` 0x400850ec, `SetObjectWindows` 0x4008537c, and
`AfAuto::ClassifyObjectMove` 0x4005581c; see docs/af.md).
Patches the three AF hold times (Low/Med/High ms), the motion threshold offset above W,
and the AF.A continuous-switch move threshold. Level 1 = sticky through obstacles (2000 ms),
Level 3 = stock (1200 ms, W+15), Level 5 = snappy tracking (600 ms, W+9).
"""
import struct

from emu.armenc import EQ, movw

# (low_ms, med_ms, high_ms, motion_off, afa_thr)
LEVELS = {
    1: (600, 1200, 2000, 20, 16),  # Very sticky (obstacles)
    2: (500, 1000, 1600, 18, 15),  # Sticky
    3: (400,  800, 1200, 15, 13),  # Stock balanced
    4: (300,  600,  900, 12, 11),  # Responsive
    5: (200,  400,  600,  9,  9),  # Snappy (erratic action)
}
LEVEL = 5

ADDR_HOLD_LOW  = 0x400850FC
ADDR_HOLD_MED  = 0x40085108
ADDR_HOLD_HIGH = 0x40085114
ADDR_MOT_OFF   = 0x40085404  # add r5, r3, #15 (0xe283500f)
ADDR_AFA_THR   = 0x40055824  # mov r3, #13     (0xe3a0300d)


def apply(fw):
    low, med, high, mot, afa = LEVELS[LEVEL]
    fw.patch(ADDR_HOLD_LOW,  movw(1,  400, EQ), movw(1, low,  EQ))
    fw.patch(ADDR_HOLD_MED,  movw(1,  800, EQ), movw(1, med,  EQ))
    fw.patch(ADDR_HOLD_HIGH, movw(1, 1200, EQ), movw(1, high, EQ))
    fw.patch(ADDR_MOT_OFF,   struct.pack("<I", 0xE283500F), struct.pack("<I", 0xE2835000 | mot))
    fw.patch(ADDR_AFA_THR,   struct.pack("<I", 0xE3A0300D), struct.pack("<I", 0xE3A03000 | afa))


def verify(emu):
    from emu.targets import afc
    low, med, high, mot, _ = LEVELS[LEVEL]

    def init_globals(e):
        e.write(afc.G_ALG, bytes(0x100))
        e.write(afc.G_MOV, bytes(0x340))
        e.write(afc.G_TRK, bytes(0x40))
        ccom, acc, lens = e.alloc(0x100), e.alloc(0x1000), e.alloc(0x100)
        e.w32(afc.G_ALG + 0x38, ccom)
        e.w32(afc.G_ALG + 0x30, acc)
        e.w32(afc.G_ALG + 0x4C, lens)
        e.w32(afc.G_ALG + 0x54, e.alloc(0x40))
        return ccom, acc, lens

    ccom, acc, lens = init_globals(emu)
    got_holds = []
    for lv in (1, 2, 3):
        emu.write(ccom + 0x45, bytes([lv]))
        emu.write(afc.G_MOV + 4, b"\x00")
        emu.call(afc.HOLD_TIME)
        got_holds.append(struct.unpack("<H", emu.read(afc.G_ALG + 0x20, 2))[0])
    assert tuple(got_holds) == (low, med, high), f"hold times {got_holds} != {(low, med, high)}"

    emu.stub(0x40066A04, ret=200 * 8)
    emu.stub(0x40090AF4, ret=0)
    emu.write(lens + 0x48, b"\x00")
    emu.write(acc + 0xD40, bytes([12]))
    emu.write(afc.G_MOV + 4, b"\x00")
    emu.call(afc.WINDOWS)
    mot_thr = struct.unpack("<H", emu.read(afc.G_ALG + 0x2A, 2))[0]
    assert mot_thr == 12 + mot, f"motion threshold {mot_thr} != {12 + mot}"
    print(f"    AF.C sensitivity L{LEVEL}: hold Low/Med/High={tuple(got_holds)} ms, motion_thr={mot_thr} (stock 27)")
