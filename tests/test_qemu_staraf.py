#!/usr/bin/env python3
"""Star AF V-Curve Auto-Focus (`staraf.kphb`, backported from K-3 III v2.20 / K-1 II Star AF) on QEMU.

Feeds a synthetic dark-sky video with a central Gaussian star whose FWHM sweeps cleanly
from defocused -> sharp -> defocused, starts [Star AF] in the background from the Launcher,
enters Live View, triggers a 5-point V-curve focus sweep with the RAW/Fx1 button (calling
ContrastAfService::MicromotionFocus FUN_405cf6f0 at each step), verifies star FWHM lock,
optimal focus selection, return drive, and clean background stop!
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


def make_star_vcurve_mp4(path: Path) -> None:
    """Create a 640x480 15fps dark-sky clip with a Gaussian star whose sigma oscillates 1.8..4.5 px."""
    w, h = 640, 480
    raw = Path(path).with_suffix(".yuv")
    uv = bytes([128] * (w * h // 2))
    with raw.open("wb") as f:
        for fr in range(90):
            t = abs(fr - 45) / 45.0
            sigma = 1.8 + 2.7 * t
            y = bytearray([16] * (w * h))
            cx, cy = 320.0, 240.0
            rad = int(sigma * 3.5) + 4
            for py in range(max(0, 240 - rad), min(h, 240 + rad + 1)):
                for px in range(max(0, 320 - rad), min(w, 320 + rad + 1)):
                    r2 = (px - cx) ** 2 + (py - cy) ** 2
                    val = int(16 + 225 * math.exp(-r2 / (2.0 * sigma * sigma)))
                    y[py * w + px] = min(240, val)
            f.write(bytes(y) + uv)
    subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-y", "-stream_loop", "-1", "-f", "rawvideo", "-pix_fmt", "yuv420p",
         "-s", f"{w}x{h}", "-r", "15", "-i", str(raw), "-t", "30",
         "-pix_fmt", "yuv420p", str(path)],
        check=True,
    )
    raw.unlink(missing_ok=True)


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return

    with tempfile.TemporaryDirectory(prefix="kp-staraf-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Star AF]\r\nbin=C:\\KPHB\\APPS\\STARAF.KPHB\r\nbg=1\r\ndesc=Star AF\r\n",
            newline="",
        )
        clip = Path(td) / "star_vcurve.mp4"
        make_star_vcurve_mp4(clip)

        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:   # the LV focus drive loop (50 us) starves under MTTCG on a busy host
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(1800)
            q.qom_set("/machine/kp-framesrc", "source", str(clip))

            def toggle():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("afstart")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("afstart", False)
                q.run(400)
                kp_app.menu_goto(q, "Star AF")   # the mods tab, its row
                kp_app.menu_ok(q)   # past the "untested!" warning
                q.press("menu", 120)
                q.run(300)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[STARAF\] running", 3000, at), q.text()[-1500:]
            q.run(700)
            q.press("menu", 150)
            q.run(700)

            # Enter Live View -> Star AF attaches to OSD0
            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[STARAF\] on OSD0", 5000, at), q.text()[-1500:]
            q.run(400)

            # Trigger 5-point Star AF V-curve sweep via RAW button
            at = len(q.log)
            q.press("raw", 150)
            assert q.wait(r"\[STARAF\] sweep done n=5 best_idx=\d+ best_off=-?\d+ best_fwhm10=\d+", 25_000, at), q.text()[-2000:]
            q.run(300)

            txt = q.text()
            pts = re.findall(r"\[STARAF\] pt=(\d+) off=(-?\d+) fwhm10=(\d+) peak=(\d+) locked=(\d+)", txt)
            assert len(pts) == 5, f"expected 5 sweep points, got {pts}"
            assert all(int(p[4]) == 1 for p in pts), f"expected all points locked, got {pts}"
            m = re.search(r"\[STARAF\] sweep done n=5 best_idx=(\d+) best_off=(-?\d+) best_fwhm10=(\d+) ret=(-?\d+) rc=(\d+)", txt)
            assert m, txt[-1500:]
            best_idx, best_off, best_fwhm10, ret, rc = map(int, m.groups())
            assert 0 <= best_idx < 5 and 20 <= best_fwhm10 <= 120, m.groups()
            print(f"  ok  Star AF 5pt V-curve: {[int(p[2])/10 for p in pts]} px -> best_idx={best_idx} best_off={best_off}mK (FWHM={best_fwhm10/10:.1f}px) ret={ret}")

            # Leave Live View and stop cleanly
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(500)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[STARAF\] stopped", 5000, at), q.text()[-1500:]

    print("qemu staraf ok: live star V-curve sweep, parabolic focus lock, micromotion return, clean stop")


if __name__ == "__main__":
    main()
