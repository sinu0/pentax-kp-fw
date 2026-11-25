"""Q2: the QEMU `kp` machine boots to "New Mode Id 1" and its status screen is pixel-identical to the Python emulator's
(no lens and `--lens kaf`; skips without a QEMU build).

The reference is `soc run --cores 2 --ms 3000 --png` (the screen is still by then). QEMU runs 1.5 s after the first
"New Mode Id 1" and takes a QMP screendump; MTTCG QEMU_STATUS_RUNS times (default 3) per lens, and once `--single`
with -icount (deterministic; 3 s after the line, in host time, as it runs slower than real time).
The PNG encoders differ (palette vs RGBA), so the pixels are compared, not the files. No tolerance is needed.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]
ICOUNT = ("--single", "--qemu-arg=-icount", "--qemu-arg=shift=0,sleep=off")


def rgba(path):
    w, h, pixels, palette = png.read(path)
    if palette:
        pixels = b"".join(bytes(palette[i]) for i in pixels)
    return w, h, pixels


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
            for i, (mode, after) in enumerate([((), 1500)] * runs + [(ICOUNT, 3000)]):
                shot = Path(tmp) / f"q_{lens}_{i}.png"
                out = subprocess.run([*KPEMU, "qemu", "run", "--ms", "30000", "--until", r"New Mode Id 1$", "--after", str(after),
                                      "--lens", lens, "--screendump", str(shot), *mode],
                                     capture_output=True, text=True, timeout=120).stdout
                assert "stop: log:" in out, out[-1500:]
                got = rgba(shot)
                assert got == want, f"lens={lens} run {i} {' '.join(mode) or 'mttcg'}: " \
                    f"{sum(a != b for a, b in zip(got[2], want[2])) // 4} pixels differ (images in {tmp})"
    print(f"ok: {runs} MTTCG runs and 1 icount run per lens, 720x480 pixel-exact")


if __name__ == "__main__":
    main()
