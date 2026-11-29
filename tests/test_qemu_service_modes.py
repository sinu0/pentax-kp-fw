"""QEMU: the hidden MENU Tab 4 (Mode 91 / 0x5b) and the service modes 182..185.

Boot 1 (card door open, C:\\00078380.581 = "[DEBUG_MODE EN]" and C:\\DEVELOP.MOD = Key A) enables the persistent DEBUG_MODE in
the NAND sector store (`-machine kp,flash=FILE`). Boot 2 (door closed, empty card) opens MENU -> front dial left twice
(Mode 87, then 91) and each line of Mode 91 leads to its service mode: 0 -> 183 CapSysTestMode, 1 -> 182 AfTestMode,
2 -> 185 BvLightSourceAdjustMode, 3 -> 184 DebugModeDisableMode. Skips without a QEMU build."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")
KEYS = "/machine/kp-keys"
ITEMS = [(0, 183, "CapSysTestMode"), (1, 182, "AfTestMode"), (2, 185, "BvLightSourceAdjustMode"), (3, 184, "DebugModeDisableMode")]


def mode(q, n, ms=2000):
    assert q.wait(rf"New Mode Id {n}$", ms), f"no Mode {n}: {q.text()[-800:]}"
    q.run(400)


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with tempfile.TemporaryDirectory(dir=None) as td:
        td = Path(td)
        flash, sd1, sd2 = td / "flash.bin", td / "sd1", td / "sd2"
        sd1.mkdir(), sd2.mkdir()
        (sd1 / "00078380.581").write_text("[DEBUG_MODE EN]\r\n")
        (sd1 / "DEVELOP.MOD").write_bytes(DEVELOP_KEY_A)
        args = ["-machine", f"kp,flash={flash}"]
        with Session(sdcard=sd2, lens="kaf", args=args) as q:   # prime: on an empty store the first boot writes the default records
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(5000)
        primed = flash.read_bytes()
        with Session(sdcard=sd1, lens="kaf", args=args) as q:
            q.qom_set(KEYS, "door-open", 1)
            q.run(6000)
        assert flash.read_bytes() != primed, "CAMERA_MODE not flushed to flash"

        with Session(sdcard=sd2, lens="kaf", args=args) as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700)
            q.press("menu", 120)
            mode(q, 74, 3000)
            q.qom_set(KEYS, "turn-fd", -1)
            mode(q, 87)
            q.qom_set(KEYS, "turn-fd", -1)
            mode(q, 91)
            for idx, expect, name in ITEMS:   # focus starts on the tab bar each time Mode 91 is entered
                for _ in range(idx + 1):
                    q.press("down", 120)
                    q.run(300)
                at = len(q.log)
                q.press("right", 120)
                assert q.wait(rf"New Mode Id {expect}$", 2000, skip=at), \
                    f"line {idx}: expected Mode {expect} ({name}); got {[l for _, l in q.log[at:] if 'Mode Id' in l]}"
                q.run(1000)   # the mode needs a moment before it takes MENU
                if idx < len(ITEMS) - 1:
                    at = len(q.log)
                    q.press("menu", 120)
                    assert q.wait(r"New Mode Id 91$", 2000, skip=at), f"MENU from {expect} did not return to 91"
                    q.run(450)
    print("ok")


if __name__ == "__main__":
    main()
