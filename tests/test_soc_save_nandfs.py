#!/usr/bin/env python3
r"""`[SAVE_NANDFS]` on stock fw 1.31 reads NAND and writes only C:\NANDFS.IMG (level-2 emulator).

Card: only `C:\00078380.581` = `[SAVE_NANDFS]` and `C:\DEVELOP.MOD` = Key A; card door open at power-on.
After `Complete!` the main switch goes off and the run follows the normal power-off up to "PPU and DC/DC
Shut Down" (0x4054f9ac, where the camera cuts its supply) and 1 s past it. A normal boot (door closed,
empty card) with the same NAND store and the same power-off is the baseline. Counted on the DC:
- the sector write entry FUN_4062d47c (stubbed in stubs/flash.py) and, below it, the sector write
  FUN_4062cd74, page program FUN_4062b5a8, erase FUN_4062b9dc; the library's raw page write 0x4062d710
  and erase 0x4062d128 (stubbed in stubs/nand.py);
- program and erase commands at the controller model (devices/nandc.py);
- changes to the NAND FAT drives A:, B:, E: (stubs/files.py serves them from host directories).
Expected: nothing before the power-off; the power-off writes exactly what the baseline power-off writes
(USER_DATA 0x100, sectors 0x180 and 0x1c0, B:\LogData.bin), and both stores end byte-identical.
The store is primed by one boot first: on an empty store the firmware creates its default records.
Emulator evidence only: the stubs replace the NAND library, so this shows what the firmware asks for.

Run as `.venv/bin/python -I tests/test_soc_save_nandfs.py`.
"""
import re
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.soc import keys  # noqa: E402
from emu.soc.machine import Machine  # noqa: E402
from emu.soc.stubs import nand  # noqa: E402

DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")
SECTOR_WRITE = 0x4062D47C
BELOW = {0x4062CD74: "sector write", 0x4062B5A8: "page program", 0x4062B9DC: "erase",
         0x4062D710: "raw page write", 0x4062D128: "library erase"}
SUPPLY_CUT = 0x4054F9AC  # "PPU and DC/DC Shut Down..."
NAND_FAT_CHANGE = re.compile(r"files: (open [ABE]:.*\((create|read/write|append|truncate)\)|delete [ABE]:|mkdir [ABE]:)", re.I)


def boot(sd, flash, door_open, power_off=True):
    """One power-on; returns (sector writes before / after the switch goes off, other NAND writes, FAT changes)."""
    m = Machine(cores=2, board={"sdcard": str(sd), "flash": str(flash), "lens": "kaf"})
    if door_open:
        m.rx113.info[0x41][0] &= ~0x80  # card door open (active-low bit 7)
    writes, other = [], {name: 0 for name in [*BELOW.values(), "controller program", "controller erase"]}
    dc = m.cpus[0]
    dc.tap(SECTOR_WRITE, lambda cpu: writes.append((cpu.arg(1), cpu.arg(2))))
    for addr, name in BELOW.items():
        dc.tap(addr, lambda cpu, name=name: other.__setitem__(name, other[name] + 1))
    for op in ("program", "erase"):
        real, name = getattr(m.flash, op), f"controller {op}"
        setattr(m.flash, op, lambda *a, real=real, name=name: other.__setitem__(name, other[name] + 1) or real(*a))
    r = m.run(ms=2500 if power_off else 1500)  # the dump says Complete! at ~1.8 s
    assert r.startswith("time"), r
    before = list(writes)
    if power_off:
        keys.run(m, "-main")
        assert m.run(ms=10000, until=SUPPLY_CUT).startswith("pc:"), "no supply cut"
        m.run(ms=1000)
    fat = [line.split(" -> ")[0] for line in m.log if NAND_FAT_CHANGE.search(line)]
    return before, writes[len(before):], other, fat


def main():
    blocks, pages, sectors = (int.from_bytes(nand.GEOMETRY[i:i + 4], "little") for i in (0, 4, 8))
    size = (blocks - 0xC0) * pages * sectors * 512
    with tempfile.TemporaryDirectory(prefix="kp-nandfs-") as td:
        tmp = Path(td)
        flash, flash_base = tmp / "flash.bin", tmp / "flash_base.bin"
        (tmp / "sd0").mkdir()
        boot(tmp / "sd0", flash, door_open=False, power_off=False)  # prime: the default records
        shutil.copy(flash, flash_base)

        sd = tmp / "sd"
        sd.mkdir()
        (sd / "00078380.581").write_bytes(b"[SAVE_NANDFS]\r\n")
        (sd / "DEVELOP.MOD").write_bytes(DEVELOP_KEY_A)
        before, off, other, fat = boot(sd, flash, door_open=True)
        (tmp / "sd_base").mkdir()
        _, off_base, other_base, fat_base = boot(tmp / "sd_base", flash_base, door_open=False)

        img = sd / "NANDFS.IMG"
        print(f"  dump run: sector writes before power-off {len(before)}, at power-off {len(off)} "
              f"{sorted({hex(s) for s, _ in off})}; {other}")
        print(f"  baseline: sector writes at power-off {len(off_base)}; NAND FAT changes {fat} / {fat_base}")
        print(f"  NANDFS.IMG: {img.stat().st_size if img.exists() else None} bytes (expected {size})")
        assert img.exists() and img.stat().st_size == size
        with img.open("rb") as f:  # logical sectors from 0: the store's USER_DATA record sits at sector 0x100
            f.seek(0x100 * 512)
            assert f.read(9) == b"USER_DATA"
        assert sorted(p.name for p in sd.iterdir()) == ["00078380.581", "DCIM", "DEVELOP.MOD", "NANDFS.IMG"]
        assert before == [] and not any(other.values()) and not any(other_base.values())
        assert off == off_base and fat == fat_base, (off, off_base, fat, fat_base)
        assert all(not s <= 0x1108 < s + n for s, n in off), "CAMERA_MODE sector written"
        assert flash.read_bytes() == flash_base.read_bytes(), "the stores differ after the power-off"
    print("ok: SAVE_NANDFS wrote C:\\NANDFS.IMG; no NAND write before the power-off, which writes as a normal one")


if __name__ == "__main__":
    main()
