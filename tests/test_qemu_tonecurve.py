#!/usr/bin/env python3
"""Live View Tone Curve overlay (`tonecurve.kphb`, backported from K-3 III v1.31 ToneCurveView) on QEMU.

Starts [Tone Curve] in the background from the Launcher menu, enters Live View with a
test video source, verifies OSD0 activates and renders the live curve, hides outside
Live View, and stops cleanly from the menu.
"""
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


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return

    with tempfile.TemporaryDirectory(prefix="kp-tonecurve-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Tone Curve]\r\nbin=C:\\KPHB\\APPS\\TONECURV.KPHB\r\nbg=1\r\ndesc=Tone Curve\r\n",
            newline="",
        )
        clip = Path(td) / "clip.mp4"
        subprocess.run(
            ["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=640x480:rate=30",
             "-t", "15", "-pix_fmt", "yuv420p", str(clip)],
            check=True,
        )
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            reg = lambda off: int(q.qmp.hmp(f"xp /1wx {OSD0 + off:#x}").split(":")[1], 16)  # noqa: E731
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
                kp_app.menu_goto(q, "Tone Curve")   # the mods tab, its row
                for k in ("ok", "menu"):
                    q.press(k, 120)
                    q.run(300)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[TONECURVE\] running", 3000, at), q.text()[-1500:]
            q.run(700)
            q.press("menu", 150)
            q.run(700)

            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[TONECURVE\] drawn 5 frames mode=", 8000, at), q.text()[-1500:]
            q.run(300)
            assert reg(0x540) & 1 and (reg(0x100) & 3) == 3, "OSD0 not active in live view"

            ours = reg(0x440)
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(600)
            assert not (reg(0x540) & 1 and reg(0x440) == ours), "Tone Curve stayed on outside live view"

            at = len(q.log)
            toggle()
            assert q.wait(r"\[TONECURVE\] stopped", 5000, at), q.text()[-1500:]

    print("qemu tonecurve ok: live curve rendered on OSD0 in LV, hidden outside, cleanly stopped")


if __name__ == "__main__":
    main()
