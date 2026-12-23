#!/usr/bin/env python3
"""Live ND (`livend.kphb`) on QEMU, under icount.

The scene is a film whose frame k lights only stripe k of 64, over the full height, beside a part that does not move. So the
picture itself says which frames went into it: in the mean of N frames a stripe has a whole number of N-ths of the light, and
all stripes together have N; in Lighten a lit stripe has all of it, and its colour. A torn frame would give the top and the
bottom of a stripe different shares.

- Average of 12 frames (JPEG and 16-bit TIFF), Lighten from RAW to RAW, and an average of more frames than the sums hold.
- It ends on RAW, a half press, the end of live view, the launcher and the power switch, saves each time and frees its memory.
- After it, live view is as before: drive mode, buffer size, exposure limit. Too little memory: refused, nothing written.
Skips without a QEMU build or ffmpeg."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "mods/assets/kphb"))

import build  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_qemu_mjpeg import no_firmware_errors, read_u32  # noqa: E402
from tools import kp_app  # noqa: E402

W, H = 2992, 2000
FAC = 0x410543E8          # LiveViewServiceFactory: +4 service, +0x14 debug service, +0x1C buffer manager
VW, VH, STRIPES, SW = 750, 500, 64, 10   # the film: a quarter of the size, stripes 10 pixels wide


def make_film(path: Path) -> None:
    """Orange stripe k in frame k on dark grey; right of the stripes a still checkerboard, at the bottom of it the two colours"""
    frames = bytearray()
    dark, light = (40, 40, 40), (250, 150, 50)
    for k in range(STRIPES):
        row = bytearray(bytes(dark) * VW)
        row[3 * k * SW:3 * (k + 1) * SW] = bytes(light) * SW
        for y in range(VH):
            for x in range(STRIPES * SW, VW, 10):
                c = ((light if x < 700 else dark) if y >= 400 else (light if (x // 10 + y // 10) & 1 else dark))
                row[3 * x:3 * x + 30] = bytes(c) * 10
            frames += row
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{VW}x{VH}", "-r", "15", "-i", "-",
                    "-c:v", "libx264", "-qp", "0", "-preset", "ultrafast", "-pix_fmt", "yuv444p", str(path)], input=bytes(frames), check=True)


def read_picture(path: Path, fmt: str, size: int) -> bytes:
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-f", "rawvideo", "-pix_fmt", fmt, "-"], capture_output=True, check=True)
    assert not r.stderr and len(r.stdout) == size, (path.name, r.stderr, len(r.stdout))
    return r.stdout


class Picture:
    """at(x, y, c): a channel at a place of the film, the mean of 8x8 pixels there"""

    def __init__(self, path: Path):
        self.path, tif = path, path.suffix == ".TIF"
        self.top = 65535 if tif else 255
        raw = read_picture(path, "rgb48le" if tif else "rgb24", W * H * (6 if tif else 3))
        self.px = memoryview(raw).cast("H") if tif else raw

    def at(self, x: int, y: int, c: int) -> float:
        x0, y0 = 4 * x + 16, 4 * y - 4          # the middle of 10 film pixels from x on
        return sum(self.px[3 * ((y0 + j) * W + x0 + i) + c] for j in range(8) for i in range(8)) / 64

    def shares(self, c: int = 0) -> list:
        """How much of the light every stripe has, 0..1, at four heights; the same at all of them"""
        light, dark = self.at(650, 450, c), self.at(720, 450, c)
        rows = [[(self.at(k * SW, y, c) - dark) / (light - dark) for k in range(STRIPES)] for y in (8, 170, 330, 490)]
        for row in rows[1:]:
            worst = max(abs(a - b) for a, b in zip(rows[0], row))
            assert worst < 0.02, f"{self.path.name}: the stripes change from top to bottom by {worst:.3f}: a torn frame"
        return rows[0]

    def sharp(self) -> list:
        """The checkerboard: every square has its full contrast; returns samples of it"""
        light, dark = self.at(650, 450, 0), self.at(720, 450, 0)
        v = []
        for y in range(5, 395, 40):
            for x in range(650, 740, 10):
                v.append(self.at(x, y, 0))
                want = light if (x // 10 + y // 10) & 1 else dark
                assert abs(v[-1] - want) < self.top * 0.012, f"{self.path.name}: still part at {x},{y}: {v[-1]:.0f}, not {want:.0f}"
        return v


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-livend-") as td:
        td = Path(td)
        root, sd = kp_app.prepare("launcher", td)
        apps = "[Live ND]\r\nbin=C:\\KPHB\\APPS\\LIVEND.KPHB\r\nbg=1\r\ndesc=T\r\n"
        if shutil.which("clang") and shutil.which("ld.lld"):   # the same app, but the memory it leaves free is more than there is
            src = td / "src"
            src.mkdir()
            for name in ("livend.c", "kphb_lv3k.h"):
                text = (build.DIR / name).read_text()
                (src / name).write_text(text.replace("#define POOL_MARGIN (64u *", "#define POOL_MARGIN (900u *"))
            build.DIR = src
            shutil.copy2(build.build_app("livendx", [src / "livend.c"], build.SLOTS["livend"], stack_size=16384, extra_cflags=("-O2",)),
                         sd / "KPHB/APPS/LIVENDX.KPHB")
            apps += "[No memory]\r\nbin=C:\\KPHB\\APPS\\LIVENDX.KPHB\r\nbg=1\r\ndesc=T\r\n"
        (sd / "KPHB/APPS.INI").write_text(apps, newline="")
        film = td / "film.mkv"
        make_film(film)
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            try:
                steps(q, sd, film, "LIVENDX" in apps)
            except AssertionError:
                keep = Path(tempfile.gettempdir()) / "livend-failed"
                shutil.rmtree(keep, ignore_errors=True)
                shutil.copytree(sd / "KPHB", keep)
                (keep / "guest.log").write_text(q.text())
                print("guest log and card files:", keep)
                raise
    print("qemu livend ok")


def steps(q: Session, sd: Path, film: Path, no_memory: bool) -> None:
    folder = sd / "KPHB/LIVEND"

    def log(at):
        return "\n".join(line for _, line in q.log[at:] if "qemu:" not in line)

    def launcher(row: int, want: str):
        """Launcher (GREEN+INFO): OK on the app this many rows down from the last one (- = up), which closes it"""
        at = len(q.log)
        q.hold("green")
        q.hold("info")
        assert q.wait(r"\[MENU\] open", 5000, at), log(at)[-1500:]
        q.hold("green", False)
        q.hold("info", False)
        q.run(400)
        for key in ["down"] * row + ["up"] * -row + ["ok"]:
            q.press(key, 120)
            q.run(300)
        assert q.wait(want, 8000, at), log(at)[-1500:]
        q.run(1200)     # OK closed the launcher
        return log(at)

    def live(on: bool, mode: int = 0):
        at = len(q.log)
        q.hold("live", on)
        assert q.wait(r"New Mode Id 3$" if on else r"New Mode Id 1$", 20_000, at), log(at)[-1500:]
        q.run(1200)
        if on:
            sensor = read_u32(q, read_u32(q, read_u32(q, FAC + 4) + 0xA38) + 0x20)
            assert sensor == mode, f"sensor drive mode {sensor}, not {mode}"

    def raw():
        at = len(q.log)
        q.hold("raw")
        assert q.wait(r"\[LIVEND\] (start|end|refused)", 8000, at), log(at)[-1500:]
        q.run(60)
        q.hold("raw", False)
        q.run(40)
        return at

    def saved(at, no: int, stop: str, suffix="JPG") -> tuple:
        """The picture's log line as numbers, and the picture; the memory is free again"""
        assert q.wait(r"\[LIVEND\] pool free \d+ -> \d+", 60_000, at), log(at)[-2500:]
        m = re.search(r"\[LIVEND\] SAVED C:\\KPHB\\LIVEND\\(LND_\d+)\.JPG (\w+) (.*) stop=(\w+)", log(at))
        assert m and m[1] == f"LND_{no:04d}" and m[4] == stop, log(at)[-2500:]
        v = {k: int(x) for k, x in re.findall(r"(\w+)=(\d+)", m[3])}
        assert v["split"] == v["redo"] == 0 and v["f"] <= v["of"], m[0]
        before, after = map(int, re.search(r"pool free (\d+) -> (\d+)", log(at)).groups())
        assert after == before or stop == "lv" and after > before, f"memory not freed: {before} -> {after}"   # lv: its buffers go too
        q.run(300)
        p = Picture(folder / f"{m[1]}.{suffix}")
        p.sharp()
        print(f"  ok  {m[0][9:]}", flush=True)
        return v, p

    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(film))
    stock_limit = 6                       # still LV's exposure limit in frames, written by the firmware at each entry
    limit = lambda: read_u32(q, read_u32(q, read_u32(q, FAC + 4) + 0xAA4) + 0x6974)  # noqa: E731

    def slot_size():
        return read_u32(q, read_u32(q, FAC + 0x1C) + 0x118)

    if no_memory:
        launcher(1, r"\[LIVEND\] started Average frames=0 tiff=0 armed=1 live=0")
        live(True, 0x24)
        at = raw()
        assert re.search(r"\[LIVEND\] refused: needs \d+, pool max \d+", log(at)) and not folder.exists(), log(at)
        live(False)
        launcher(0, r"\[LIVEND\] stopped")
        print("  ok  too little memory: refused, nothing written", flush=True)

    # 12 frames, both files
    (sd / "KPHB/LIVEND.INI").write_text("frames=12\r\ntiff=1\r\n", newline="")
    launcher(-1 if no_memory else 0, r"\[LIVEND\] started Average frames=12 tiff=1 armed=1 live=0")
    live(True, 0x24)
    assert limit() == 1, limit()
    if len(sys.argv) > 1:
        q.screendump(sys.argv[1])
    v, jpg = saved(raw(), 1, "frames")
    assert v["f"] == 12, v
    tif = Picture(folder / "LND_0001.TIF")
    still = tif.sharp()
    for p, eps in ((jpg, 0.12), (tif, 0.02)):
        n = [12 * s for s in p.shares()]
        assert all(abs(x - round(x)) < eps for x in n) and sum(map(round, n)) == 12, (p.path.name, [f"{x:.2f}" for x in n])
    assert max(abs(a / 257 - b) for a, b in zip(still, jpg.sharp())) < 2.5
    size = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "stream=codec_name,width,height,pix_fmt", "-of", "csv=p=0",
                           str(tif.path)], capture_output=True, text=True, check=True).stdout.strip()
    assert size.startswith(f"tiff,{W},{H},rgb48"), size
    print(f"  ok  every stripe has whole 12ths of the light, {sum(round(12 * s) > 0 for s in tif.shares())} different frames; {v['pass']} ms = "
          f"about {v['pass']} M instructions per frame", flush=True)

    # Lighten, RAW to RAW; frames= counts here too, so without it from now on
    live(False)
    launcher(0, r"\[LIVEND\] stopped")
    assert slot_size() == 0x053617C0, f"live-view buffers not back to 6080x1334: {slot_size():#x}"
    (sd / "KPHB/LIVEND.INI").write_text("lighten=1\r\ntiff=1\r\n", newline="")
    live(True, 6)
    assert limit() == stock_limit, limit()
    print("  ok  stopped: stock drive mode, buffer size and exposure limit", flush=True)
    live(False)
    launcher(0, r"\[LIVEND\] started Lighten frames=0 tiff=1 armed=1 live=0")
    live(True, 0x24)
    at = raw()
    q.run(1500)
    raw()
    v, p = saved(at, 2, "raw")
    lit = [[s > 0.5 for s in p.shares(c)] for c in range(3)]
    assert all(min(abs(s), abs(s - 1)) < 0.03 for c in (0, 1) for s in p.shares(c)), p.shares()
    assert lit[0] == lit[1] and 2 <= sum(lit[0]) <= v["f"], (lit, v)
    k = lit[0].index(True)
    assert all(abs(p.at(k * SW, 200, c) - p.at(650, 450, c)) < 4 for c in range(3)), "the light lost its colour"
    print(f"  ok  lighten: {sum(lit[0])} stripes lit in {v['f']} frames, in full light and colour; {v['pass']} M instructions per frame", flush=True)

    # AF mode button: the settings, there Average; more frames than the sums hold
    at = len(q.log)
    q.press("afmode", 150)
    assert q.wait(r"\[MENU\] settings", 3000, at), log(at)
    q.run(300)
    for key in ("left", "ok"):
        q.press(key, 120)
        q.run(300)
    assert q.wait(r"\[LIVEND\] Average", 3000, at), log(at)
    q.run(200)
    at = raw()
    q.run(21_000)
    raw()
    v, p = saved(at, 3, "raw")
    assert v["f"] > 257 and v["of"] > v["f"] + 10, v     # 256 in a row, then every second one
    tif = Picture(folder / "LND_0003.TIF")       # 1/64 of the light is 3 steps of a JPEG
    tif.sharp()
    s = tif.shares()
    assert abs(sum(s) - 1) < 0.02 and min(s) > -0.001, (sum(s), s)
    # halved once: a frame from before counts half of one from after, which stands for two
    n = [2 * (128 + v["f"] - 256) * x for x in s]
    assert all(abs(x - round(x)) < 0.1 for x in n), [f"{x:.2f}" for x in n]
    print(f"  ok  {v['f']} frames: the whole time counts, together {sum(s):.3f} of the light", flush=True)

    # The other ends
    at = raw()
    q.run(700)
    q.press("sws", 200)
    saved(at, 4, "shutter")
    q.run(1500)
    at = raw()
    q.run(700)
    q.hold("live", False)
    saved(at, 5, "lv")
    q.run(1500)
    live(True, 0x24)
    at = raw()
    q.run(700)
    launcher(0, r"\[LIVEND\] stopped")
    saved(at, 6, re.search(r"\[LIVEND\] end: (\w+)", log(at))[1])
    assert q.wait(r"New Mode Id 3$", 20_000, at), log(at)[-1500:]
    q.run(1500)
    assert slot_size() == 0x053617C0 and read_u32(q, read_u32(q, read_u32(q, FAC + 4) + 0xA38) + 0x20) == 6
    print("  ok  stopped by the launcher in live view: it goes on with the stock mode", flush=True)
    live(False)
    (sd / "KPHB/LIVEND.INI").unlink()
    launcher(0, r"\[LIVEND\] started Average frames=0 tiff=0")
    live(True, 0x24)
    at = raw()
    q.run(700)
    q.hold("main", False)
    assert q.wait(r"PPU and DC/DC Shut Down", 20_000, at), log(at)[-2500:]
    saved(at, 7, "lv")
    print("  ok  power switch: saved before the supply goes", flush=True)
    free = set(re.findall(r"\[LIVEND\] start .* pool free (\d+)", q.text()))
    assert len(free) == 1, f"memory lost between exposures: {free}"
    no_firmware_errors(q)


if __name__ == "__main__":
    main()
