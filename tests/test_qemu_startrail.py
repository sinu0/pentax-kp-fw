#!/usr/bin/env python3
"""Star Trails (`startrail.kphb`) on QEMU: made-up shots in the KP's DNG layout with a star that moves one step per shot and
its own noise floor. The saved DNG has every star, the brightest floor (or the mean), no hot pixels (five shots or more), the header of the first shot and a preview made from the result; a torn
shot is counted as unread; the shots themselves are not touched."""
import random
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
            for keys, first, unread, name in (((), 0, 1, "TR0001"), (("info",), 0, 1, "TR0002"), (("info", "down", "right"), 3, 1, None),
                                               (("left",), 4, 0, "TR0003")):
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
                used = [s for i, s in enumerate(shots) if i >= first and i != 3]
                mean = name == "TR0002"
                want = [[(sum(v) + len(v) // 2) // len(v) if mean else max(v) for v in zip(*(s[y] for s in used))] for y in range(H)]
                for x, y in HOT if len(used) >= 5 else ():
                    want[y][x] = (want[y][x - 2] + want[y][x + 2] + 1) // 2
                assert got == want, [(y, x) for y in range(H) for x in range(W) if got[y][x] != want[y][x]][:5]
                small = preview((sd / f"KPHB/TRAILS/{name}.DNG").read_bytes())
                assert mean or all(small[(20 + i) // 2][15 + i] > small[2][2] + 40 for i in range(first, SHOTS) if i != 3), "stars in the preview"
                print(f"  ok  {name}.DNG: {'mean' if mean else 'brightest'} of {len(used)} shots, {unread} unread")
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[TRAILS\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from Star Trails rc=0", 5000, at), q.text()[-1500:]
        assert all((dcim / f"IMGP{20 + i:04d}.DNG").read_bytes() == d for i, d in enumerate(files)), "a shot changed"
    print("qemu startrail ok")


if __name__ == "__main__":
    main()
