"""Browser-viewer benchmark: frames reaching a browser-like client and guest s per host s.

    .venv/bin/python -I tools/qemu/bench_view.py doom|live [--seconds 15]   (KP_QEMU picks the QEMU build)

doom: the KPHB loader firmware, a card with doom.kphb + DOOM1.WAD, E1M1 started, the Up key held while measuring.
live: the Live view lever with a 1280x720 30 fps lavfi clip as frame source.
The client counts what the page would draw: JPEGs of /stream.mjpg when the viewer has it, else the page's old way
(poll /state, fetch /frame.png when `frames` changed).
"""
import argparse
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Qmp, spawn  # noqa: E402
from tools import kpmod, pfw  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario", choices=["doom", "live"])
    ap.add_argument("--seconds", type=float, default=15)
    opts = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="kp-bench-") as td:
        tmp = Path(td)
        root, card = ROOT / "unpacked", []
        if opts.scenario == "doom":
            kpmod.build(["dump"], tmp / "kp_hb.bin")
            root = tmp / "unpacked"
            with contextlib.redirect_stdout(io.StringIO()):
                pfw.unpack(tmp / "kp_hb.bin", root)
            (tmp / "sd/KPHB").mkdir(parents=True)
            shutil.copy2(ROOT / "mods/assets/kphb/doom.kphb", tmp / "sd/KPHB/AUTOEXEC.BIN")
            shutil.copy2(ROOT / "ext/dl/doom1.wad", tmp / "sd/KPHB/DOOM1.WAD")
            card = ["--sdcard", str(tmp / "sd")]
        spy = tmp / "spy"
        proc = spawn([sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "view", "--port", "0", "--dial", "M", "--lens", "kaf",
                      "--root", str(root), *card, "--qemu-arg=-qmp", f"--qemu-arg=unix:{spy},server=on,wait=off"],
                     cwd=ROOT, stdout=subprocess.PIPE, text=True, env={**os.environ, "KP_QEMU": str(QEMU)})
        try:
            url = proc.stdout.readline().split()[1].rstrip("/")
            qmp = Qmp(spy)
            guest = lambda: qmp.call("qom-get", path="/machine/kp-keys", property="guest-ms")  # noqa: E731
            get = lambda p, t=10: urllib.request.urlopen(url + p, timeout=t).read()  # noqa: E731

            def post(path, body):
                urllib.request.urlopen(urllib.request.Request(url + path, json.dumps(body).encode(), method="POST"), timeout=10).read()

            def log():
                text = json.loads(get("/state"))["log"]
                return text if isinstance(text, str) else "\n".join(text)

            if opts.scenario == "doom":
                for _ in range(300):
                    if "[DOOM] frame 3" in log():
                        break
                    time.sleep(0.1)
                else:
                    raise SystemExit("Doom did not start\n" + log()[-800:])
                while guest() < 1700:
                    time.sleep(0.1)
                for _ in range(4):
                    post("/key", {"name": "OK", "down": True})
                    time.sleep(0.15)
                    post("/key", {"name": "OK", "down": False})
                    time.sleep(0.35)
                time.sleep(1)
                post("/key", {"name": "Up", "down": True})
            else:
                clip = tmp / "clip.mp4"
                subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=1280x720:rate=30", "-t", "30",
                                "-pix_fmt", "yuv420p", str(clip)], check=True)
                qmp.call("qom-set", path="/machine/kp-framesrc", property="source", value=str(clip))
                time.sleep(2)
                post("/key", {"name": "Live view", "down": True})
                time.sleep(4)
            g0, t0, n, end = guest(), time.monotonic(), 0, time.monotonic() + opts.seconds
            try:
                stream = urllib.request.urlopen(url + "/stream.mjpg", timeout=10)
            except OSError:
                stream = None
            if stream:
                buf = b""
                stream.fp.raw._sock.settimeout(1)
                while time.monotonic() < end:
                    try:
                        chunk = stream.read1(1 << 16)
                    except OSError:
                        continue
                    n += (buf + chunk).count(b"\xff\xd8")
                    buf = chunk[-1:]
            else:
                seen = json.loads(get("/state"))["frames"]
                while time.monotonic() < end:
                    frames = json.loads(get("/state"))["frames"]
                    if frames != seen:
                        seen, n = frames, n + 1
                        get("/frame.png")
                    time.sleep(0.25)   # the page's poll period
            dt = time.monotonic() - t0
            print(f"{opts.scenario}: {n / dt:.1f} frames/s at the client ({'stream' if stream else 'png poll'}), "
                  f"guest {(guest() - g0) / 1000 / dt:.2f} guest s per host s")
        finally:
            proc.terminate()
            proc.wait(10)


if __name__ == "__main__":
    main()
