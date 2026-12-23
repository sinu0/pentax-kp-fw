"""RAW shots on QEMU: two DNG shots of two pictures, Star Trails in Average on these two files, a RAW+ shot (DNG and JPEG) and a PEF
shot. MENU works after each and playback shows the last one. The apps' own reader (kphb_dng.h) finds the picture that was in front of
the camera, in the bayer frame's place and with its black borders; LibRaw reads the same samples from the DNG and the PEF, and
develops the DNG to the shot's JPEG; the tags are the ones of the KP's own files.
Skips without a QEMU build, `magick`, gcc, exiftool or LibRaw's tools."""
import shutil
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_dng_codec import HOST  # noqa: E402
from tools import kp_app  # noqa: E402

W, H, X, Y = 6112, 4060, 60, 44        # the bayer frame, and where the 6016 x 4000 picture starts in it
BLACK, WHITE = 64, 16318               # ISO 100
PATCHES = ("#ffffff", "#808080", "#c04040", "#40b050", "#4060c0", "#202020")   # 3 x 2 squares; purer colours leave the sensor's range
# the KP's own tags, read from real files of the camera
TAGS = {"SubIFD:Compression": "7", "SubIFD:BitsPerSample": "14", "SubIFD:PhotometricInterpretation": "32803",
        "SubIFD:ImageWidth": "6112", "SubIFD:ImageHeight": "4060", "SubIFD:RowsPerStrip": "4060", "SubIFD:CFAPattern2": "0 1 1 2",
        "SubIFD:DefaultCropOrigin": "6 16", "SubIFD:DefaultCropSize": "6016 4000", "SubIFD:ActiveArea": "28 54 4060 6082",
        "SubIFD:BlackLevel": " ".join([str(BLACK)] * 4), "SubIFD:WhiteLevel": str(WHITE), "IFD0:DNGVersion": "1 2 0 0",
        "SubIFD1:ImageWidth": "6016", "SubIFD1:ImageHeight": "4000", "IFD0:ImageWidth": "160", "IFD0:ImageHeight": "120"}


def picture(path, patches):
    """Six squares, 3 across."""
    subprocess.run(["magick", "montage", "-size", "500x500", *[f"xc:{c}" for c in patches], "-tile", "3x2", "-geometry", "+0+0",
                    f"PNG24:{path}.new"], check=True)
    Path(f"{path}.new").replace(path)


def square(px, i, colour):
    """Sample of one colour (0 red, 1 green, 2 blue) in the middle of square i."""
    x, y = X + 1000 + 2004 * (i % 3), Y + 1000 + 2000 * (i // 3)
    return px[(y + (colour == 2)) * W + x + (colour >= 1)]


def check_frame(px, patches):
    assert len(px) == W * H
    assert all(v == BLACK for y in (0, 27, 3000) for v in px[y * W:y * W + 54]) and max(px[27 * W:28 * W]) == BLACK, "black borders"
    for i, name in enumerate(patches):
        r, g, b = ((square(px, i, c) - BLACK) / (WHITE - BLACK) / n for c, n in enumerate((0.463, 1, 0.612)))
        if name in ("#ffffff", "#808080", "#202020"):      # grey: the three agree after white balance, at the linear light level
            want = {"#ffffff": 1, "#808080": 0.216, "#202020": 0.0144}[name]
            assert all(abs(v - want) < 0.01 + 0.03 * want for v in (r, g, b)), (name, r, g, b)
        else:
            strongest = {"#c04040": r, "#40b050": g, "#4060c0": b}[name]
            assert strongest == max(r, g, b) and strongest > 0.25, (name, r, g, b)


def libraw(path):
    """All samples as LibRaw reads them."""
    subprocess.run(["unprocessed_raw", path], check=True, capture_output=True)
    pgm = path.with_name(path.name + ".pgm")
    px = array("H", pgm.read_bytes().split(b"\n65535\n", 1)[1])
    pgm.unlink()
    px.byteswap()
    return px


def main():
    tools = ("magick", "gcc", "exiftool", "unprocessed_raw", "dcraw_emu")
    if not QEMU.exists() or not all(shutil.which(t) for t in tools):
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-raw-") as td:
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
        picture(scene, PATCHES)
        with Session(sdcard=sd, root=root, lens="kaf", photo=scene) as q:
            assert q.wait(r"\[AGENT\] resident", 20_000), q.text()[-1500:]
            q.run(3000)

            def shot(fmt, kind, *names):
                """One picture in format 0xd2 = fmt (1 RAW, 2 RAW+), 0xd7 = kind (0 PEF, 1 DNG); its files."""
                at = len(q.log)
                (sd / "KPHB/AGENT.NEW").write_text(f"setting set 0xd2 {fmt}\r\nsetting set 0xd7 {kind}\r\n", newline="")
                (sd / "KPHB/AGENT.NEW").rename(sd / "KPHB/AGENT.IN")   # never seen half written
                assert q.wait(r"\[AGENT\] done", 10_000, at), q.text()[-1500:]
                q.run(500)
                at = len(q.log)
                q.hold("sws")
                q.run(700)
                q.press("swr", 150)
                q.hold("sws", False)
                assert q.wait(r"RAW ENCODE OK", 25_000, at), f"{names}: no RAW encode: {q.text()[-1500:]}"
                at = next(i for i in range(at, len(q.log)) if "RAW ENCODE OK" in q.log[i][1])   # an open control panel closes first
                assert q.wait(r"New Mode Id 1$", 25_000, at), f"{names}: the shot hung: {q.text()[-1500:]}"
                q.run(3000)
                for mode in (74, 1):
                    at = len(q.log)
                    q.press("menu", 150)
                    assert q.wait(rf"New Mode Id {mode}$", 4000, at), f"{names}: no keys after the shot: {q.text()[-1500:]}"
                    q.run(500)
                have = {p.name: p for p in sd.glob("DCIM/*/IMGP*")}
                assert set(names) <= set(have), (names, sorted(have))
                return [have[n] for n in names]

            first, = shot(1, 1, "IMGP0001.DNG")
            picture(scene, PATCHES[::-1])
            second, = shot(1, 1, "IMGP0002.DNG")
            px = [read(first), read(second)]
            check_frame(px[0], PATCHES)
            check_frame(px[1], PATCHES[::-1])
            assert libraw(first) == px[0], "LibRaw reads other samples"
            tags = dict(line.split(": ", 1) for line in subprocess.run(
                ["exiftool", "-n", "-G1", "-S", "-a", "-p", "\n".join(f"{t}: ${{{t}}}" for t in TAGS), first],
                check=True, capture_output=True, text=True).stdout.splitlines() if ": " in line)
            assert tags == TAGS, {t: (tags.get(t), v) for t, v in TAGS.items() if tags.get(t) != v}
            print(f"  ok  two DNGs, {first.stat().st_size} and {second.stat().st_size} bytes: pictures, borders and tags")

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.hold("green", False)
            q.hold("info", False)
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[TRAILS\] open, 2 DNG", 5000, at), q.text()[-1500:]
            q.run(300)
            for _ in range(2):                             # Lighten, Comet, Average
                q.press("info", 150)
                q.run(200)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(rf"\[TRAILS\] saved C:\\KPHB\\TRAILS\\TR0001\.DNG \w+ {W}x{H} shots=2 unread=0", 120_000, at), q.text()[-1500:]
            q.run(500)
            mean = read(sd / "KPHB/TRAILS/TR0001.DNG")
            assert mean == array("H", [(a + b + 1) // 2 for a, b in zip(*px)]), "not the mean of the two shots"
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[MENU\] back from", 5000, at), q.text()[-1500:]
            q.run(400)
            q.press("menu", 150)                           # closes the launcher
            q.run(1500)
            print("  ok  Star Trails, Average of the two shots")

            raw, jpg = shot(2, 1, "IMGP0003.DNG", "IMGP0003.JPG")
            subprocess.run(["dcraw_emu", "-w", "-W", "-g", "2.4", "12.92", "-T", raw], check=True, capture_output=True)
            subprocess.run(["magick", f"{raw}.tiff", "-crop", "6016x4000+6+16", "+repage", "-resize", "752x500!", td / "a.png"], check=True)
            subprocess.run(["magick", jpg, "-resize", "752x500!", td / "b.png"], check=True)
            Path(f"{raw}.tiff").unlink()
            psnr = float(subprocess.run(["magick", "compare", "-metric", "PSNR", td / "a.png", td / "b.png", "null:"],
                                        capture_output=True, text=True).stderr.split()[0])
            assert psnr > 35, f"LibRaw's picture of the DNG is not the JPEG: PSNR {psnr}"
            print(f"  ok  RAW+: LibRaw develops the DNG to the JPEG's picture, PSNR {psnr:.1f} dB")

            pef, = shot(1, 0, "IMGP0004.PEF")
            check_frame(libraw(pef), PATCHES[::-1])
            at = len(q.log)
            q.press("disp", 200)
            assert q.wait(r"New Mode Id 190$", 5000, at), q.text()[-1500:]
            assert q.wait(r"resized 864x576 .* -> 720x480", 5000, at, stub=True), q.text()[-1500:]
            print(f"  ok  PEF, {pef.stat().st_size} bytes: the picture; playback shows it")
    print("qemu raw ok")


if __name__ == "__main__":
    main()
