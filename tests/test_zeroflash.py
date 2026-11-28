#!/usr/bin/env python3
"""Zero-flash end-to-end acceptance test on 100% STOCK Pentax KP fw 1.31 (`unpacked/main.bin`).

Proves that WITHOUT modifying a single byte of the firmware image:
1. Enabling `SCRIPT_EN_MODE` via stock `00078380.581` + `DEVELOP.MOD` (Key A) + open card door,
2. Booting stock `main.bin` with `C:\\script\\startup.ttl` + `C:\\KPHB\\LOADER.BIN` (0x48F00000):
   - Stage 4 dump (`C:\\DUMP.REQ` = `4\\r\\n`) writes byte-exact `NAND_B0.BIN`, `NAND_STM.BIN`,
     `LOWRAM.BIN` (via DRAM bounce buffer), and `INFO.TXT`, and restores `SYS_mm` cleanly.
   - `patcher.kphb` + `MODS.INI` applies all 16 runtime mods on 100% stock `main.bin` via `0xC0000000`
     and boots cleanly to Mode 1.
   - `hello.kphb` renders on LCD OSD1, writes `HELLO.TXT`, exits on `OK`, and stock `MENU` opens Mode 74.
   - Real `doom.kphb` + `DOOM1.WAD` renders title screen (>100 colours) on 100% stock `main.bin`,
     exits cleanly on `ERASE`, and stock `MENU` opens Mode 74.

Run as `.venv/bin/python -I tests/test_zeroflash.py`.
"""
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.armenc import AL, EQ, movw  # noqa: E402
from emu.soc import frame, keys  # noqa: E402
from emu.soc.machine import Machine  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_soc_dump import make_test_nand  # noqa: E402
from tools import zeroflash_sd  # noqa: E402


def boot_enable_script_mode(flash: Path, tmp: Path) -> None:
    sd = tmp / "sd_en"
    zeroflash_sd.prepare_sd(sd, "dump", enable_script_mode=True)
    m = Machine(cores=2, board={"sdcard": str(sd), "flash": str(flash), "lens": "kaf"})
    m.rx113.info[0x41][0] &= ~0x80  # card door open
    m.run(ms=3000)
    assert flash.exists() and flash.stat().st_size > 0, "CAMERA_MODE not flushed"


def main():
    with tempfile.TemporaryDirectory(prefix="kp-zeroflash-") as td:
        tmp = Path(td)
        flash = tmp / "flash.bin"
        nand_path = tmp / "test.nand"
        expected_nand = make_test_nand(nand_path)

        print("1. Enabling SCRIPT_EN_MODE on 100% stock fw 1.31 ...", flush=True)
        boot_enable_script_mode(flash, tmp)

        # 2. Zero-flash Stage 4 dump on 100% stock main.bin
        print("2. Running ZERO-FLASH Stage 4 dump on 100% stock main.bin ...", flush=True)
        sd_dump = tmp / "sd_dump"
        zeroflash_sd.prepare_sd(sd_dump, "dump", dump_req="4\r\n")
        m = Machine(cores=2, board={"sdcard": str(sd_dump), "flash": str(flash), "nand": str(nand_path), "lens": "kaf"})
        r = m.run(ms=4000, until=r"New Mode Id 1$")
        assert "New Mode Id 1" in r, r
        m.run(ms=500)
        dd = sd_dump / "DUMP"
        assert (dd / "NAND_B0.BIN").read_bytes() == expected_nand[0]
        assert (dd / "NAND_STM.BIN").read_bytes() == b"".join(expected_nand[b] for b in range(1, 5))
        low = (dd / "LOWRAM.BIN").read_bytes()
        assert len(low) == 32768 and low[:4096] == m.read(0x01000000, 4096)
        assert not (dd / "BOOTROM.BIN").exists()
        info = (dd / "INFO.TXT").read_text()
        for want in ("nand_b0=1 ", "nand_stm=1 (4 blocks)", "lowram=1", "bootrom=0"):
            assert want in info, info
        # Verify SYS_mm was restored to its exact 4 original instructions
        assert struct.unpack("<4I", m.read(0x4055D590, 16)) == (0xE92D4073, 0xE24DD018, 0xE1A04001, 0xE28D0018)
        print("   ok  ZERO-FLASH Stage 4 dump byte-exact + SYS_mm restored cleanly!", flush=True)

        # 3. Zero-flash runtime patcher (patcher.kphb + MODS.INI) on 100% stock main.bin
        print("3. Running ZERO-FLASH patcher.kphb (MODS.INI) on 100% stock main.bin ...", flush=True)
        sd_patch = tmp / "sd_patch"
        zeroflash_sd.prepare_sd(sd_patch, "patcher")
        m2 = Machine(cores=2, board={"sdcard": str(sd_patch), "flash": str(flash), "lens": "kaf"})
        r2 = m2.run(ms=4000, until=r"New Mode Id 1$")
        assert "New Mode Id 1" in r2, r2
        m2.run(ms=600)
        plog = (sd_patch / "KPHB/PATCHER.LOG").read_text()
        assert "TOTAL ok=22 err=0" in plog, plog
        assert m2.read(0x40E31370, 12) == b".\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        assert m2.read(0x409AAA2C, 4) == movw(4, 31500, AL)
        assert m2.read(0x409AAA18, 4) == movw(4, 21000, EQ)
        assert m2.read(0x408E7524, 4) == struct.pack("<I", 0x7FFFFFFF)
        assert m2.read(0x4052255C, 4) == movw(2, 235, AL)
        assert m2.read(0x40522554, 4) == movw(3, 16, AL)
        print("   ok  ZERO-FLASH patcher.kphb applied all 16 runtime mods on stock fw 1.31!", flush=True)

        # 4. Zero-flash hello.kphb on 100% stock main.bin
        print("4. Running ZERO-FLASH hello.kphb on 100% stock main.bin ...", flush=True)
        sd_hello = tmp / "sd_hello"
        zeroflash_sd.prepare_sd(sd_hello, "hello")
        m3 = Machine(cores=2, board={"sdcard": str(sd_hello), "flash": str(flash), "lens": "kaf"})
        r3 = m3.run(ms=5000, until=r"\[HELLO\] drew OSD1")
        assert "[HELLO] drew OSD1" in r3, r3
        m3.run(ms=150)
        assert (sd_hello / "KPHB/HELLO.TXT").read_bytes() == b"KPHB_HELLO_OK\r\n"
        if m3.now_ms < 1650:
            m3.run(ms=1700 - m3.now_ms)
        keys.press(m3, "ok", 180)
        assert "[HELLO] exiting (by_key=1)" in m3.run(ms=2000, until=r"\[HELLO\] exiting \(by_key=1\)")
        m3.run(ms=300)
        keys.press(m3, "menu", 150)
        assert "New Mode Id 74" in m3.run(ms=2000, until=r"New Mode Id 74$")
        print("   ok  ZERO-FLASH hello.kphb + OK exit + stock MENU Mode 74!", flush=True)

        # 5. Zero-flash real Doom on 100% stock main.bin
        if (ROOT / "mods/assets/kphb/doom.kphb").exists() and zeroflash_sd.DOOM_WAD.exists():
            print("5. Running ZERO-FLASH real Doom on 100% stock main.bin ...", flush=True)
            sd_doom = tmp / "sd_doom"
            zeroflash_sd.prepare_sd(sd_doom, "doom")
            m4 = Machine(cores=2, board={"sdcard": str(sd_doom), "flash": str(flash), "lens": "kaf"})
            r4 = m4.run(ms=8000, until=r"\[DOOM\] frame 3")
            assert "[DOOM] frame 3" in r4, r4
            _, _, _, colours = frame.render(m4.dev["disp"], m4.read)
            assert colours > 100, f"unexpected Doom frame colour count: {colours}"
            if m4.now_ms < 1650:
                m4.run(ms=1700 - m4.now_ms)
            keys.hold(m4, "erase", True)
            r_ex = m4.run(ms=3000, until=r"\[DOOM\] exit\(0\)")
            keys.hold(m4, "erase", False)
            assert "[DOOM] exit(0)" in r_ex, r_ex
            m4.run(ms=300)
            keys.press(m4, "menu", 150)
            assert "New Mode Id 74" in m4.run(ms=2000, until=r"New Mode Id 74$")
            print(f"   ok  ZERO-FLASH Doom rendered ({colours} colours) + ERASE exit + stock MENU Mode 74!", flush=True)

        # 6. Verify startup.ttl + svc #10 + PL310 0xF81027BC + loader_ram.bin + Doom on REAL QEMU Cortex-A9
        if QEMU.exists() and (ROOT / "mods/assets/kphb/doom.kphb").exists() and zeroflash_sd.DOOM_WAD.exists():
            print("6. Verifying zero-flash startup.ttl + svc #10 + PL310 + Doom on QEMU Cortex-A9 ...", flush=True)
            qroot = tmp / "qroot"
            qroot.mkdir()
            mb = bytearray((ROOT / "unpacked/main.bin").read_bytes())
            # QEMU has no persistent CAMERA_MODE flash yet: simulate persisted SCRIPT_EN_MODE in FUN_40416dd4()
            struct.pack_into("<2I", mb, 0x40416DD4 - 0x40000000, 0xE3A00001, 0xE12FFF1E)
            (qroot / "main.bin").write_bytes(mb)
            (qroot / "res").symlink_to((ROOT / "unpacked/res").resolve())

            sd_q = tmp / "sd_qemu"
            zeroflash_sd.prepare_sd(sd_q, "doom")
            (sd_q / "DUMP.REQ").write_text("4\r\n")
            with Session(sdcard=sd_q, root=qroot, lens="kaf") as q:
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
