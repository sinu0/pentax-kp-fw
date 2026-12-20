#!/usr/bin/env python3
"""AF Point Memory for H/V Composition (`afhv.kphb`, backported from K-3 III) acceptance test on QEMU.

Pre-seeds C:\\KPHB\\AFHV.BIN with distinct saved OVF AF points for Landscape (pt=14),
Portrait CW (pt=7, area=2), and Portrait CCW (pt=21, area=3). Starts [AF Point H/V] from
the Launcher, simulates rotating the camera by updating AutoHorizontalInformationService's
orientation bytes via the camera's built-in Shell (`SYS_mb`), verifies debounced
SettingDataService 0xA4 / 0xA1 save+restore across 0->1->2->0, and stops cleanly!
"""
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402


def main():
    if not QEMU.exists():
        print("skip")
        return

    with tempfile.TemporaryDirectory(prefix="kp-afhv-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        (sd / "KPHB/APPS.INI").write_text(
            "[AF Point H/V]\r\nbin=C:\\KPHB\\APPS\\AFHV.KPHB\r\nbg=1\r\ndesc=AF Point H/V\r\n",
            newline="",
        )
        # Pre-seed C:\KPHB\AFHV.BIN: magic="AFHV", pt=[14, 7, 21], area=[1, 2, 3], valid=[1, 1, 1]
        afhv_bin = struct.pack("<I3B3B3B3B", 0x56484641, 14, 7, 21, 1, 2, 3, 1, 1, 1, 0, 0, 0)
        (sd / "KPHB/AFHV.BIN").write_bytes(afhv_bin)

        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            def toggle():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("afstart")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("afstart", False)
                q.run(400)
                kp_app.menu_goto(q, "AF Point H/V")   # the mods tab, its row
                for k in ("ok", "menu"):
                    q.press(k, 120)
                    q.run(300)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[AFHV\] running svc=0x[0-9a-f]+ s0=0x[0-9a-f]+ s1=0x[0-9a-f]+", 4000, at), q.text()[-1500:]
            m = re.search(r"\[AFHV\] running svc=0x([0-9a-f]+) s0=0x([0-9a-f]+) s1=0x([0-9a-f]+) orient=(\d+) pt=(\d+) area=(\d+)", q.text())
            assert m, q.text()[-1000:]
            svc, s0, s1 = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)
            init_pt, init_area = int(m.group(5)), int(m.group(6))
            assert svc > 0x40000000 and s0 > 0x40000000 and s1 > 0x40000000

            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                def set_orient(raw_val: int):
                    # turn the camera with the accelerometer knob (docs/soc.md "Accelerometer: model": the sensor sits at
                    # 45 degrees; orientation 1 = level, 3 = gravity -X, 4 = +X); since 2026-11-28 the CC writes the
                    # orientation from the sensor, so a poke into the service's slots no longer holds
                    q.qom_set("/machine", "level", {1: "-707,-707,0", 3: "-707,707,0", 4: "707,-707,0"}[raw_val])
                    q.run(1000)

                # Rotate Landscape (0) -> Portrait CW (raw=3, bucket=1) -> loads pt=7, area=2
                at = len(q.log)
                set_orient(3)
                assert q.wait(
                    rf"\[AFHV\] orient 0->1 saved\(pt={init_pt},area={init_area}\) loaded\(pt=7,area=2\)",
                    4000, at,
                ), q.text()[-1500:]

                # Rotate Portrait CW (1) -> Portrait CCW (raw=4, bucket=2) -> loads pt=21, area=3
                at = len(q.log)
                set_orient(4)
                assert q.wait(
                    r"\[AFHV\] orient 1->2 saved\(pt=7,area=2\) loaded\(pt=21,area=3\)",
                    4000, at,
                ), q.text()[-1500:]

                # Rotate Portrait CCW (2) -> Landscape (raw=1, bucket=0) -> restores init_pt, init_area
                at = len(q.log)
                set_orient(1)
                assert q.wait(
                    rf"\[AFHV\] orient 2->0 saved\(pt=21,area=3\) loaded\(pt={init_pt},area={init_area}\)",
                    4000, at,
                ), q.text()[-1500:]

            # Stop daemon cleanly
            at = len(q.log)
            toggle()
            assert q.wait(r"\[AFHV\] stopped", 5000, at), q.text()[-1500:]

    print(f"qemu afhv ok: orient 0->1 (pt=7) -> 2 (pt=21) -> 0 (restored pt={init_pt}), persisted AFHV.BIN, clean stop")


if __name__ == "__main__":
    main()
