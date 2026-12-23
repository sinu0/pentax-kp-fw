"""Exposure and sensor noise on QEMU (/machine sensor-seed): five RAW+ shots of 1 s through Star Trails' Average, then a bracket of
0, -2 and +2 EV in M, set with the shutter, through its HDR.
- Every grey of the picture is in the RAW at the light that shutter, aperture and ISO let in, or clipped at white.
- The mean of five shots has the noise of one over the square root of 5, and its hot pixels are gone.
- The merged file has the highlights that only the short shot held, and shadows with a fraction of its noise.
- LibRaw develops a RAW to the picture of the JPEG of the same shot, also over- and underexposed.
- The same seed gives the same shot again; shots after each other differ.
Skips without a QEMU build, `magick`, gcc or LibRaw's tools."""
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.kp.keys import parse_dial  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_dng_codec import HOST  # noqa: E402
from tests.test_qemu_ae import tv_av  # noqa: E402
from tests.test_qemu_raw import BLACK, W, WHITE, X, Y, libraw, picture  # noqa: E402
from tools import kp_app  # noqa: E402

GREYS = ("#ffffff", "#404040", "#e0e0e0", "#202020", "#808080", "#101010")   # 3 x 2 squares, edges both ways at any threshold
LIGHT = [((int(g[1:3], 16) / 255 + 0.055) / 1.055) ** 2.4 for g in GREYS]     # what they are in linear light
SIDE = 400


def area(px, i, green=False):
    """The middle of square i, SIDE x SIDE; or its green samples only."""
    x, y = X + 800 + 2004 * (i % 3), Y + 800 + 2000 * (i // 3)
    rows = [px[(y + r) * W + x:(y + r) * W + x + SIDE] for r in range(SIDE)]
    return [v for r, row in enumerate(rows) for v in (row[~r & 1::2] if green else row)]


def calm(v):
    """Mean and deviation without the hot pixels."""
    m = statistics.median(v)
    s = 1.4826 * statistics.median(abs(a - m) for a in v)
    v = [a for a in v if abs(a - m) < 5 * s + 1]
    return statistics.fmean(v), statistics.pstdev(v)


def main():
    if not QEMU.exists() or not all(shutil.which(t) for t in ("magick", "gcc", "dcraw_emu", "unprocessed_raw")):
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-exp-") as td:
        td = Path(td)
        exe, scene = td / "reader", td / "scene.png"
        (td / "t.c").write_text(HOST)
        subprocess.run(["gcc", "-O2", "-I", ROOT / "mods/assets/kphb", "-o", exe, td / "t.c"], check=True)

        def read(path):
            """The samples, by the apps' own reader."""
            subprocess.run([exe, path, td / "px", td / "again"], check=True, capture_output=True)
            return array("H", (td / "px").read_bytes())

        root, sd = kp_app.prepare("launcher", td)
        (sd / "KPHB/APPS.INI").write_text("[Trails]\r\nbin=C:\\KPHB\\APPS\\STARTRL.KPHB\r\ndesc=t\r\n", newline="")
        picture(scene, GREYS)
        with Session(sdcard=sd, root=root, lens="ka", photo=scene) as q:
            assert q.wait(r"\[AGENT\] resident", 20_000), q.text()[-1500:]
            q.run(3000)
            (sd / "KPHB/AGENT.NEW").write_text("setting set 0xd2 2\r\nsetting set 0xd7 1\r\n", newline="")   # RAW+, DNG
            (sd / "KPHB/AGENT.NEW").rename(sd / "KPHB/AGENT.IN")
            assert q.wait(r"\[AGENT\] done", 10_000), q.text()[-1500:]
            q.qom_set("/machine/kp-keys", "dial", parse_dial("M"))   # 1/125 F8 ISO 100
            q.run(1500)

            def shutter(tv):
                """Turns the dials to this Tv code (8 per EV, 68 = 1 s) and F8; GREEN, which opens the launcher, sets both in M."""
                for i, dial, want in ((1, "turn-rd", 116), (0, "turn-fd", tv)):
                    for _ in range(40):
                        now = tv_av(q)[i]
                        if now == want:
                            break
                        q.qom_set("/machine/kp-keys", dial, 1 if now < want else -1)
                        q.run(500)
                assert tv_av(q) == (tv, 116), tv_av(q)
                q.run(700)

            def shot(light):
                """One RAW+ shot, which must get `light` times the metered light; the DNG."""
                have, at = set(sd.glob("DCIM/*/*.DNG")), len(q.log)
                q.hold("sws")
                q.run(700)
                q.press("swr", 150)
                q.hold("sws", False)
                assert q.wait(r"RAW ENCODE OK", 25_000, at), q.text()[-1500:]
                at_raw = next(i for i in range(at, len(q.log)) if "RAW ENCODE OK" in q.log[i][1])
                assert q.wait(r"New Mode Id 1$", 25_000, at_raw), q.text()[-1500:]
                q.run(3000)
                got = [float(m[1]) for _, line in q.log[at:] if (m := re.search(r"RAW frame .* light ([\d.]+)", line))]
                assert len(got) == 1 and abs(got[0] / light - 1) < 0.01, (got, light)
                new, = set(sd.glob("DCIM/*/*.DNG")) - have
                return new

            def merge(way, n, name):
                """The Trails app's `way` (INFO presses) on the last n shots; its file and what it said."""
                at = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 5000, at), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 150)
                assert q.wait(r"\[TRAILS\] open", 5000, at), q.text()[-1500:]
                q.run(300)
                for _ in range(way):
                    q.press("info", 150)
                    q.run(200)
                q.press("ok", 150)
                assert q.wait(rf"\[TRAILS\] saved .*{name}\.DNG \w+ .*shots={n} ", 180_000, at), q.text()[-1500:]
                q.run(500)
                said = "\n".join(line for _, line in q.log[at:] if "[TRAILS]" in line)
                q.press("erase", 150)
                assert q.wait(r"\[MENU\] back from", 5000, at), q.text()[-1500:]
                q.run(400)
                q.press("menu", 150)
                q.run(1500)
                q.press("sws", 300)                           # closes the control panel that INFO opened under the launcher
                q.run(1000)
                return libraw(sd / f"KPHB/TRAILS/{name}.DNG"), said

            def check(px, light):
                """The greys of a shot, and the noise of its middle grey."""
                for i, g in enumerate(LIGHT):
                    want, (mean, dev) = min(g * light, 1) * (WHITE - BLACK), calm(area(px, i, True))
                    assert abs(mean - BLACK - want) < 3 + want / 50, (GREYS[i], light, mean, want)
                    if want < 0.9 * (WHITE - BLACK):
                        assert abs(dev / (4 + 0.4 * want) ** 0.5 - 1) < 0.05, (GREYS[i], light, dev)

            # 1 s F8 ISO 100 is the metered exposure of EV 6
            shutter(68)
            q.qom_set("/machine", "scene-ev", 6)
            q.qom_set("/machine", "sensor-seed", 7)
            q.run(1000)
            burst = [read(shot(1)) for _ in range(5)]
            for px in burst:
                check(px, 1)
            assert all(a != b for a, b in zip(burst, burst[1:])), "the same noise in two shots"
            mean, said = merge(2, 5, "TR0001")
            hot = []
            for i in range(1, 6):
                one, dev = calm(area(burst[0], i, True))
                _, less = calm(area(mean, i, True))
                print(f"   {GREYS[i]}: noise {dev:.2f} in one shot, {less:.2f} in the mean of five")
                assert abs(dev / less / 5 ** 0.5 - 1) < 0.05
                if i in (2, 4):
                    continue      # the app keeps the weaker ones where the noise is of their size (docs/qemu-raw.md)
                hot += [(low - one, v - one) for low, v in zip(map(min, *(area(px, i, True) for px in burst)), area(mean, i, True))
                        if low > one + 60 + 5 * dev]
            strong = [v for low, v in hot if low > 250]
            print(f"   hot pixels in the dark areas looked at: {len(hot)}, {len(strong)} of them over 250; left over 60:",
                  sorted(round(v) for _, v in hot if v > 60), re.search(r"hot=\d+", said)[0])
            assert len(strong) > 5 and max(strong) < 60, strong
            print("  ok  Average of five")

            # the bracket: 1/15 F8 is EV 10, one EV too much for the middle shot
            shutter(100)
            q.qom_set("/machine", "scene-ev", 11)
            q.run(1000)
            files = [shot(2)]
            shutter(116)
            files.append(shot(0.5))
            shutter(84)
            q.qom_set("/machine", "sensor-seed", 7)
            files.append(shot(8))
            q.run(500)
            shots = [read(f) for f in files]
            for px, light in zip(shots, (2, 0.5, 8)):
                check(px, light)
            hdr, said = merge(3, 3, "TR0002")
            print("  ", said.replace("\n", "\n   "))
            # rounded down, so -1 is less than a pixel
            times = [int(t) for t in re.findall(r"exposure (\d+) of 1024, moved (?:0|-1) (?:0|-1)$", said, re.M)]
            assert len(times) == 2 and abs(times[0] - 256) <= 3 and abs(times[1] - 4096) <= 41, times
            for i, g in enumerate(LIGHT):                     # 512 + four times the short shot's scale
                (m, dev), want = calm(area(hdr, i, True)), 512 + 4 * g * 0.5 * (WHITE - BLACK)
                noise = calm(area(shots[1], i, True))[1]
                print(f"   {GREYS[i]}: {m:.0f}, wanted {want:.0f}; noise {dev / 4:.2f}, {noise:.2f} in the short shot")
                assert abs(m - want) < 12 + want / 50, (GREYS[i], m, want)
            assert dev / 4 < noise / 3, "the shadows are not the long shot's"
            assert all(calm(area(shots[k], 0, True))[0] == WHITE for k in (0, 2)), "white was not clipped in the longer shots"
            print("  ok  HDR of 0, -2, +2 EV")

            for f in files:
                # -c 0: LibRaw must not take a hot pixel for the white level
                subprocess.run(["dcraw_emu", "-w", "-W", "-c", "0", "-g", "2.4", "12.92", "-T", f], check=True, capture_output=True)
                subprocess.run(["magick", f"{f}.tiff", "-crop", "6016x4000+6+16", "+repage", "-resize", "752x500!", td / "a.png"], check=True)
                subprocess.run(["magick", f.with_suffix(".JPG"), "-resize", "752x500!", td / "b.png"], check=True)
                Path(f"{f}.tiff").unlink()
                psnr = float(subprocess.run(["magick", "compare", "-metric", "PSNR", td / "a.png", td / "b.png", "null:"],
                                            capture_output=True, text=True).stderr.split()[0])
                print(f"   {f.name} against its JPEG: PSNR {psnr:.1f} dB")
                assert psnr > 35, psnr
            shutter(84)
            q.qom_set("/machine", "sensor-seed", 7)
            assert read(shot(8)) == shots[2], "the same seed, another shot"
            print("  ok  RAW and JPEG agree; the same seed gives the same shot")
    print("qemu exposure ok")


if __name__ == "__main__":
    main()
