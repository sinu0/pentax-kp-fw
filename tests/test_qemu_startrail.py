#!/usr/bin/env python3
"""Star Trails (`startrail.kphb`) on QEMU: made-up shots in the KP's DNG layout with a star that moves one step per shot and
its own noise floor, a focus stack and a star stack. The saved DNG has every star, the brightest floor (or the mean, or trails that fade), no hot pixels (five shots or more), the header of the first shot and a preview made from the result; a torn
shot is counted as unread; the shots themselves are not touched."""
import functools
import math
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.dng_sample import make_kp_dng, read_kp_dng  # noqa: E402
from tools import kp_app  # noqa: E402

W, H, SHOTS = 96, 64, 6
HOT = ((10, 10), (45, 33), (90, 5))


def preview(data):
    """The second SubIFD's JPEG as rows of RGB pixels; its tags must give the size it really has."""
    sub2 = struct.unpack_from("<I", data, struct.unpack_from("<I", data, 8 + 2 + 12 * 7 + 8)[0] + 4)[0]
    tags = {t: v for t, _ty, _n, v in (struct.unpack_from("<HHII", data, sub2 + 2 + 12 * i)
                                       for i in range(struct.unpack_from("<H", data, sub2)[0]))}
    w, h, off, n = tags[256], tags[257], tags[273], tags[279]
    assert (w, h, off + n) == (W // 2, H // 2, len(data)) and data[off:off + 2] == b"\xff\xd8" and data[-2:] == b"\xff\xd9", tags
    out = subprocess.run(["ffmpeg", "-v", "error", "-i", "-", "-pix_fmt", "gray", "-f", "rawvideo", "-"], input=data[off:],
                         capture_output=True, check=True).stdout
    assert len(out) == w * h
    return [out[y * w:(y + 1) * w] for y in range(h)]


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip")
        return
    rnd = random.Random(3)
    shots = [[[140 + rnd.randrange(40) for _ in range(W)] for _ in range(H)] for _ in range(SHOTS)]
    for i, rows in enumerate(shots):
        rows[20 + i][30 + 2 * i] = 9000 + i
        for x, y in HOT:                                # the same in every shot
            rows[y][x] = 3000 + rnd.randrange(200)
        for dx, dy, v in ((0, 0, 6000), (1, 0, 2000), (-1, 0, 2000), (0, 1, 2000), (0, -1, 2000)):
            rows[50 + dy][70 + dx] = v                  # a star at the pole: it stays, but lights the pixels beside it
    with tempfile.TemporaryDirectory(prefix="kp-trails-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("[Star Trails]\r\nbin=C:\\KPHB\\APPS\\STARTRL.KPHB\r\ndesc=t\r\n", newline="")
        dcim = sd / "DCIM/100_1223"
        dcim.mkdir(parents=True)
        files = [make_kp_dng(rows) for rows in shots]
        files[3] = files[3][:len(files[3]) // 2]        # torn: its strip ends past the file
        for i, data in enumerate(files):
            (dcim / f"IMGP{20 + i:04d}.DNG").write_bytes(data)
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
            assert q.wait(rf"\[TRAILS\] open, {SHOTS} DNG in C:\\DCIM\\100_1223", 5000, at), q.text()[-1500:]
            q.run(300)
            for keys, first, unread, name in (((), 0, 1, "TR0001"), (("info",), 0, 1, "TR0002"), (("info",), 0, 1, "TR0003"),
                                               (("info", "info", "info", "info", "down", "right"), 3, 1, None), (("left",), 4, 0, "TR0004")):
                if name == "TR0002":                    # torn in another way: whole length, but the data stops half-way
                    whole = make_kp_dng(shots[3])
                    files[3] = whole[:len(whole) // 2] + b"\xff\xd9" + whole[len(whole) // 2 + 2:]
                    (dcim / "IMGP0023.DNG").write_bytes(files[3])
                for key in keys:                        # "down" = -10 stops at 2 shots, "right" = 3, "left" = 2 again
                    q.press(key, 150)
                    q.run(200)
                at = len(q.log)
                q.press("ok", 150)
                if not name:                            # the first shot of the series is the torn one
                    assert q.wait(r"\[TRAILS\] Cannot read the first shot", 8000, at), q.text()[-1500:]
                    q.run(400)
                    continue
                n = SHOTS - first
                assert q.wait(rf"\[TRAILS\] saved C:\\KPHB\\TRAILS\\{name}\.DNG \w+ {W}x{H} shots={n - unread} unread={unread} hot={3 if n - unread >= 5 else 0}", 15_000, at), \
                    q.text()[-1500:]
                q.run(400)
                got = read_kp_dng((sd / f"KPHB/TRAILS/{name}.DNG").read_bytes(), b"\xff\xd8\xff")
                mean, comet = name == "TR0003", name == "TR0002"
                fade = -(-2**32 // (n + 4)) >> 14 if comet else 0

                def picture(torn):
                    """What the series gives, with `torn` as the fourth shot (None: left out)."""
                    used = [torn if i == 3 else s for i, s in enumerate(shots) if i >= first and (i != 3 or torn)]

                    def one(v):
                        if mean:
                            return (sum(v) + len(v) // 2) // len(v)
                        return functools.reduce(lambda s, new: max(s - (max(s - 128, 0) * fade >> 16), new), v)
                    rows = [[one(v) for v in zip(*(s[y] for s in used))] for y in range(H)]
                    for x, y in HOT if n - unread >= 5 else ():
                        rows[y][x] = (rows[y][x - 2] + rows[y][x + 2] + 1) // 2
                    return rows

                want = picture([[0] * W] * H if comet else None)
                if comet:                               # the rows above the tear are real; below it the older light fades too
                    real = picture(shots[3])
                    tear = next(y for y in range(H) if got[y] != real[y])
                    assert 23 < tear < H - 8, tear
                    want[:tear] = real[:tear]
                    heads = [got[20 + i][30 + 2 * i] for i in range(SHOTS)]
                    assert heads == sorted(heads) and heads[0] < 1000 and heads[-1] == 9005, heads
                assert got == want, [(y, x) for y in range(H) for x in range(W) if got[y][x] != want[y][x]][:5]
                small = preview((sd / f"KPHB/TRAILS/{name}.DNG").read_bytes())
                assert mean or comet or all(small[(20 + i) // 2][15 + i] > small[2][2] + 40 for i in range(first, SHOTS) if i != 3), "stars in the preview"
                print(f"  ok  {name}.DNG: {'mean' if mean else 'comet' if comet else 'brightest'} of {n - unread} shots, {unread} unread")
            # HDR (INFO, INFO, INFO from Lighten takes the last three): the newest folder gets a bracket of a ramp
            ramp = [[64 * x for x in range(W)] for _ in range(H)]     # the first shot's light, up to 6080 of 16126
            ramp[5][5] = 40000                                         # white in the first shot, held by the short one
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[MENU\] back from Star Trails rc=0", 5000, at), q.text()[-1500:]
            new = sd / "DCIM/101_1223"
            new.mkdir()
            for i, ev in enumerate((0, -2, 2)):
                (new / f"IMGP{40 + i:04d}.DNG").write_bytes(
                    make_kp_dng([[min(16254, 128 + int(v * 2.0 ** ev)) for v in row] for row in ramp]))
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[TRAILS\] open, 3 DNG in C:\\DCIM\\101_1223", 5000, at), q.text()[-1500:]
            q.run(300)
            for _ in range(3):
                q.press("info", 150)
                q.run(200)
            at = len(q.log)
            q.press("ok", 150)
            line = q.wait(r"\[TRAILS\] saved C:\\KPHB\\TRAILS\\TR0005\.DNG HDR 96x64 shots=3 ", 15_000, at)
            assert line, q.text()[-1500:]
            short, long = (int(v) for v in re.findall(r"shot \d: exposure (\d+) of 1024, moved 0 0", q.text()))
            assert abs(short - 256) <= 1 and abs(long - 4096) <= 8, line
            q.run(400)
            got = read_kp_dng((sd / "KPHB/TRAILS/TR0005.DNG").read_bytes(), b"\xff\xd8\xff")
            assert all(abs(got[y][x] - 512 - ramp[y][x]) <= 4 + ramp[y][x] // 200 for y in range(H) for x in range(W)), got[5][:12]
            preview((sd / "KPHB/TRAILS/TR0005.DNG").read_bytes())
            print("  ok  TR0005.DNG: HDR of 3 shots 2 EV apart, 16 bits")

            # Focus stack (INFO once more): fine detail left in one shot, right in the other
            fine = [[5000 + 400 * ((x // 2 + y // 2) & 1) for x in range(W)] for y in range(H)]
            for i in range(3):
                (new / f"IMGP{40 + i:04d}.DNG").write_bytes(make_kp_dng(
                    [[fine[y][x] if x * 3 // W == i else 5200 for x in range(W)] for y in range(H)]))
            q.press("info", 150)
            q.run(300)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[TRAILS\] saved C:\\KPHB\\TRAILS\\TR0006\.DNG Focus 96x64 shots=3 ", 15_000, at), q.text()[-1500:]
            q.run(400)
            got = read_kp_dng((sd / "KPHB/TRAILS/TR0006.DNG").read_bytes(), b"\xff\xd8\xff")
            for i in range(3):                                         # the middle of each third is that shot's
                part = [(y, x) for y in range(16, 48) for x in range(32 * i + 12, 32 * i + 20)]
                assert sum(abs(got[y][x] - fine[y][x]) for y, x in part) < 40 * len(part), (i, [got[20][x] for x in range(W)])
            pix = q.screendump(Path(td) / "map.png")[2]                # one pixel per block of 16: which shot it is from
            row = [tuple(pix[(65 * 720 + 16 + x) * 4:][:3]) for x in range(W // 16)]
            assert row[0] == (255, 0, 0) and row[-1] == (0, 0, 255) and any(g > 200 and r < 50 for r, g, b in row[2:4]), row
            print("  ok  TR0006.DNG: focus stack of 3 shots, and the map says which part is from which")
            q.press("ok", 150)
            q.run(300)
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[TRAILS\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from Star Trails rc=0", 5000, at), q.text()[-1500:]

            # Fine Focus and Stack has just shot 3 frames: the app opens ready to merge them, once
            (sd / "KPHB/FOCSTACK.LST").write_text("3")
            q.run(500)
            for made in (r"TR0007\.DNG Focus 96x64 shots=3 ", r"TR0008\.DNG Lighten 96x64 "):
                at = len(q.log)
                q.press("ok", 150)
                assert q.wait(r"\[TRAILS\] open, ", 5000, at), q.text()[-1500:]
                q.run(300)
                q.press("ok", 150)
                assert q.wait(r"\[TRAILS\] saved C:\\KPHB\\TRAILS\\" + made, 20_000, at), q.text()[-1500:]
                assert not (sd / "KPHB/FOCSTACK.LST").exists()
                q.run(400)
                if "Focus" in made:
                    q.press("ok", 150)                                  # the map goes
                    q.run(300)
                q.press("erase", 150)
                assert q.wait(r"\[MENU\] back from Star Trails rc=0", 5000, at), q.text()[-1500:]
                q.run(500)
            print("  ok  after a focus series the app opens on Focus stack, the next time on Lighten")

            # Star stack (INFO five times from Lighten): the sky moves by 3, -2 pixels a shot, the third shot is cloudy
            w, h = 384, 256
            stars = [(28 + 45 * i + rnd.random() * 12, 34 + 45 * j + rnd.random() * 12) for i in range(8) for j in range(5)]
            new = sd / "DCIM/102_1223"
            new.mkdir()
            for i in range(4):
                rows = [[(900 if i == 2 else 300) + rnd.gauss(0, 12) for _ in range(w)] for _ in range(h)]
                for x, y in stars if i != 2 else ():
                    x, y = x + 3 * i, y - 2 * i
                    for v in range(int(y) - 4, int(y) + 6):
                        for u in range(int(x) - 4, int(x) + 6):
                            rows[v][u] += 3000 * math.exp(-((u - x) ** 2 + (v - y) ** 2) / 2)
                rows[100][200] = 5000                                   # hot, and near no star
                (new / f"IMGP{60 + i:04d}.DNG").write_bytes(make_kp_dng([[round(v) for v in row] for row in rows]))
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[TRAILS\] open, 4 DNG in C:\\DCIM\\102_1223", 5000, at), q.text()[-1500:]
            q.run(300)
            for _ in range(5):
                q.press("info", 150)
                q.run(200)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(rf"\[TRAILS\] saved C:\\KPHB\\TRAILS\\TR0009\.DNG Star stack {w}x{h} shots=3 unread=1 hot=1 ", 20_000, at), q.text()[-1500:]
            q.run(400)
            got = read_kp_dng((sd / "KPHB/TRAILS/TR0009.DNG").read_bytes(), b"\xff\xd8\xff")
            for x, y in stars:                                          # round: all of the light within 4 pixels, as wide as high
                part = [(u - x, v - y, got[v][u] - 300) for v in range(int(y) - 4, int(y) + 6) for u in range(int(x) - 4, int(x) + 6)]
                light = sum(p for _, _, p in part)
                mx, my = sum(a * p for a, _, p in part) / light, sum(b * p for _, b, p in part) / light
                wide, tall = sum((a - mx) ** 2 * p for a, _, p in part) / light, sum((b - my) ** 2 * p for _, b, p in part) / light
                assert abs(light / 18850 - 1) < .12 and abs(mx) < .7 and abs(my) < .7 and max(wide, tall) < 2.1, (x, y, light, mx, my, wide, tall)
            sky = [got[v][u] - 300 for v in range(98, 103) for u in range(20, 364)
                   if all(abs(u - x) > 8 or abs(v - y) > 8 for x, y in stars)]
            noise = (sum(v * v for v in sky) / len(sky)) ** .5
            assert len(sky) > 100 and noise < 12 / 3 ** .5 * 1.15 and all(got[100 + b][200 + a] < 400 for a in range(-8, 9) for b in range(-8, 9)
                                                                  if all(abs(200 + a - x) > 8 or abs(100 + b - y) > 8 for x, y in stars)), noise
            for _ in range(2):                                          # two shots, the first of them is the cloudy one
                q.press("left", 150)
                q.run(200)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[TRAILS\] Too few stars in the first shot", 20_000, at), q.text()[-1500:]
            assert not (sd / "KPHB/TRAILS/TR0010.DNG").exists()
            print(f"  ok  TR0009.DNG: Star stack of 3 shots, the cloudy one left out, noise {noise:.1f} of 12; not with a cloudy first shot")
        assert all((dcim / f"IMGP{20 + i:04d}.DNG").read_bytes() == d for i, d in enumerate(files)), "a shot changed"
    print("qemu startrail ok")


if __name__ == "__main__":
    main()
