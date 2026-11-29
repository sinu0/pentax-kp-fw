"""Q2: the QEMU `kp` machine boots to "New Mode Id 1" and its status screen is pixel-identical to the reference
(no lens and `--lens kaf`; skips without a QEMU build).

The reference is the retired Python emulator's `soc run --cores 2 --ms 3000 --png` (the screen is still by then,
decision #38), kept as the SHA-256 of its RGBA pixels (WANT). QEMU runs 1.5 s after the first
"New Mode Id 1" (guest time, never turbo: under KP_TURBO the metering timer ran out and the ISO box changed) and takes a QMP screendump; MTTCG QEMU_STATUS_RUNS times (default 3)
per lens, and once with -icount (3 s of guest time after the line).
The PNG encoders differ (palette vs RGBA), so the pixels are compared, not the files. The one allowance is the
blinking "F --" box of the no-lens screen (a real firmware blink): its pixels are left out of the hash; with a lens the frame is exact.
"""
import hashlib
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.targets.qemu import Session  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
# SHA-256 of the reference RGBA pixels, 720x480 (no lens: without the BLINK box)
WANT = {"none": "adf017829ef9682394e4637e051dae2bdabf48a2b153ac386e879e3136d9b1ab",
        "kaf": "011ae848a031208c283c76b982c1c1868674a90c13350f3e4e599334dcb71326"}


def rgba(path):
    w, h, pixels, palette = png.read(path)
    if palette:
        pixels = b"".join(bytes(palette[i]) for i in pixels)
    return w, h, pixels


BLINK = (499, 75, 623, 117)  # "F --" (top right, no lens) blinks by itself: its phase depends on when the screendump lands


def digest(shot, lens):
    """SHA-256 of the RGBA pixels, without the BLINK box when there is no lens."""
    w, h, px = rgba(shot)
    assert (w, h) == (720, 480), (w, h)
    if lens == "none":
        x0, y0, x1, y1 = BLINK
        px = b"".join(px[4 * w * y:4 * (w * y + x0)] + px[4 * (w * y + x1):4 * w * (y + 1)] if y0 <= y < y1
                      else px[4 * w * y:4 * w * (y + 1)] for y in range(h))
    return hashlib.sha256(px).hexdigest()


def main():
    if not QEMU.exists():
        print("skip")
        return
    runs = int(os.environ.get("QEMU_STATUS_RUNS", 3))
    with tempfile.TemporaryDirectory() as tmp:
        for lens in ("none", "kaf"):
            for i, (mode, after) in enumerate([("mttcg", 1500)] * runs + [("icount", 3000)]):
                shot = Path(tmp) / f"q_{lens}_{i}.png"
                with Session(lens=lens, mode=mode) as q:
                    assert q.wait(r"New Mode Id 1$", 30_000), q.text()[-1500:]
                    q.run(after, turbo=True)
                    q.screendump(shot)
                assert digest(shot, lens) == WANT[lens], f"lens={lens} run {i} {mode}: the screen differs from the reference"
    print(f"ok: {runs} MTTCG runs and 1 icount run per lens, 720x480 pixel-exact (outside the blink box without a lens)")


if __name__ == "__main__":
    main()
