"""Q2: the QEMU `kp` machine boots to "New Mode Id 1" and its status screen is pixel-identical to the Python emulator's
(no lens and `--lens kaf`; skips without a QEMU build).

The reference is `soc run --cores 2 --ms 3000 --png` (the screen is still by then). QEMU runs 1.5 s after the first
"New Mode Id 1" (guest time, never turbo: under KP_TURBO the metering timer ran out and the ISO box changed) and takes a QMP screendump; MTTCG QEMU_STATUS_RUNS times (default 3)
per lens, and once with -icount (3 s of guest time after the line).
The PNG encoders differ (palette vs RGBA), so the pixels are compared, not the files. The one allowance is the
blinking "F --" box of the no-lens screen (a real firmware blink, see same_frame); with a lens the frame is exact.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.targets.qemu import Session  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]


def rgba(path):
    w, h, pixels, palette = png.read(path)
    if palette:
        pixels = b"".join(bytes(palette[i]) for i in pixels)
    return w, h, pixels


BLINK = (499, 75, 623, 117)  # "F --" (top right, no lens) blinks by itself, as tests/test_soc_lens_dials.py notes


def same_frame(got, want):
    """Equal pixels, except inside the blinking "F --" box (no lens only): the firmware blinks it, so its phase
    depends on when the screendump lands. The Python reference is dumped at a fixed guest time, QEMU's at a
    host time that a loaded machine shifts."""
    w, (x0, y0, x1, y1) = want[0], BLINK
    outside = lambda i: not (x0 <= i // 4 % w < x1 and y0 <= i // 4 // w < y1)
    return got[:2] == want[:2] and all(a == b for i, (a, b) in enumerate(zip(got[2], want[2])) if outside(i))


def main():
    if not QEMU.exists():
        print("skip")
        return
    runs = int(os.environ.get("QEMU_STATUS_RUNS", 3))
    with tempfile.TemporaryDirectory() as tmp:
        for lens in ("none", "kaf"):
            ref = Path(tmp) / f"py_{lens}.png"
            subprocess.run([*KPEMU, "soc", "run", "--cores", "2", "--ms", "3000", "--quiet", "--set", f"lens={lens}",
                            "--png", str(ref)], check=True, capture_output=True, timeout=300)
            want = rgba(ref)
            assert want[:2] == (720, 480), want[:2]
            for i, (mode, after) in enumerate([("mttcg", 1500)] * runs + [("icount", 3000)]):
                shot = Path(tmp) / f"q_{lens}_{i}.png"
                with Session(lens=lens, mode=mode) as q:
                    assert q.wait(r"New Mode Id 1$", 30_000), q.text()[-1500:]
                    q.run(after, turbo=True)
                    q.screendump(shot)
                got = rgba(shot)
                assert same_frame(got, want) if lens == "none" else got == want, f"lens={lens} run {i} {mode}: " \
                    f"{sum(a != b for a, b in zip(got[2], want[2])) // 4} pixels differ (images in {tmp})"
    print(f"ok: {runs} MTTCG runs and 1 icount run per lens, 720x480 pixel-exact (outside the blink box without a lens)")


if __name__ == "__main__":
    main()
