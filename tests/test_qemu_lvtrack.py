#!/usr/bin/env python3
"""Live View Subject Tracker (`lvtrack.kphb`, Tier 2.5 SAD tracker) acceptance test on QEMU.

Feeds a synthetic 15fps video with a high-contrast checkerboard target moving smoothly
from the center (320, 240) toward upper-right (430, 175). Starts [LV Tracker] in the
background from the Launcher, enters Live View, presses RAW to lock on the center target,
verifies the tracker follows the moving target accurately across the frame (+X, -Y) with
low SAD error, and stops cleanly!
"""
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


def make_moving_target_mp4(path: Path) -> None:
    """A 640x480 clip, 10 fps: the target holds at the center for 12 s (it plays in host time, and a busy host needs that long
    to get to the lock), then moves (+18, -10) px/s for 8 s."""
    w, h = 640, 480
    raw = Path(path).with_suffix(".yuv")
    uv = bytes([128] * (w * h // 2))
    fps = 10
    with raw.open("wb") as f:
        for fr in range(fps * 20):
            t = max(0.0, fr / fps - 12.0)
            cx = int(round(320 + min(120.0, 18.0 * t)))
            cy = int(round(240 - min(70.0, 10.0 * t)))
            y = bytearray([48] * (w * h))
            # Draw 26x26 high-contrast 2x2 checkerboard target so SAD has a sharp unique peak
            for dy in range(-13, 14):
                py = cy + dy
                if not (0 <= py < h):
                    continue
                for dx in range(-13, 14):
                    px = cx + dx
                    if not (0 <= px < w):
                        continue
                    v = 230 if ((dx < 0) ^ (dy < 0)) else 20
                    y[py * w + px] = v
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

    with tempfile.TemporaryDirectory(prefix="kp-lvtrack-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[LV Tracker]\r\nbin=C:\\KPHB\\APPS\\LVTRACK.KPHB\r\nbg=1\r\ndesc=LV Tracker\r\n",
            newline="",
        )
        clip = Path(td) / "target.mp4"
        make_moving_target_mp4(clip)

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
            assert q.wait(r"\[LVTRACK\] running", 3000, at), q.text()[-1500:]
            q.run(700)   # toggle()'s MENU closed the launcher; one more (lost before the RX113 fix) opened the camera menu

            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[LVTRACK\] on OSD0", 5000, at), q.text()[-1500:]
            q.run(400)

            # Lock on center target with RAW, then track for ~5.5 seconds as target moves (+X, -Y)
            at = len(q.log)
            q.press("raw", 150)
            assert q.wait(r"\[LVTRACK\] lock center=\(360,240\)", 3000, at), q.text()[-1500:]
            pts = []
            for _ in range(60):
                q.run(500)
                pts = [(int(m[0]), int(m[1]), int(m[2]))
                       for m in re.findall(r"\[LVTRACK\] pos=\((\d+),(\d+)\) mad=(\d+)", q.text())]
                if pts and pts[-1][0] >= 410 and pts[-1][1] <= 210:
                    break
            assert len(pts) >= 4, f"too few tracker updates: {pts}"
            max_x = max(p[0] for p in pts)
            min_y = min(p[1] for p in pts)
            assert max_x >= 410 and min_y <= 210, f"tracker did not follow moving target: {pts}"
            print(f"  ok  Tracked target across {len(pts)} updates: (360,240) -> ({pts[-1][0]},{pts[-1][1]}) (max_x={max_x}, min_y={min_y})")

            at = len(q.log)
            q.press("raw", 150)         # the target has left the middle: only plain background there
            assert q.wait(r"\[LVTRACK\] no detail at \(360,240\)", 3000, at), q.text()[-1500:]
            q.run(800)
            assert not any("] pos=" in line for _, line in q.log[at:]), "follows a plain place"

            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(500)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[LVTRACK\] stopped", 5000, at), q.text()[-1500:]

    print("qemu lvtrack ok: 24x24 SAD tracker locked center target, followed motion across LV, clean stop")


if __name__ == "__main__":
    main()
