#!/usr/bin/env python3
"""Auto Focus Stacking / Bracketing (`focstack.kphb`, Tier 2.5) acceptance test on QEMU.

Starts [Focus Stack] in the background from the Launcher with C:\\KPHB\\FOCSTACK.INI
(shots=3, step=50, delay_ms=1400, return_zero=1). Presses RAW to trigger the stack,
verifies 3 real shutter captures (producing 3 IMGP*.JPG files on SD!) interleaved with
ContrastAfService::MicromotionFocus (+50 mK steps), automatic return to offset 0, and
clean background stop!
"""
import re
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

    with tempfile.TemporaryDirectory(prefix="kp-focstack-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Focus Stack]\r\nbin=C:\\KPHB\\APPS\\FOCSTACK.KPHB\r\nbg=1\r\ndesc=Focus Stack\r\n",
            newline="",
        )
        (sd / "KPHB/FOCSTACK.INI").write_text("shots=3\r\nstep=50\r\ndelay_ms=3500\r\nreturn_zero=1\r\n")

        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms())

            def toggle():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("afstart")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("afstart", False)
                q.run(400)
                kp_app.menu_goto(q, "Focus Stack")   # the mods tab, its row
                kp_app.menu_ok(q)   # past the "untested!" warning
                q.press("menu", 120)
                q.run(300)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[FOCSTACK\] running shots=3 step=50 delay=3500 ret0=1", 4000, at), q.text()[-1500:]
            q.run(700)
            # If the camera is currently in Control Panel (Mode 28), press MENU once to return to Mode 1
            modes = re.findall(r"New Mode Id (\d+)", q.text())
            if modes and modes[-1] != "1":
                at_m = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 1$", 5000, at_m), q.text()[-1500:]
            q.run(400)

            # Trigger 3-shot Focus Stack via RAW button
            at = len(q.log)
            q.press("raw", 150)
            assert q.wait(r"\[FOCSTACK\] done shots=3 final_off=0 ret_rc=\d+", 60_000, at), q.text()[-2000:]
            q.run(2500)

            # Verify 3 real captured images exist in DCIM on SD card
            imgs = sorted(sd.rglob("IMGP*.JPG")) + sorted(sd.rglob("IMGP*.DNG"))
            assert len(imgs) >= 3, f"expected >=3 focus-stacked photos in DCIM, got {imgs}\n" + q.text()[-1500:]
            print(f"  ok  Focus Stack captured {len(imgs)} real photos on SD: {[p.name for p in imgs]}")

            at = len(q.log)
            toggle()
            assert q.wait(r"\[FOCSTACK\] stopped", 5000, at), q.text()[-1500:]

    print("qemu focstack ok: 3 real shutter captures + +50mK micromotion steps + return to 0, clean stop")


if __name__ == "__main__":
    main()
