#!/usr/bin/env python3
r"""`[SAVE_NANDFS]` on stock fw 1.31 reads NAND and writes only C:\NANDFS.IMG (QEMU, `-M kp`; skips without a build).

QEMU twin of tests/test_soc_save_nandfs.py. Card: only `C:\00078380.581` = `[SAVE_NANDFS]` and `C:\DEVELOP.MOD`
= Key A; `kp-keys door-open=1` at power-on (RX113 switch bit 7 low). After `Complete!` the main switch goes off
and the run goes on to "PPU and DC/DC Shut Down" (the supply cut) and 1 s past it. A normal boot (door closed,
empty card) with the same power-off is the baseline. Counted from the stubs' stderr lines: `flash write:` (the sector
write entry FUN_4062d47c), `nand lib:` (raw page write 0x4062d710, erase 0x4062d128) and `files:` create/write/delete/
mkdir on A:, B:, E:. Expected: nothing before the power-off; the power-off writes what the baseline's writes.
The sector store is a file kept between runs (`-machine kp,flash=FILE`), primed by one boot first: on an empty
store the firmware creates its default records. Both stores must end byte-identical.
Emulator evidence only: the stubs replace the NAND library, so this shows what the firmware asks for.

Run as `.venv/bin/python -I tests/test_qemu_save_nandfs.py`.
"""
import re
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")
SIZE = (1024 - 0xC0) * 64 * 4 * 512  # the stub geometry: blocks - 0xc0, pages, sectors per page, bytes
WRITE = re.compile(r"flash write: sector (0x[0-9a-f]+) count (\d+)")
LIB = re.compile(r"nand lib: ")
FAT = re.compile(r"files: (open [ABE]:.*\((create|read/write|append|truncate)\)|delete [ABE]:|mkdir [ABE]:)", re.I)


def boot(sd, flash, door_open, power_off=True):
    """One power-on and power-off; returns (flash writes before / after the switch goes off, library calls, FAT changes)."""
    with Session(sdcard=sd, lens="kaf", args=["-machine", f"kp,flash={flash}"]) as q:
        if door_open:
            q.qom_set("/machine/kp-keys", "door-open", 1)  # set while the guest has only just started
        assert q.wait(r"NANDFS\.IMG \(create\)" if door_open else r"New Mode Id 1$", 30_000, stub=door_open), q.text()[-1500:]
        for _ in range(20 if door_open else 0):  # the dump is complete at SIZE bytes
            if (Path(sd) / "NANDFS.IMG").stat().st_size == SIZE:
                break
            q.run(500)
        q.run(1500 if power_off else 5000)  # the priming boot lets the default records finish
        if not power_off:
            return
        mark = len(q.log)
        q.hold("main", False)
        assert q.wait(r"PPU and DC/DC Shut Down", 15_000), q.text()[-1500:]
        q.run(1000)
        lines, cut = [t for _, t in q.log], mark
    def part(a, b):
        return [(m[1], int(m[2])) for t in lines[a:b] if (m := WRITE.search(t))]
    lib = lambda a, b: sum(bool(LIB.search(t)) for t in lines[a:b])
    fat = [t.split(" -> ")[0] for t in lines if FAT.search(t)]
    return part(0, cut), part(cut, None), (lib(0, cut), lib(cut, None)), fat


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-qsave-") as td:
        sd, base = Path(td) / "sd", Path(td) / "sd_base"
        flash, flash_base = Path(td) / "flash.bin", Path(td) / "flash_base.bin"
        sd.mkdir()
        base.mkdir()
        boot(base, flash, False, power_off=False)  # prime: the default records
        shutil.copy(flash, flash_base)
        (sd / "00078380.581").write_bytes(b"[SAVE_NANDFS]\r\n")
        (sd / "DEVELOP.MOD").write_bytes(DEVELOP_KEY_A)
        before, off, lib, fat = boot(sd, flash, True)
        _, off_base, lib_base, fat_base = boot(base, flash_base, False)
        img = sd / "NANDFS.IMG"
        print(f"  dump run: flash writes before power-off {len(before)}, at power-off {len(off)} "
              f"{sorted({s for s, _ in off})}; library calls {lib}")
        print(f"  baseline: flash writes at power-off {len(off_base)}; library calls {lib_base}; NAND FAT changes {fat} / {fat_base}")
        print(f"  NANDFS.IMG: {img.stat().st_size if img.exists() else None} bytes (expected {SIZE})")
        assert img.exists() and img.stat().st_size == SIZE
        with img.open("rb") as f:  # logical sectors from 0: the store's USER_DATA record sits at sector 0x100
            f.seek(0x100 * 512)
            assert f.read(9) == b"USER_DATA"
        assert before == [] and lib == (0, lib[1]) and lib_base[0] == 0
        assert off == off_base and lib[1] == lib_base[1] and fat == fat_base, (off, off_base, fat, fat_base)
        assert all(not int(s, 16) <= 0x1108 < int(s, 16) + n for s, n in off), "CAMERA_MODE sector written"
        assert flash.read_bytes() == flash_base.read_bytes(), "the stores differ after the power-off"
    print("ok: SAVE_NANDFS wrote C:\\NANDFS.IMG; no NAND write before the power-off, which writes as a normal one")


if __name__ == "__main__":
    main()
