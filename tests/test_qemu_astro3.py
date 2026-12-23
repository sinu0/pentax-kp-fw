#!/usr/bin/env python3
"""Astrotracer Type 3 GPS-less Optical Star Tracking (`astro3.kphb`) acceptance test on QEMU.

Feeds a synthetic dark-sky video with a bright star drifting linearly at a known velocity
(+10 px/s X, -5 px/s Y in 640x480 source space), starts [AstroTracer T3] in the background
from the Launcher, enters Live View, triggers the 3-second optical calibration via RAW,
verifies accurate signed drift vector measurement (vx > 0, vy < 0), SR sensor-plane velocity
calculation (um/s), C:\\KPHB\\ASTRO3.CSV export, and clean background stop!
"""
import math
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def make_drifting_star_mp4(path: Path) -> None:
    """Create a 640x480 15fps clip (16s) with a bright Gaussian star drifting (+10, -5) px/s."""
    w, h = 640, 480
    raw = Path(path).with_suffix(".yuv")
    uv = bytes([128] * (w * h // 2))
    fps = 15
    with raw.open("wb") as f:
        for fr in range(fps * 16):
            t = fr / fps
            cx = 220.0 + 10.0 * t   # drifts right: 220 -> 380
            cy = 290.0 - 5.0 * t    # drifts up:    290 -> 210
            y = bytearray([16] * (w * h))
            sigma = 2.4
            ix, iy = int(round(cx)), int(round(cy))
            for py in range(max(0, iy - 12), min(h, iy + 13)):
                for px in range(max(0, ix - 12), min(w, ix + 13)):
                    r2 = (px - cx) ** 2 + (py - cy) ** 2
                    val = int(16 + 228 * math.exp(-r2 / (2.0 * sigma * sigma)))
                    y[py * w + px] = min(240, val)
            f.write(bytes(y) + uv)
    subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "yuv420p",
         "-s", f"{w}x{h}", "-r", str(fps), "-i", str(raw),
         "-pix_fmt", "yuv420p", str(path)],
        check=True,
    )
    raw.unlink(missing_ok=True)


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return

    with tempfile.TemporaryDirectory(prefix="kp-astro3-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[AstroTracer T3]\r\nbin=C:\\KPHB\\APPS\\ASTRO3.KPHB\r\nbg=1\r\ndesc=AstroTracer T3\r\n",
            newline="",
        )
        clip = Path(td) / "drifting_star.mp4"
        make_drifting_star_mp4(clip)

        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(1800)
            q.qom_set("/machine/kp-framesrc", "source", str(clip))

            def toggle():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 120)   # starts or stops it and closes the launcher
                q.run(1000)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[ASTRO3\] running", 3000, at), q.text()[-1500:]
            q.run(700)

            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[ASTRO3\] on OSD0", 5000, at), q.text()[-1500:]
            q.run(400)

            # Trigger 3-second optical star drift calibration via RAW
            at = len(q.log)
            q.hold("raw")   # until the app acts on it: on a busy host a 150 ms tap fell between two of its polls
            assert q.wait(r"\[ASTRO3\] cal start ", 10_000, at), q.text()[-2000:]
            q.hold("raw", False)
            assert q.wait(r"\[ASTRO3\] cal done ", 15_000, at), q.text()[-2000:]
            q.run(300)

            m = re.search(
                r"\[ASTRO3\] cal done dt_ms=(\d+) dx100=(-?\d+) dy100=(-?\d+) "
                r"vx_px100s=(-?\d+) vy_px100s=(-?\d+) vx_um10s=(-?\d+) vy_um10s=(-?\d+) max_s=(\d+)",
                q.text(),
            )
            assert m, q.text()[-1500:]
            dt_ms, dx100, dy100, vx_px, vy_px, vx_um, vy_um, max_s = map(int, m.groups())
            # Star drifts right (+X) and up (-Y)
            assert dt_ms >= 2000 and vx_px > 400 and vy_px < -150, m.groups()
            assert vx_um > 1000 and vy_um < -400 and 1 <= max_s <= 300, m.groups()
            csv_path = sd / "KPHB/ASTRO3.CSV"
            assert csv_path.exists(), "ASTRO3.CSV not written"
            csv_txt = csv_path.read_text()
            assert "t_sec,sr_x_um,sr_y_um" in csv_txt and "1," in csv_txt, csv_txt
            print(f"  ok  Optical drift calibrated: v=({vx_px/100:+.2f}, {vy_px/100:+.2f}) px/s -> SR=({vx_um/10:+.1f}, {vy_um/10:+.1f}) um/s, max_exp={max_s}s")

            # Leave Live View and stop cleanly
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(500)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[ASTRO3\] stopped", 5000, at), q.text()[-1500:]

    print("qemu astro3 ok: GPS-less optical drift measured, SR trajectory CSV exported, clean stop")


if __name__ == "__main__":
    main()
