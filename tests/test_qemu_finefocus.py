#!/usr/bin/env python3
"""Fine Focus stepper (`finefocus.kphb`, backported from K-3 III v2.20 / K-1 II Astro Assist) on QEMU.

Launches [Fine Focus] from the zero-flash Launcher menu, changes step size, invokes the
real ContrastAfService micromotion focus call (FUN_405cf6f0) with LEFT/RIGHT and OK zero,
and returns cleanly to the Launcher menu.
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def main():
    if not QEMU.exists():
        print("skip")
        return

    with tempfile.TemporaryDirectory(prefix="kp-finefocus-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Fine Focus]\r\nbin=C:\\KPHB\\APPS\\FINEFOC.KPHB\r\ndesc=Fine Focus\r\n",
            newline="",
        )
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[MENU\] resident", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.hold("green", False)
            q.hold("info", False)
            q.run(400)

            for k in ("right", "right", "down"):   # tab bar: views -> looks -> experimental, then its first row
                q.press(k, 120)
                q.run(200)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[FINEFOCUS\] open", 5000, at), q.text()[-1500:]
            q.run(300)

            # Change step size down (25 -> 50) and nudge FAR (+50)
            q.press("down", 120)
            q.run(250)
            at = len(q.log)
            q.press("right", 150)
            assert q.wait(r"\[FINEFOCUS\] step=50 rc=\d+ net=50", 8000, at), q.text()[-1500:]
            q.run(300)

            # Return to zero (OK -> step=-50 -> net=0)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[FINEFOCUS\] step=-50 rc=\d+ net=0", 8000, at), q.text()[-1500:]
            q.run(300)

            # Exit cleanly back to launcher
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[FINEFOCUS\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from Fine Focus rc=0", 5000, at), q.text()[-1500:]

    print("qemu finefocus ok: stepped +50, returned to 0 via ContrastAfService::MicromotionFocus, clean exit")


if __name__ == "__main__":
    main()
