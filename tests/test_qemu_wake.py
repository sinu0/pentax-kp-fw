"""Auto power off and wake-up on the `kp` machine (real time: the firmware powers off after its default 1 minute).

The DC calls TriggerShutDown(1), waits for the PPU handshake line, and cuts the supply: the LCD goes black. A key press
(here INFO, then the shutter half press) must boot the camera again to the status screen, as the RX113 does on the camera.
Run: .venv/bin/python -I tests/test_qemu_wake.py
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402

BOOT = r"New Mode Id 1$"


def bright(q, path):
    q.screendump(str(path))
    _, _, pixels, palette = png.read(path)
    if palette:
        pixels = b"".join(bytes(palette[i]) for i in pixels)
    return max(max(pixels[i:i + 3]) for i in range(0, len(pixels), 4))  # RGBA


def main():
    if not QEMU.exists():
        raise SystemExit(f"{QEMU} is missing: run tools/qemu/build.sh")
    with tempfile.TemporaryDirectory() as tmp, Session() as q:
        shot = Path(tmp) / "s.png"
        assert q.wait(BOOT, 15000), "no boot"
        at = len(q.log)
        for wake in ("info", "sws"):
            assert q.wait(r"Good-bye", 80000, skip=at, turbo=True), "no auto power off after 80 s"
            q.run(2000)
            assert bright(q, shot) == 0, "LCD not black after power off"
            at = n = len(q.log)
            q.press(wake, 300)
            assert q.wait(BOOT, 20000, skip=n), f"{wake}: the camera did not boot again"
            q.run(2500)
            assert bright(q, shot) > 100, f"{wake}: LCD still black after wake"
            print(f"{wake}: woke")
    print("ok")


if __name__ == "__main__":
    main()
