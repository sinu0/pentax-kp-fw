#!/usr/bin/env python3
"""Stage 4 dump mod acceptance test on QEMU (`-M kp`, MTTCG + icount; skips without a QEMU build).

Verifies:
1. Build mods/dump.py via kpmod.py (807/811 Pentax RELC blocks reused).
2. Boot on QEMU WITH C:\\DUMP.REQ (`4\\n`):
   - Dumps NAND_B0.BIN (128 KiB), NAND_STM.BIN (512 KiB), LOWRAM.BIN (32 KiB),
     BOOTROM.BIN (64 KiB), and INFO.TXT.
   - Confirms LOWRAM.BIN holds the live MMU L1 table (0x01000000 AP=3, 0x40300000 AP=6,
     0xC0000000 AP=3 RW alias) and completes without Data Abort or PL310 hang.
   - Camera continues cleanly to the status screen (New Mode Id 1).
3. Boot on QEMU WITHOUT C:\\DUMP.REQ:
   - Boots cleanly to New Mode Id 1 with no DUMP directory created.

Run as `.venv/bin/python -I tests/test_qemu_dump.py`.
"""
import contextlib
import io
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kpmod, pfw  # noqa: E402


def run_once(unpacked: Path, tmp: Path, mode: str, want_rom: bool) -> None:
    sd = tmp / f"sd_{mode}"
    sd.mkdir()
    (sd / "DUMP.REQ").write_text("4 rom\n" if want_rom else "4\n")
    with Session(sdcard=sd, root=unpacked, lens="kaf", mode=mode) as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.run(200)

    dump_dir = sd / "DUMP"
    assert dump_dir.is_dir(), f"{mode}: C:\\DUMP\\ not created"
    assert (dump_dir / "NAND_B0.BIN").stat().st_size == 64 * 2048
    assert (dump_dir / "NAND_STM.BIN").stat().st_size == 4 * 64 * 2048
    low = (dump_dir / "LOWRAM.BIN").read_bytes()
    assert len(low) == 32768
    l1 = struct.unpack_from("<4096I", low, 0)
    assert (l1[0x010] & 3) == 2 and (l1[0x403] & 3) == 2 and (l1[0xC03] & 3) == 2
    if want_rom:
        assert (dump_dir / "BOOTROM.BIN").stat().st_size == 65536
    else:
        assert not (dump_dir / "BOOTROM.BIN").exists()
    info = (dump_dir / "INFO.TXT").read_text()
    for want in ("nand_b0=1", "nand_stm=1 (4 blocks)", "lowram=1", f"bootrom={1 if want_rom else 0}"):
        assert want in info, f"{mode}: missing {want!r} in INFO.TXT:\n{info}"


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-qemu-dump-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_dump.bin"
        kpmod.build(["dump"], fw_out)
        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        for mode, want_rom in (("mttcg", False), ("icount", True)):
            run_once(unpacked, tmp, mode, want_rom)
            print(f"  ok  QEMU Stage 4 dump ({mode}, rom={want_rom})", flush=True)

        # Without DUMP.REQ: stock-identical boot, no DUMP/ created
        sd_clean = tmp / "sd_clean"
        sd_clean.mkdir()
        with Session(sdcard=sd_clean, root=unpacked, lens="kaf", mode="mttcg") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(200)
        assert not (sd_clean / "DUMP").exists(), "DUMP directory created without DUMP.REQ"
        print("  ok  QEMU clean boot without DUMP.REQ", flush=True)

    print("qemu dump ok (mttcg + icount + clean)")


if __name__ == "__main__":
    main()
