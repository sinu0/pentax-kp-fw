"""Q2/Q3: `kpemu.py qemu view` on the real `kp` machine: the status screen shows up, and a dial turn, INFO and MENU each
change the frame (keys and dials go through the viewer's page endpoints). Then the `Live view` lever changes the frame (mode 2),
with a lavfi `testsrc` video set as the frame source (qom-set on /machine/kp-framesrc); mode 3 needs the sensor-link stub (Q4).
Skips without a QEMU build (live view part: without ffmpeg). Prints the viewer's own guest-time rate.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Qmp, spawn  # noqa: E402


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        spy = Path(tmp) / "spy"
        proc = spawn([sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "view", "--port", "0",
                                 "--dial", "M", "--lens", "kaf", "--qemu-arg=-qmp", f"--qemu-arg=unix:{spy},server=on,wait=off"],
                                cwd=ROOT, stdout=subprocess.PIPE, text=True, env={**os.environ, "KP_QEMU": str(QEMU)})
        try:
            url = proc.stdout.readline().split()[1].rstrip("/")
            qmp = Qmp(spy)

            def get(path):
                with urllib.request.urlopen(url + path, timeout=10) as r:
                    return r.read()

            def post(path, body):
                req = urllib.request.Request(url + path, json.dumps(body).encode(), method="POST")
                return json.loads(urllib.request.urlopen(req, timeout=10).read())

            def frame():
                return hashlib.md5(get("/frame.png")).hexdigest()

            def log():
                text = json.loads(get("/state"))["log"]
                return text if isinstance(text, str) else "\n".join(text)

            def settle(seconds=1.2):
                """The frame once it has not changed for `seconds`."""
                seen, since = frame(), time.monotonic()
                while time.monotonic() - since < seconds:
                    time.sleep(0.1)
                    if (now := frame()) != seen:
                        seen, since = now, time.monotonic()
                return seen

            def changes(action, what, seconds=6):
                before = settle()
                action()
                end = time.monotonic() + seconds
                while time.monotonic() < end:
                    if frame() != before:
                        return
                    time.sleep(0.1)
                raise AssertionError(f"{what} did not change the frame\n{log()[-800:]}")

            def click(name):
                post("/key", {"name": name, "down": True})
                time.sleep(0.4)
                post("/key", {"name": name, "down": False})

            for _ in range(100):  # the first status frame
                if "New Mode Id 1" in log():
                    break
                time.sleep(0.1)
            else:
                raise AssertionError(log()[-800:])
            first = settle(2)
            assert get("/frame.png")[:8] == b"\x89PNG\r\n\x1a\n" and json.loads(get("/state"))["frames"] > 1
            changes(lambda: post("/dial", {"turn": "fd", "steps": 3}), "e-dial turn")
            changes(lambda: click("INFO"), "INFO")
            click("INFO")
            changes(lambda: click("MENU"), "MENU")
            click("MENU")
            state = json.loads(get("/state"))
            print(f"status screen, e-dial, INFO and MENU ok; viewer rate: {state['speed']}, guest {state['guest_ms']} ms")

            # a held key stays down (the page sends keydown and keyup only), and the stream sends a JPEG
            bit = 1 << qmp.call("qom-get", path="/machine/kp-keys", property="key-names").split(",").index("up")
            post("/key", {"name": "Up", "down": True})
            time.sleep(1)
            assert qmp.call("qom-get", path="/machine/kp-keys", property="keys") & bit, "held Up is not down"
            post("/key", {"name": "Up", "down": False})
            time.sleep(0.4)
            assert not qmp.call("qom-get", path="/machine/kp-keys", property="keys") & bit, "Up stuck"

            def stream_frames(seconds):
                """Distinct JPEGs /stream.mjpg delivers in `seconds`."""
                got, buf, end = set(), b"", time.monotonic() + seconds
                with urllib.request.urlopen(url + "/stream.mjpg", timeout=10) as r:
                    r.fp.raw._sock.settimeout(1)
                    while time.monotonic() < end:
                        try:
                            buf += r.read1(1 << 16)
                        except OSError:
                            continue
                        while (a := buf.find(b"\xff\xd8")) >= 0 and (b := buf.find(b"\xff\xd9", a)) >= 0:
                            got.add(hashlib.md5(buf[a:b]).digest())
                            buf = buf[b + 2:]
                return len(got)

            assert stream_frames(1) >= 1, "no frame on /stream.mjpg"

            if shutil.which("ffmpeg"):
                clip = Path(tmp) / "clip.mp4"
                subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=640x480:rate=10",
                                "-t", "3", "-pix_fmt", "yuv420p", str(clip)], check=True)
                assert qmp.call("qom-set", path="/machine/kp-framesrc", property="source", value=str(clip)) == {}
                changes(lambda: post("/key", {"name": "Live view", "down": True}), "the live lever (mode 2, shooting guide)")
                # shortcut: mode 3 and the moving testsrc picture need the capture sensor link stub (SLVS-EC training, Q4): not checked
                print("live view: the lever leaves the status screen (mode 2)")
                time.sleep(2)
                distinct = stream_frames(3)
                assert distinct >= 6, f"live view stream: only {distinct} distinct frames in 3 s"
                print(f"live view stream: {distinct} distinct frames in 3 s")
            print("ok")
        finally:
            proc.terminate()
            proc.wait(10)


if __name__ == "__main__":
    main()
