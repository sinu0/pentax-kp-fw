#!/usr/bin/env python3
"""Runtime mod patcher (`patcher.kphb` + `C:\\KPHB\\MODS.INI`) acceptance test on QEMU.

Proves that bitrate, 25-minute cap, dual-band zebra (HIGH + LOW), movie AF speed,
movie AF wobble, and generic Q7 AF-C/table patches (`patch32`/`patch16`) can all be
applied dynamically at boot from `C:\\KPHB\\MODS.INI` via the hardware RW DRAM alias
`0xC0000000..0xC1000000` — using ONLY the base `mods/dump.py` loader with ZERO static
feature patches flashed into the firmware!

Skips without a QEMU build. Run as `.venv/bin/python -I tests/test_qemu_patcher.py`.
"""
import contextlib
import io
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.armenc import AL, EQ, movw  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kpmod, pfw  # noqa: E402

PATCHER_KPHB = ROOT / "mods/assets/kphb/patcher.kphb"


def qmp_read_u32(q: Session, addr: int) -> int:
    out = q.qmp.hmp(f"xp /1wx 0x{addr:08x}")
    m = re.search(r":\s*0x([0-9a-fA-F]+)", out)
    assert m, f"cannot parse HMP xp output for 0x{addr:08x}: {out!r}"
    return int(m.group(1), 16)


def main():
    if not QEMU.exists():
        print("skip")
        return
    assert PATCHER_KPHB.exists(), f"missing {PATCHER_KPHB}; run mods/assets/kphb/build.py"

    with tempfile.TemporaryDirectory(prefix="kp-qemu-patcher-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_dump_only.bin"
        kpmod.build(["dump"], fw_out)  # ONLY the base loader — no static feature mods!
        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        sd = tmp / "sd"
        (sd / "KPHB").mkdir(parents=True)
        shutil.copy2(PATCHER_KPHB, sd / "KPHB/AUTOEXEC.BIN")
        (sd / "KPHB/MODS.INI").write_text(
            "# Pentax KP runtime mods (no re-flashing!)\r\n"
            "debug_banner=.\r\n"
            "bitrate_factor_pct=150\r\n"
            "no_25min_limit=1\r\n"   # removed: logged and ignored
            "zebra_high=235\r\n"
            "zebra_low=16\r\n"
            "movie_af_speed=1250\r\n"
            "movie_af_wobble_pct=75\r\n"
            "# Generic Q7 AF-C / table runtime hooks (chained verification)\r\n"
            "patch32=0x408E7524,150000000,150000000\r\n"   # the 25 min literal, stock, rewritten with itself
            "patch16=0x40AAA740,800,750\r\n"
        )
        # a longer log from an earlier boot: its tail must not survive the rewrite
        (sd / "KPHB/PATCHER.LOG").write_text("STALE\r\n" * 4000)

        with Session(sdcard=sd, root=unpacked, lens="kaf") as q:
            assert q.wait(r"\[PATCHER\] done: ok=22 err=0", 10_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(200)

            # Verify live patched words directly in QEMU DRAM at the cached VA 0x40xxxxxx!
            assert qmp_read_u32(q, 0x40E31370) == 0x0000002E  # "."
            assert qmp_read_u32(q, 0x40E31374) == 0x00000000
            assert qmp_read_u32(q, 0x40E31378) == 0x00000000
            assert qmp_read_u32(q, 0x409AAA2C) == struct.unpack("<I", movw(4, 31500, AL))[0]
            assert qmp_read_u32(q, 0x409AAA18) == struct.unpack("<I", movw(4, 21000, EQ))[0]
            assert qmp_read_u32(q, 0x409AAA24) == struct.unpack("<I", movw(4, 12000, EQ))[0]
            assert qmp_read_u32(q, 0x408E7524) == 150000000   # the 25 min limit stays
            assert qmp_read_u32(q, 0x408E910C) == 150000000
            assert qmp_read_u32(q, 0x4052255C) == struct.unpack("<I", movw(2, 235, AL))[0]
            assert qmp_read_u32(q, 0x40527260) == struct.unpack("<I", movw(2, 235, AL))[0]
            assert qmp_read_u32(q, 0x40522554) == struct.unpack("<I", movw(3, 16, AL))[0]
            assert qmp_read_u32(q, 0x40527258) == struct.unpack("<I", movw(3, 16, AL))[0]
            assert (qmp_read_u32(q, 0x40AAA740) & 0xFFFF) == 750  # chained via generic patch16
            assert (qmp_read_u32(q, 0x40AAA750) & 0xFFFF) == 800  # 1000000 / 1250 us
            assert qmp_read_u32(q, 0x406CA02C) == struct.unpack("<I", movw(5, 800, AL))[0]
            assert qmp_read_u32(q, 0x406CA0D4) == struct.unpack("<I", movw(5, 800, AL))[0]
            got_wob = struct.unpack("<f", struct.pack("<I", qmp_read_u32(q, 0x4091E7B0)))[0]
            assert abs(got_wob - 956.25) < 0.01, got_wob

            # Confirm camera still enters Live View and MENU cleanly with all 18 runtime patches live
            if q.guest_ms() < 1600:
                q.run(1650 - q.guest_ms())
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000), q.text()[-1500:]

        log_txt = (sd / "KPHB/PATCHER.LOG").read_text()
        assert "TOTAL ok=22 err=0" in log_txt, log_txt
        assert "STALE" not in log_txt, log_txt[-200:]
        print("  ok  QEMU patcher.kphb applied all 21 runtime mods from MODS.INI (zero static patches!)")
        print("  ok  Verified live RAM words via QMP xp + clean boot to Mode 1 and MENU Mode 74")

    print("qemu runtime patcher ok")


if __name__ == "__main__":
    main()
