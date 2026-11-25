#!/usr/bin/env python3
"""Verify hidden MENU Tab 4 (Mode 91 / 0x5b) and service modes 182..185 in the L2 emulator.

Enables persistent DEBUG_MODE via C:\\00078380.581 + C:\\DEVELOP.MOD (Key A) with open
SD card door, then reboots with door closed and verifies:
  - MENU -> front e-dial left -> Mode 87 (Custom) -> front e-dial left -> Mode 91 (Debug tab)
  - Line 0 -> Mode 183 (CapSysTestMode)
  - Line 1 -> Mode 182 (AfTestMode)
  - Line 2 -> Mode 185 (BvLightSourceAdjustMode)
  - Line 3 -> Mode 184 (DebugModeDisableMode)

Run as `.venv/bin/python -I tests/test_soc_service_modes.py`.
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.soc import keys  # noqa: E402
from emu.soc.machine import Machine  # noqa: E402

DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")


def main():
    with tempfile.TemporaryDirectory(prefix="kp-svc-modes-") as td:
        tmp = Path(td)
        flash = tmp / "flash.bin"

        # 1. Enable DEBUG_MODE via open card door + C:\00078380.581 + C:\DEVELOP.MOD (Key A)
        sd1 = tmp / "sd1"
        sd1.mkdir()
        (sd1 / "00078380.581").write_text("[DEBUG_MODE EN]\r\n")
        (sd1 / "DEVELOP.MOD").write_bytes(DEVELOP_KEY_A)
        m1 = Machine(cores=2, board={"sdcard": str(sd1), "flash": str(flash), "lens": "kaf"})
        m1.rx113.info[0x41][0] &= ~0x80  # card door open (active-low bit 7)
        m1.run(ms=3500)
        assert flash.exists() and flash.stat().st_size > 0, "CAMERA_MODE not flushed to flash"

        # 2. Reboot with door closed and empty SD card, open hidden MENU Tab 4 (Mode 91)
        sd2 = tmp / "sd2"
        sd2.mkdir()
        m2 = Machine(cores=2, board={"sdcard": str(sd2), "flash": str(flash), "lens": "kaf"})
        r_boot = m2.run(ms=2500, until=r"New Mode Id 1$")
        assert "New Mode Id 1" in r_boot, r_boot
        if m2.now_ms < 1650:
            m2.run(ms=1650 - m2.now_ms)

        keys.press(m2, "menu", 120)
        assert "New Mode Id 74" in m2.run(ms=1000, until=r"New Mode Id 74$")
        m2.run(ms=400)

        m2.dev["cc_keys"].turn("fd", -1)
        assert "New Mode Id 87" in m2.run(ms=1000, until=r"New Mode Id 87$")
        m2.run(ms=400)

        m2.dev["cc_keys"].turn("fd", -1)
        assert "New Mode Id 91" in m2.run(ms=1000, until=r"New Mode Id 91$")
        m2.run(ms=400)

        # 3. Verify all 4 lines of Mode 91 (focus starts on the tab bar each time Mode 91 enters)
        items = [
            (0, 183, "CapSysTestMode"),
            (1, 182, "AfTestMode"),
            (2, 185, "BvLightSourceAdjustMode"),
            (3, 184, "DebugModeDisableMode"),
        ]
        for idx, expect, name in items:
            for _ in range(idx + 1):
                keys.press(m2, "down", 120)
                m2.run(ms=300)
            keys.press(m2, "right", 120)
            r = m2.run(ms=1000, until=r"New Mode Id \d+$")
            print(f"  ok  Mode 91 line {idx} -> Mode {expect} ({name})", flush=True)
            assert f"New Mode Id {expect}" in r, f"line {idx}: expected {expect}, got {r}"
            m2.run(ms=350)
            if idx < len(items) - 1:
                keys.press(m2, "menu", 120)
                rb = m2.run(ms=1000, until=r"New Mode Id 91$")
                assert "New Mode Id 91" in rb, f"MENU from {expect} did not return to 91: {rb}"
                m2.run(ms=450)

    print("ok: Mode 91 (hidden MENU Tab 4) -> Modes 183, 182, 185, 184 all verified")


if __name__ == "__main__":
    main()
