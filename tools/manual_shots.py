#!/usr/bin/env python3
"""Pictures of the camera's screen and of Prism Studio for docs/apps.md, docs/studio.md and the README, taken in QEMU:

    .venv/bin/python tools/manual_shots.py [--out DIR] [NAME ...]     (all: about 80 s; default DIR: docs/img/manual)

The scenes in live view are drawn here, so no photo needs a licence. Without a CAMERA=>SD backup the status screen shows
a red E000; KP_ADJUST=<backup folder> takes it away (nothing of the backup is visible in the pictures)."""
import argparse
import contextlib
import math
import multiprocessing
import os
import random
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.kp.keys import parse_dial  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.dng_sample import make_kp_dng  # noqa: E402
from tests.test_studio_emu import Api, SERVER, boot, free_port  # noqa: E402
from tools import kp_app, zeroflash_sd  # noqa: E402

W, H = 1440, 960


def ridge(seed, base, amp, rough=0.5):
    """A mountain line: midpoint displacement, one height per column."""
    rnd, n = random.Random(seed), 2048
    line = [0.0] * (n + 1)
    step, a = n, amp
    line[0], line[n] = rnd.uniform(-amp, amp) / 2, rnd.uniform(-amp, amp) / 2
    while step > 1:
        for i in range(step // 2, n, step):
            line[i] = (line[i - step // 2] + line[i + step // 2]) / 2 + rnd.uniform(-a, a)
        step, a = step // 2, a * rough
    return [base + line[x * n // W] for x in range(W)]


def mix(a, b, t):
    return tuple(p + (q - p) * t for p, q in zip(a, b))


def gradient(stops, t):
    for (t0, a), (t1, b) in zip(stops, stops[1:]):
        if t <= t1:
            return mix(a, b, (t - t0) / (t1 - t0))
    return stops[-1][1]


def lake(balloon=None):
    """Evening: sky, sun, three ridges, their reflection in a lake; `balloon`: (x, y) of a hot-air balloon."""
    shore, sun = 640, (1010, 190)
    layers = [(ridge(4, 400, 150), (126, 116, 150)), (ridge(9, 500, 110), (84, 82, 116)), (ridge(21, 585, 60), (38, 46, 62))]
    sky = [gradient([(0, (52, 92, 158)), (0.45, (150, 160, 186)), (0.75, (246, 186, 130)), (1, (255, 214, 150))], y / shore) for y in range(shore)]

    def land(x, y):
        for line, c in reversed(layers):
            if y >= line[x]:
                return mix(c, (214, 170, 140), 0.32 * min(1, (y - line[x]) / 160))
        d = math.hypot(x - sun[0], y - sun[1])
        c = mix(sky[y], (255, 240, 205), math.exp(-d / 130) * 0.9)
        return (255, 252, 236) if d < 34 else c
    top = [[land(x, y) for x in range(W)] for y in range(shore)]
    if balloon:
        bx, by = balloon
        for y in range(by - 80, by + 125):
            for x in range(bx - 80, bx + 80):
                dx, dy = (x - bx) / 74, (y - by) / 78
                width = 1 if dy < 0 else max(0.22, 1 - 0.72 * dy ** 1.4) if dy < 1.12 else 0
                inside = dx * dx + dy * dy < 1 if dy < 0 else abs(dx) < width
                if inside:
                    panel = int((dx / max(0.25, math.sqrt(max(0.05, 1 - dy * dy)) if dy < 0 else width) + 1) * 3.5) % 2
                    top[y][x] = mix((206, 44, 38) if panel else (250, 214, 92), (40, 16, 30), 0.45 * max(0, -dx) + 0.12)
                elif 1.32 < dy < 1.58 and abs(dx) < 0.17:
                    top[y][x] = (74, 48, 34)
                elif 1.12 <= dy <= 1.32 and 0.13 < abs(dx) < 0.17:
                    top[y][x] = (60, 44, 40)
    rnd = random.Random(5)
    rows = top[:]
    for y in range(shore, H):
        depth = (y - shore) / (H - shore)
        wob = math.sin(y * 0.9 + rnd.random()) * 9 * depth
        src = top[max(0, min(shore - 1, int(shore - 1 - (y - shore) * 1.55 + wob * 0.6)))]
        row = []
        for x in range(W):
            shift = int(wob + 5 * depth * math.sin(x * 0.05 + y * 0.45))
            row.append(mix(src[max(0, min(W - 1, x + shift))], (16, 34, 60), 0.30 + 0.38 * depth))
        rows.append(row)
    return rows


def night(big=False):
    """Stars, a faint Milky Way and a dark ridge; `big`: one bright star in the middle."""
    rnd = random.Random(12)
    line = ridge(31, 800, 90)
    rows = []
    for y in range(H):
        base = gradient([(0, (8, 12, 28)), (0.7, (20, 26, 48)), (1, (52, 46, 58))], y / H)
        row = []
        for x in range(W):
            if y >= line[x]:
                row.append((5, 6, 10))
                continue
            d = (x * 0.55 + y * 0.83 - 760) / 150
            glow = math.exp(-d * d) * (0.75 + 0.25 * math.sin(x * 0.011) * math.sin(y * 0.017 + 1))
            n = rnd.random() * 5
            row.append((base[0] + 44 * glow + n, base[1] + 38 * glow + n, base[2] + 46 * glow + n))
        rows.append(row)
    stars = [(rnd.randrange(8, W - 8), rnd.randrange(8, H - 8), rnd.random() ** 5 * 1.6 + 0.35) for _ in range(620)]
    if big:
        stars = [s for s in stars if math.hypot(s[0] - W / 2, s[1] - H / 2) > 160] + [(W // 2, H // 2, 3.4)]
    for sx, sy, m in stars:
        if sy > line[sx] - 6:
            continue
        r = 1.0 + m * 1.1
        tint = rnd.choice(((255, 255, 255), (214, 226, 255), (255, 236, 208)))
        for y in range(int(sy - 4 * r), int(sy + 4 * r) + 1):
            for x in range(int(sx - 4 * r), int(sx + 4 * r) + 1):
                if 0 <= x < W and 0 <= y < H:
                    k = min(1, 1.25 * math.exp(-((x - sx) ** 2 + (y - sy) ** 2) / (1.1 * r * r)))
                    rows[y][x] = mix(rows[y][x], tint, k)
    return rows


def save(path, rows):
    data = bytes(min(255, max(0, int(v))) for row in rows for p in row for v in p)
    path.write_bytes(b"P6\n%d %d\n255\n" % (W, H) + data)
    return str(path)


class Camera:
    """QEMU with a launcher card on which `app` (a name of zeroflash_sd.APPS) is the only one, or all of them (None)."""

    def __init__(self, out, app=None, files=(), scene=None, lens="kaf", dial=None):
        self.out, self.app, self.files, self.scene, self.lens, self.dial = out, app, files, scene, lens, dial

    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="kp-man-")
        with contextlib.redirect_stdout(None):
            root, self.sd = kp_app.prepare("launcher", Path(self.tmp.name))
        if self.app:
            entries = zeroflash_sd.APPS_INI.split("\r\n\r\n")
            (self.sd / "KPHB/APPS.INI").write_text(next(e for e in entries if e.startswith(f"[{self.app}]")) + "\r\n", newline="")
        for name, data in dict(self.files).items():
            (self.sd / name).parent.mkdir(parents=True, exist_ok=True)
            (self.sd / name).write_bytes(data)
        self.q = Session(sdcard=self.sd, root=root, lens=self.lens)
        self.q.__enter__()
        self.log(r"New Mode Id 1$", 15_000)
        self.q.run(1800)
        if self.dial:
            self.q.qom_set("/machine/kp-keys", "dial", parse_dial(self.dial))
        if self.scene:
            self.show(self.scene)
        return self

    def __exit__(self, *exc):
        self.q.__exit__(*exc)
        self.tmp.cleanup()

    def log(self, pattern, ms=8000, at=0):
        assert self.q.wait(pattern, ms, at), f"no {pattern!r} in:\n{self.q.text()[-2000:]}"

    def show(self, rows):
        self.n = getattr(self, "n", 0) + 1
        self.q.qom_set("/machine/kp-framesrc", "source", save(Path(self.tmp.name) / f"scene{self.n}.ppm", rows))

    def press(self, *keys, wait=300):
        for key in keys:
            self.q.press(key, 150)
            self.q.run(wait)

    def menu(self):
        at = len(self.q.log)
        self.q.hold("green")
        self.q.hold("info")
        self.log(r"\[MENU\] open", 3000, at)
        self.q.hold("green", False)
        self.q.hold("info", False)
        self.q.run(500)

    def start(self):
        """The only app on the card; the launcher closes by itself when it is a background app."""
        self.menu()
        self.press("ok", wait=1800)

    def live(self, ms=1500):
        at = len(self.q.log)
        self.q.hold("live")
        self.log(r"New Mode Id 3$", 25_000, at)
        self.q.run(ms)

    def shot(self, name):
        modes = re.findall(r"New Mode Id (\d+)$", self.q.text(), re.M)
        assert modes[-1] in ("1", "3", "28"), f"{name}: the camera is in mode {modes[-1]}"   # 28: under the launcher (INFO of its hotkey)
        self.q.screendump(self.out / f"{name}.png")
        print(f"  {name}.png", flush=True)


def launcher(out):
    with Camera(out) as c:
        c.menu()
        c.shot("launcher-apps")
        c.press("info")
        c.press("down", "down", "ok")
        c.shot("launcher-mods")


def settings(out):
    """The settings of two apps, as the AF mode button opens them in the launcher."""
    with Camera(out) as c:
        c.menu()
        c.press("right", "down")
        c.press("afmode")
        c.shot("settings-motion")
        c.press("menu", "down")
        c.press("afmode")
        c.shot("settings-timelapse")


def waveform(out):
    with Camera(out, "LV waveform", scene=lake((520, 250))) as c:
        c.start()
        c.live()
        c.shot("lv-waveform")


def tonecurve(out):
    with Camera(out, "Tone Curve", scene=lake((520, 250))) as c:
        c.start()
        c.live()
        c.shot("tone-curve")


def mjpeg(out):
    with Camera(out, "MJPEG Video", scene=lake((520, 250))) as c:
        c.start()
        c.press("green")
        c.shot("mjpeg-list")
        c.press("ok")
        c.live(2500)
        c.press("raw", wait=1500)
        c.shot("mjpeg-rec")


def livend(out):
    with Camera(out, "Live ND", scene=lake()) as c:
        c.start()
        c.live(2500)
        c.press("raw", wait=3000)
        c.shot("live-nd")


def focus(out):
    with Camera(out, "Fine Focus and Stack", scene=lake((520, 250))) as c:
        c.start()
        c.live()
        at = len(c.q.log)
        c.press("raw")
        c.log(r"\[FOCSTACK\] focus keys", 10_000, at)
        c.q.run(800)
        c.shot("fine-focus")


def motion(out):
    places = lake((520, 250)), lake((760, 330))
    with Camera(out, "Motion Shot", files={"KPHB/MOTION.INI": b"sens=9\r\n"}, scene=places[0]) as c:
        c.start()
        c.live()
        at = len(c.q.log)
        c.press("raw")
        for i in range(1, 9):   # the balloon jumps until the countdown is over and the app sees it (its mean is as bright as the sky: sens=9)
            c.show(places[i % 2])
            if c.q.wait(r"\[MOTION\] moved=", 1500, at):
                break
        c.shot("motion-shot")


def tracker(out):
    with Camera(out, "LV Tracker", scene=lake((720, 480))) as c:
        c.start()
        c.live()
        c.press("raw", wait=500)
        for i in range(1, 6):
            c.show(lake((720 + 24 * i, 480 - 30 * i)))
            c.q.run(400)
        c.shot("lv-tracker")


def timelapse(out):
    with Camera(out, "Time-lapse", lens="ka", dial="M", files={"KPHB/AGENT.IN": b"setting set 0x174 1\r\n"}) as c:
        c.start()
        c.press("raw", wait=9000)
        c.press("sws", wait=1200)
        c.shot("time-lapse")


def star(out, app, name, raw=False, drift=0):
    sky = night(True)
    with Camera(out, app, scene=sky) as c:
        c.start()
        c.live(2000)
        if raw:
            c.press("raw")
            for i in range(1, 13):   # both apps are done within 6 s
                if drift:
                    c.show([row[-i * drift:] + row[:-i * drift] for row in sky])
                c.q.run(500)
        c.shot(name)


def fwhm(out):
    star(out, "Star FWHM", "star-fwhm")


def staraf(out):
    star(out, "Star AF", "star-af", raw=True)


def astrotracer(out):
    star(out, "AstroTracer T3", "astrotracer", raw=True, drift=1)


def darkroom(out):
    dng = make_kp_dng([[200] * 96] * 64)
    for app, name in (("Trails ND HDR Focus", "trails"), ("Grad ND", "grad-nd"), ("Astro Process", "astro-process")):
        with Camera(out, app, files={f"DCIM/100_1223/IMGP{n:04d}.DNG": dng for n in range(20, 50)}) as c:
            c.start()
            c.shot(name)


def userbox(out):
    with Camera(out, "USER Mode BOX") as c:
        c.start()
        c.press("right", "down", "right", "down")
        c.shot("user-box")


def studio(out):
    """Prism Studio connected to QEMU, driven by the agent-browser CLI (npm install -g agent-browser)."""
    os.environ.pop("KP_ADJUST", None)   # Studio shows details of the files: nothing from a real camera in them
    with tempfile.TemporaryDirectory(prefix="kp-man-") as td:
        td, port, browser = Path(td), free_port(), f"kpman{os.getpid()}"
        env = {**os.environ, "AGENT_BROWSER_SESSION": browser}

        def web(*args):
            r = subprocess.run(["agent-browser", *map(str, args)], env=env, capture_output=True, text=True, timeout=40)
            assert r.returncode == 0, (args, r.stdout, r.stderr)
            return r.stdout.strip()

        def shot(name):
            web("wait", 700)
            web("screenshot", "--screenshot-format", "jpeg", "--screenshot-quality", 85, out / f"{name}.jpg")
            print(f"  {name}.jpg", flush=True)
        with contextlib.redirect_stdout(None):
            root, sd = kp_app.prepare("launcher", td)
        (sd / "KPHB/HOSTLINK.ON").write_text("manual\r\n")
        pictures = [save(td / f"{i}.ppm", rows) for i, rows in enumerate((lake((760, 330)), lake(), night(), lake((520, 250))))]
        q = boot(sd, root, td / "hl.sock")
        srv = subprocess.Popen([str(SERVER), "--emu", str(td / "hl.sock"), "--port", str(port), "--allow-shoot", "--sessions-dir", str(td / "sessions")],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        api = Api(port)
        try:
            for _ in range(100):
                with contextlib.suppress(OSError):
                    api.state()
                    break
                time.sleep(0.1)
            api.wait_state(lambda s: s["connected"] and s["gui_mode"] == 1, 30, "status screen")
            studio_pages(q, api, web, shot, port, pictures)
        finally:
            web("close")
            srv.terminate()
            srv.wait()
            q.__exit__()


def studio_pages(q, api, web, shot, port, pictures):
    api.post("/api/tether", {"on": True, "auto_download": True})
    api.post("/api/key", {"key": "live", "action": "down"})
    api.wait_state(lambda s: s["gui_mode"] == 3, 20, "live view")
    q.qom_set("/machine/kp-keys", "lens", "ka")   # manual focus: a shot without a focus search
    q.run(1500)
    for picture in pictures:
        q.qom_set("/machine/kp-framesrc", "source", picture)
        q.run(500)
        code, r = api.post("/api/shoot")
        assert code == 200 and r["file"], r
    web("set", "viewport", 1440, 900)
    web("open", f"http://127.0.0.1:{port}/")
    web("wait", 2500)
    shot("studio-capture")
    web("eval", "for (const id of ['t-peak', 't-wave', 't-grid']) document.getElementById(id).click();"
                "document.getElementById('t-wave').scrollIntoView({block: 'center'})")
    shot("studio-assist")
    web("click", "#tab-gallery")
    web("wait", 700)
    web("press", "p")
    web("press", "5")
    web("eval", "document.activeElement.blur()")
    web("wait", 4000)   # the "Rating saved" note goes
    shot("studio-library")
    web("click", "#tab-auto")
    shot("studio-automations")
    web("click", "#tab-tools")
    web("find", "role", "button", "click", "--name", "KPHB launcher")
    web("wait", 1500)
    shot("studio-body")


SHOTS = {f.__name__: f for f in (   # the longest first
    studio, tracker, motion, staraf, astrotracer, livend, timelapse, mjpeg, waveform, tonecurve, focus, fwhm, darkroom, launcher, settings, userbox)}


def run(name, out):
    t = time.monotonic()
    SHOTS[name](out)
    print(f"{name}: {time.monotonic() - t:.0f} s", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*", metavar="NAME", help=", ".join(SHOTS))
    ap.add_argument("--out", type=Path, default=ROOT / "docs/img/manual")
    a = ap.parse_args()
    if not QEMU.exists():
        raise SystemExit("run ./kp setup")
    a.out.mkdir(parents=True, exist_ok=True)
    with multiprocessing.Pool(4) as pool:
        pool.starmap(run, [(name, a.out) for name in a.names or SHOTS], chunksize=1)


if __name__ == "__main__":
    main()
