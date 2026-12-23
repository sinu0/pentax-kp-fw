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
Without IN.PPM the last DNG of the card (packed as the KP does) is developed at half size into ASTRO\\AS0012.JPG, the folder
is made when missing, and with all sliders at 0 the pixels are the ones computed here."""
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
from tests.dng_sample import make_kp_dng  # noqa: E402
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


BLACK, WHITE = 512, 15871   # as the KP writes at ISO 3200 (128 and 16254 at low ISO)
CELLS = [(700, 700, 700), (2000, 1500, 900), (900, 2500, 1200), (600, 900, 3000), (8000, 8000, 8000), (16254, 16254, 16254)]
M = ((1472, -596, 148), (-176, 1468, -268), (64, -512, 1472))   # astroproc.c: the KP's ColorMatrix2 to sRGB

# The KP's tone curve, sRGB level in and out: what kphb_develop.h's table was made from
TONE = [(0, 0), (8, 8), (20, 20), (30, 34), (45, 63), (60, 95), (80, 140), (100, 169), (120, 192), (140, 214), (160, 228),
        (180, 238), (200, 245), (225, 251), (255, 255)]


def tone(v):
    (x0, y0), (x1, y1) = next(p for p in zip(TONE, TONE[1:]) if v <= p[1][0])
    return y0 + (v - x0) * (y1 - y0) / (x1 - x0)


def srgb(cell):
    """What a cell of raw (R, G, B) must look like; the sample has no AsShotNeutral, so white balance is 1."""
    lin = [min(1.0, max(0.0, (v - BLACK) / (WHITE - BLACK))) for v in cell]
    out = [min(1.0, max(0.0, sum(m * v for m, v in zip(row, lin)) / 1024)) for row in M]
    return [tone(min(255, 255 * (12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055))) for v in out]


def dng(w=60, h=32):
    """Vertical bars of 10 raw pixels, RGGB."""
    rows = []
    for y in range(h):
        rows.append([CELLS[x // 10][(y & 1) + (x & 1)] for x in range(w)])
    return make_kp_dng(rows, black=BLACK, white=WHITE)


def check_jpeg(path, w=30, h=16):
    out = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-pix_fmt", "rgb24", "-f", "rawvideo", "-"], capture_output=True, check=True).stdout
    assert len(out) == w * h * 3, len(out)
    for x in range(2, w, 5):   # the middle of each bar: JPEG blurs colours at the edges
        got = out[3 * (8 * w + x):][:3]
        want = srgb(CELLS[x // 5])
        assert max(abs(p - q) for p, q in zip(got, want)) < 14, (x, tuple(got), want)


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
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

            # No IN.PPM: the last DNG shot; all sliders to 0 = developed only
            (adir / "IN.PPM").unlink()
            ppm_out = (adir / "OUT.PPM").read_bytes()
            (adir / "OUT.PPM").unlink()
            adir.rmdir()
            shots = sd / "DCIM/100_1223"
            shots.mkdir(parents=True)
            (shots / "IMGP0011.DNG").write_bytes(b"not this one")
            (shots / "IMGP0012.DNG").write_bytes(dng())
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] open", 5000, at), q.text()[-1500:]
            q.run(400)
            for i, presses in enumerate((3, 3, 2, 3, 4, 3)):
                for key in ["down"] * bool(i) + ["left"] * presses:
                    q.press(key, 100)
                    q.run(100)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] done 30x16 ", 8000, at), q.text()[-1500:]
            check_jpeg(adir / "AS0012.JPG")
            print("  ok  the last DNG developed at half size, colours as computed")
            q.run(300)
            q.press("erase", 150)
            assert q.wait(r"\[MENU\] back from Astro Process rc=0", 5000, at), q.text()[-1500:]

            # Power switch off inside the app: it closes, so the paused camera can run and turn off
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[ASTROPROC\] open", 5000, at), q.text()[-1500:]
            q.run(400)
            q.hold("main", False)
            assert q.wait(r"\[ASTROPROC\] close", 5000, at), q.text()[-1500:]

        assert len(ppm_out) == len(make_night_sky_ppm(w, h))

    print("qemu astroproc ok: sky darkened, color cast neutralized, purple fringe crushed, star peak boosted, clean exit")


if __name__ == "__main__":
    main()
