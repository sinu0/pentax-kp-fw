#!/usr/bin/env python3
"""Zero-flash end-to-end acceptance test on 100% STOCK Pentax KP fw 1.31 (`unpacked/main.bin`) on QEMU.

Proves that WITHOUT modifying the firmware image (SCRIPT_EN_MODE is enabled first by stock 00078380.581 + DEVELOP.MOD
with the card door open, kept in the `-machine kp,flash=` sector store):
booting stock `main.bin` with `C:\\script\\startup.ttl` + `C:\\KPHB\\LOADER.BIN` (svc #10, PL310 0xF81027BC) on the
Cortex-A9 runs the RAM loader, a Stage 4 dump (`C:\\DUMP.REQ` = `4\\r\\n`) that restores `SYS_mm`, and the real
`doom.kphb` + `DOOM1.WAD` (title screen > 100 colours), which exits on `ERASE`; stock `MENU` then opens Mode 74.
Skips without a QEMU build, doom.kphb or DOOM1.WAD.

The Python-emulator parts (the byte-exact dump files, the patcher and hello.kphb on stock main.bin) were retired with that emulator (decision #38);
the patcher and homebrew have their own QEMU tests.

Run as `.venv/bin/python -I tests/test_zeroflash.py`.
"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import zeroflash_sd  # noqa: E402


def check_short_names():
    """A FAT32 card opens only 8.3 names on the KP (GitHub issue #2): every file on the launcher card has one."""
    with tempfile.TemporaryDirectory(prefix="kp-names-") as td:
        zeroflash_sd.prepare_sd(Path(td), "launcher", mods=True)
        files = [p.relative_to(td) for p in Path(td).rglob("*")]
        assert {"KPHB/MENU.KPH", "KPHB/AGENT.KPH", "KPHB/PATCHER.KPH", "KPHB/APPS/MJPEG.KPH"} <= {str(p) for p in files}, files
        long = [str(p) for p in files if not re.fullmatch(r"[^.]{1,8}(\.[^.]{1,3})?", p.name)]
        assert not long, f"not 8.3: {long}"


def main():
    check_short_names()
    if not (QEMU.exists() and (ROOT / "mods/assets/kphb/doom.kphb").exists() and zeroflash_sd.DOOM_WAD.exists()):
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-zeroflash-") as td:
        tmp = Path(td)
        # startup.ttl + svc #10 + PL310 0xF81027BC + loader_ram.bin + Doom on the QEMU Cortex-A9
        print("Verifying zero-flash startup.ttl + svc #10 + PL310 + Doom on QEMU Cortex-A9 ...", flush=True)
        # SCRIPT_EN_MODE the way the owner enables it: stock 00078380.581 + DEVELOP.MOD (Key A), card door open at
        # power-on; the firmware stores CAMERA_MODE (sector 0x1108) in the sector store kept for the next boot
        flash = tmp / "flash.bin"
        sd_en = tmp / "sd_en"
        zeroflash_sd.prepare_sd(sd_en, "dump", enable_script_mode=True)
        with Session(sdcard=sd_en, lens="kaf", args=["-machine", f"kp,flash={flash}"]) as q:
            q.qom_set("/machine/kp-keys", "door-open", 1)   # set while the guest has only just started
            assert q.wait(r"flash write: sector 0x1108", 10_000, stub=True), q.text()[-1500:]
            q.run(500)
        print("   ok  SCRIPT_EN_MODE stored by stock fw 1.31 (CAMERA_MODE sector 0x1108)", flush=True)

        sd_q = tmp / "sd_qemu"
        zeroflash_sd.prepare_sd(sd_q, "doom")
        (sd_q / "DUMP.REQ").write_text("4\r\n")
        with Session(sdcard=sd_q, lens="kaf", args=["-machine", f"kp,flash={flash}"]) as q:
            assert q.wait(r"\[KPHB\] zero-flash RAM loader active", 10_000), q.text()[-1500:]
            assert q.wait(r"\[KPHB\] Stage 4 dump done: b0=1 stm=1 low=1 rom=0", 10_000), q.text()[-1500:]
            assert q.wait(r"\[DOOM\] frame 3", 12_000), q.text()[-1500:]
            _, _, _, c1 = q.screendump(tmp / "zf_doom.png")
            assert c1 > 100, c1
            if q.guest_ms() < 1700:
                q.run(1750 - q.guest_ms())
            q.hold("erase", True)
            try:
                assert q.wait(r"\[DOOM\] exit\(0\)", 5000), q.text()[-1500:]
            finally:
                q.hold("erase", False)
            q.run(300)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000), q.text()[-1500:]
            out = q.qmp.hmp("xp /4wx 0x4055d590")
            assert "e92d4073" in out and "e24dd018" in out, out
        print(f"   ok  QEMU Cortex-A9 + PL310 zero-flash: dump + Doom ({c1} colours) + ERASE + MENU Mode 74!", flush=True)

    print("zero-flash stock fw 1.31 ok!")


if __name__ == "__main__":
    main()
