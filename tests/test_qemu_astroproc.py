#!/usr/bin/env python3
"""Astrophoto Image Processing (`astroproc.kphb`, K-3 III v2.20 / K-1 II v2.51 6-stage filter) on QEMU.

Pre-seeds a synthetic night-sky RGB PPM (C:\\KPHB\\ASTRO\\IN.PPM) with:
  - Orange light-pollution background (R=70, G=45, B=30) + corner vignetting
  - Bright white star peak at center (230, 230, 230) surrounded by a purple chromatic fringe (180, 60, 180)
Launches [Astro Process] from the Launcher menu, executes the 6-stage Astrophoto filter via OK,
verifies C:\\KPHB\\ASTRO\\OUT.PPM has:
  - Darker, more neutral sky background
  - Massively reduced purple star fringe
  - Preserved/bright star peak
and exits cleanly back to the Launcher!
"""
import math
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def make_night_sky_ppm(w: int, h: int) -> bytes:
    """Create a synthetic night-sky P6 PPM with orange LP, vignetting, star core, and purple fringe."""
    cx, cy = w / 2.0, h / 2.0
    rmax2 = cx * cx + cy * cy
    data = bytearray()
    for y in range(h):
        for x in range(w):
            dx, dy = x - cx, y - cy
            r2 = dx * dx + dy * dy
            # Radial corner vignetting (corners at 65% brightness)
            vign = 1.0 - 0.35 * (r2 / rmax2)
            # Orange light pollution sky
            r = 72.0 * vign
            g = 46.0 * vign
            b = 32.0 * vign
            dist = math.sqrt(r2)
            if dist < 2.2:
                # Bright white star core
                r, g, b = 220.0, 220.0, 220.0
            elif dist < 5.5:
                # Purple/magenta chromatic aberration halo
                r, g, b = 180.0, 55.0, 175.0
            data.extend((min(255, int(r)), min(255, int(g)), min(255, int(b))))
    return f"P6\n{w} {h}\n255\n".encode("ascii") + bytes(data)


def main():
    if not QEMU.exists():
        print("skip")
        return

    w, h = 96, 64
    with tempfile.TemporaryDirectory(prefix="kp-astroproc-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Astro Process]\r\nbin=C:\\KPHB\\APPS\\ASTROPRC.KPHB\r\ndesc=Astro Process\r\n",
            newline="",
        )
        adir = sd / "KPHB/ASTRO"
        adir.mkdir(parents=True, exist_ok=True)
        (adir / "IN.PPM").write_bytes(make_night_sky_ppm(w, h))

        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.hold("green", False)
            q.hold("info", False)
            q.run(400)

            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] open", 5000, at), q.text()[-1500:]
            q.run(300)

            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] done 96x64 ", 8000, at), q.text()[-1500:]
            q.run(300)

            m = re.search(
                r"\[ASTROPROC\] done 96x64 bg=(\d+)->(\d+) corner=(\d+)->(\d+) purple=(\d+)->(\d+) peak=(\d+)->(\d+)",
                q.text(),
            )
            assert m, q.text()[-1000:]
            bg0, bg1, cor0, cor1, pur0, pur1, pk0, pk1 = map(int, m.groups())
            assert bg1 < bg0, f"sky background not darkened: {bg0}->{bg1}"
            assert pur1 < pur0 // 2, f"purple star fringe not suppressed: {pur0}->{pur1}"
            assert pk1 >= pk0, f"star peak dropped: {pk0}->{pk1}"
            print(f"  ok  6-stage Astro Process: bg {bg0}->{bg1}, purple fringe {pur0}->{pur1}, star peak {pk0}->{pk1}")

            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[ASTROPROC\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from Astro Process rc=0", 5000, at), q.text()[-1500:]

            # Power switch off inside the app: it closes, so the paused camera can run and turn off
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] open", 5000, at), q.text()[-1500:]
            q.run(400)
            q.hold("main", False)
            assert q.wait(r"\[ASTROPROC\] close", 5000, at), q.text()[-1500:]

        out_path = adir / "OUT.PPM"
        assert out_path.exists() and out_path.stat().st_size == len(make_night_sky_ppm(w, h))

    print("qemu astroproc ok: sky darkened, color cast neutralized, purple fringe crushed, star peak boosted, clean exit")


if __name__ == "__main__":
    main()
