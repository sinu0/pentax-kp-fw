#!/usr/bin/env python3
"""Fx Button 'While Pressed' (`fxhold.kphb`, backported from K-3 III v2.10) acceptance test on QEMU.

Starts [Fx While Pressed] in the background from the Launcher menu with C:\\KPHB\\FXHOLD.INI
configured for key=raw, preset=spot_meter (0xDA -> 2). Holds RAW, verifies SettingDataService
momentarily switches 0xDA to 2, releases RAW, verifies restoration, and stops cleanly!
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

    with tempfile.TemporaryDirectory(prefix="kp-fxhold-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Fx While Pressed]\r\nbin=C:\\KPHB\\APPS\\FXHOLD.KPHB\r\nbg=1\r\ndesc=Fx Hold\r\n",
            newline="",
        )
        (sd / "KPHB/FXHOLD.INI").write_text("key=raw\r\npreset=spot_meter\r\n")

        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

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
            assert q.wait(r"\[FXHOLD\] running key=0x0a setting=0xda hold=2", 4000, at), q.text()[-1500:]
            q.run(400)

            # Hold RAW (Fx1) -> switches 0xDA to 2 (Spot metering)
            at = len(q.log)
            q.hold("raw", True)
            assert q.wait(r"\[FXHOLD\] active: set 0xda=2 \(saved=\d+\)", 3000, at), q.text()[-1500:]
            q.run(200)

            # Release RAW -> restores original metering mode!
            at = len(q.log)
            q.hold("raw", False)
            assert q.wait(r"\[FXHOLD\] released: restored 0xda=\d+", 3000, at), q.text()[-1500:]
            q.run(300)

            # Mode dial turned to U1 while RAW is held: P gets its value back, U1 keeps its own
            def metering(slot):   # the shared settings store (docs/sysparam.md), slot 0 = P, 2 = U1
                return int(q.qmp.hmp(f"xp /1bx {0x410844AC + 0x97A + slot * 0x70E + 0xDA:#x}").split(":")[1], 16)
            before = metering(0), metering(2)
            assert before[0] != 2, before
            at = len(q.log)
            q.hold("raw", True)
            assert q.wait(r"\[FXHOLD\] active: set 0xda=2", 3000, at), q.text()[-1500:]
            q.qom_set("/machine/kp-keys", "dial", 2)
            q.run(1000)
            assert (metering(0), metering(2)) == (2, before[1])
            q.hold("raw", False)
            assert q.wait(r"\[FXHOLD\] released: restored 0xda=\d+", 3000, at), q.text()[-1500:]
            assert (metering(0), metering(2)) == before, (metering(0), metering(2), before)
            q.qom_set("/machine/kp-keys", "dial", 1)
            q.run(1000)

            # Stop daemon cleanly
            at = len(q.log)
            toggle()
            assert q.wait(r"\[FXHOLD\] stopped", 5000, at), q.text()[-1500:]

            # Power switch off while RAW is held: the setting comes back before the camera saves its settings
            q.run(400)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[FXHOLD\] running", 4000, at), q.text()[-1500:]
            q.run(400)
            q.hold("raw", True)
            assert q.wait(r"\[FXHOLD\] active: set 0xda=2", 3000, at), q.text()[-1500:]
            q.hold("main", False)
            assert q.wait(r"\[FXHOLD\] released: restored 0xda=\d+", 3000, at), q.text()[-1500:]

    print("qemu fxhold ok: RAW hold switched 0xDA->2, release restored original value, clean stop")


if __name__ == "__main__":
    main()
