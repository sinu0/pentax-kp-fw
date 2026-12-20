#!/usr/bin/env python3
"""Live View Star FWHM overlay (`starfwhm.kphb`, backported from K-3 III v2.20 / K-1 II AstroCalcFwhm) on QEMU.

Feeds a synthetic dark sky with a bright Gaussian star at the center via kp-framesrc,
starts [Star FWHM] in the background from the Launcher menu, enters Live View, verifies
accurate star lock + measured FWHM + OSD0 overlay, hides outside Live View, and stops cleanly.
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

OSD0 = 0x200C6000


def make_star_mp4(path: Path) -> None:
    """Create a 640x480 dark-sky video with a sharp Gaussian star (sigma=2.5 px -> FWHM ~ 5.9 px) at (320,240)."""
    w, h = 640, 480
    # Generate single YUV420p frame and encode 15 s via ffmpeg
    y = bytearray([16] * (w * h))
    cx, cy, sigma = 320.0, 240.0, 2.5
    for py in range(210, 270):
        for px in range(290, 350):
            r2 = (px - cx) ** 2 + (py - cy) ** 2
            val = int(16 + 225 * math.exp(-r2 / (2.0 * sigma * sigma)))
            y[py * w + px] = min(240, val)
    uv = bytes([128] * (w * h // 2))
    raw = Path(path).with_suffix(".yuv")
    raw.write_bytes(bytes(y) + uv)
    subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-y", "-stream_loop", "-1", "-f", "rawvideo", "-pix_fmt", "yuv420p",
         "-s", f"{w}x{h}", "-r", "15", "-i", str(raw), "-t", "15",
         "-pix_fmt", "yuv420p", str(path)],
        check=True,
    )
    raw.unlink(missing_ok=True)


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return

    with tempfile.TemporaryDirectory(prefix="kp-starfwhm-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        # Put Star FWHM first in APPS.INI for direct launch testing
        (sd / "KPHB/APPS.INI").write_text(
            "[Star full width half max]\r\nbin=C:\\KPHB\\APPS\\STARFWHM.KPHB\r\nbg=1\r\ndesc=Star FWHM\r\n",
            newline="",
        )
        clip = Path(td) / "star.mp4"
        make_star_mp4(clip)

        with Session(sdcard=sd, root=root, lens="kaf") as q:
            reg = lambda off: int(q.qmp.hmp(f"xp /1wx {OSD0 + off:#x}").split(":")[1], 16)  # noqa: E731
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(1800)
            q.qom_set("/machine/kp-framesrc", "source", str(clip))

            def toggle_starfwhm():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("afstart")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("afstart", False)
                q.run(400)
                kp_app.menu_goto(q, "Star full width half max")   # the mods tab, its row
                for k in ("ok", "menu"):
                    q.press(k, 120)
                    q.run(300)

            at = len(q.log)
            toggle_starfwhm()
            assert q.wait(r"\[STARFWHM\] running", 3000, at), q.text()[-1500:]
            q.run(700)
            q.press("menu", 150)  # close control panel opened by GREEN + AF
            q.run(700)

            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[STARFWHM\] lock xy=\(\d+,\d+\) peak=\d+ bg=\d+ fwhm10=\d+", 8000, at), q.text()[-1500:]
            q.run(300)
            assert reg(0x540) & 1 and (reg(0x100) & 3) == 3, "OSD0 not active in live view"
            m = re.search(r"\[STARFWHM\] lock xy=\((\d+),(\d+)\) peak=(\d+) bg=(\d+) fwhm10=(\d+) best10=(\d+)", q.text())
            assert m, q.text()[-1000:]
            px, py, peak, bg, fwhm10, best10 = map(int, m.groups())
            assert peak > 200 and bg < 40 and 30 <= fwhm10 <= 90, (px, py, peak, bg, fwhm10)
            print(f"  ok  Star locked at ({px},{py}) peak={peak} bg={bg} FWHM={fwhm10/10:.1f}px (best={best10/10:.1f}px)")

            # Leave live view -> overlay hides
            ours = reg(0x440)
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(600)
            assert not (reg(0x540) & 1 and reg(0x440) == ours), "Star FWHM stayed on outside live view"

            # Stop background app from menu
            at = len(q.log)
            toggle_starfwhm()
            assert q.wait(r"\[STARFWHM\] stopped", 5000, at), q.text()[-1500:]

    print("qemu starfwhm ok: star detected, FWHM measured, OSD0 shown in LV, hidden outside, cleanly stopped")


if __name__ == "__main__":
    main()
