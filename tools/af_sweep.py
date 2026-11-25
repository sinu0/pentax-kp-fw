#!/usr/bin/env python3
"""AF parameter sweep in QEMU (docs/af-loop-model.md, section 8): for each change of the AF.S speed parameters (an image word
written at run time through /machine/kp-af `poke`, the file main.bin is never changed; the same words a MODS.INI patch32 would
change) run the target set and print time to focus OK, number of drives and the final error.
Run: .venv/bin/python -I tools/af_sweep.py [name ...]   (no names: all)"""
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]

from emu.targets.qemu import QEMU, Session  # noqa: E402
import test_qemu_af as af  # noqa: E402

IMAGE = (ROOT / "unpacked/main.bin").read_bytes()
TARGETS = (0, 100, 400, 800, 1500, 3000, -800)
# name: (what, [(address, old word, new word)]) -- ARM instruction words (movw/mov/cmp immediates) of the CC image
CHANGES = {
    "base": ("stock firmware", []),
    "L1-off100": ("level 1 PWM off 500 -> 100 us (duty 0.67 -> 0.91), FUN_4006e95c", [(0x4006E97C, 0xE30051F4, 0xE3005064)]),
    "L2-off500": ("level 2 PWM off 1000 -> 500 (duty 0.33 -> 0.50)", [(0x4006E9B4, 0xE30053E8, 0xE30051F4)]),
    "L3-off1000": ("level 3 PWM off 2000 -> 1000 (duty 0.20 -> 0.33)", [(0x4006EA04, 0xE30057D0, 0xE30053E8)]),
    "L23": ("L2-off500 + L3-off1000", [(0x4006E9B4, 0xE30053E8, 0xE30051F4), (0x4006EA04, 0xE30057D0, 0xE30053E8)]),
    "T12": ("slow down at 12 pulses instead of 20 (level 1 -> 2), FUN_4006e388", [(0x4006E3F8, 0xE3500010, 0xE3500008)]),
    "T8": ("slow down at 8 pulses instead of 20", [(0x4006E3F8, 0xE3500010, 0xE3500004)]),
    "T12-2": ("thresholds 20, 4 -> 12, 2 (level 2 at <12, level 3 at <2)",
              [(0x4006E3F4, 0xE2420004, 0xE2420002), (0x4006E3F8, 0xE3500010, 0xE350000A), (0x4006E414, 0xE3520004, 0xE3520002)]),
    "slice-half": ("level 2/3/brake supervision slices 1000/2000/2000 -> 500/1000/1000 us",
                   [(0x4006E404, 0xE30053E8, 0xE30051F4), (0x4006E420, 0xE30057D0, 0xE30053E8), (0x4006E45C, 0xE30057D0, 0xE30053E8)]),
    "brake-half": ("reverse-brake times 0x4d, 0xa5, 0xcd, 0x7d halved (GetReverseBrakeTime)",
                   [(0x4006E2B0, 0x03A0404D, 0x03A04026), (0x4006E2C4, 0x03A040A5, 0x03A04052), (0x4006E2D8, 0x03A040CD, 0x03A04066),
                    (0x4006E234, 0x03A0007D, 0x03A0003E)]),
    "best": ("L1-off100 + L23 + T12", [(0x4006E97C, 0xE30051F4, 0xE3005064), (0x4006E9B4, 0xE30053E8, 0xE30051F4),
                                       (0x4006EA04, 0xE30057D0, 0xE30053E8), (0x4006E3F8, 0xE3500010, 0xE3500008)]),
}


def table(scale):
    """Patches that scale the stop-distance table 0x40103a3a (29 rows of 2 shorts: the pulses before the target where full power
    ends and level 1 starts, FUN_4006ee18) as aligned words; unchanged words are left out."""
    out = []
    for addr in range(0x40103A38, 0x40103A3A + 29 * 4, 4):
        old = word(addr)
        shorts = [int(v * scale) if 0 < v < 1000 else v for v in (old & 0xFFFF, old >> 16)]
        new = shorts[0] | shorts[1] << 16
        if new != old:
            out.append((addr, old, new))
    return out


def word(addr):
    return struct.unpack_from("<I", IMAGE, addr - 0x40000000)[0]


L1 = [(0x4006E97C, 0xE30051F4, 0xE3005064)]
CHANGES["tbl-x0.67"] = ("stop-distance table x 2/3 (300 -> 200 pulses of slow zone)", table(2 / 3))
CHANGES["tbl-x0.5"] = ("stop-distance table x 1/2 (300 -> 150)", table(0.5))
CHANGES["L1+tbl-x0.67"] = ("L1-off100 + table x 2/3", L1 + table(2 / 3))
CHANGES["L1+tbl-x0.5"] = ("L1-off100 + table x 1/2", L1 + table(0.5))


def apply(q, patches):
    for addr, old, new in patches:
        assert word(addr) == old, f"{addr:08x}: image has {word(addr):08x}, not {old:08x}"
        q.qom_set(af.AF, "poke", addr << 32 | new)


def run(name):
    rows = []
    for delta in TARGETS:   # a session per target: a half press leaves AF state behind that changes the next one
        with Session(mode="icount", lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 20_000)
            q.run(1700)
            apply(q, CHANGES[name][1])
            error, p = af.half_press(q, delta)
            rows.append((delta, p["focus OK"], p["drives"], error))
    return rows


def main(names):
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    os.environ["KP_AF_LOG"] = "0"
    print("| change | " + " | ".join(f"{t:+d}" if t else "0" for t in TARGETS) + " |\n|---|" + "---|" * len(TARGETS))
    for name in names or CHANGES:
        cells = [f"{ms} ms, {n}d, {e:+d}" if ms is not None else f"none, {n}d, {e:+d}" for _, ms, n, e in run(name)]
        print(f"| {name} | " + " | ".join(cells) + " |", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
