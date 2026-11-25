"""Q3: `kpemu.py qemu view` serves the viewer page on a running QEMU; keys, dials and frames go through QMP
(runs on the display and key devices alone, `-M kp-devtest`; skips without a QEMU build).
"""
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Qmp  # noqa: E402


def main():
    if not QEMU.exists() or b"kp-devtest" not in subprocess.run([str(QEMU), "-M", "help"], capture_output=True).stdout:
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        spy = Path(tmp) / "spy"   # a second QMP monitor to look at what the viewer did
        proc = subprocess.Popen([sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "view", "--port", "0",
                                 "--machine", "kp-devtest", "--dial", "Av", "--lens", "kaf",
                                 "--qemu-arg=-qmp", f"--qemu-arg=unix:{spy},server=on,wait=off"],
                                cwd=ROOT, stdout=subprocess.PIPE, text=True, env={**os.environ, "KP_QEMU": str(QEMU)})
        try:
            line = proc.stdout.readline()
            assert line.startswith("viewer: http://127.0.0.1:"), line
            url = line.split()[1].rstrip("/")
            qmp = Qmp(spy)

            def get(path):
                with urllib.request.urlopen(url + path, timeout=10) as r:
                    return r.read()

            def post(path, body):
                req = urllib.request.Request(url + path, json.dumps(body).encode(), method="POST")
                return json.loads(urllib.request.urlopen(req, timeout=10).read())

            def prop(name):
                return qmp.call("qom-get", path="/machine/kp-keys", property=name)

            def prop_fs(name):
                return qmp.call("qom-get", path="/machine/kp-framesrc", property=name)

            def until(check):
                for _ in range(100):
                    if check():
                        return
                    time.sleep(0.05)
                raise AssertionError(get("/state"))

            assert b"<script>" in get("/") and b"MENU" in get("/")
            until(lambda: json.loads(get("/state"))["frames"] > 0)
            state = json.loads(get("/state"))
            assert state["dial"] == "Av" and state["sfd"] == 7 and state["stop"] is None, state
            assert prop("lens") == "kaf"
            png = get("/frame.png")
            assert png[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", png[16:24]) == (720, 480)
            menu = 1 << prop("key-names").split(",").index("menu")
            assert post("/key", {"name": "MENU", "down": True}) == {"ok": True}
            until(lambda: prop("keys") & menu)
            post("/key", {"name": "MENU", "down": False})   # a quick click stays down for the CC's scans
            time.sleep(0.03)
            assert prop("keys") & menu
            until(lambda: not prop("keys") & menu)
            assert post("/key", {"name": "Release", "down": True}) == {"ok": True}   # half press + full press
            names = prop("key-names").split(",")
            both = 1 << names.index("sws") | 1 << names.index("swr")
            until(lambda: prop("keys") & both == both)
            post("/key", {"name": "Release", "down": False})
            until(lambda: not prop("keys") & both)
            post("/dial", {"dial": "M"})
            post("/dial", {"sfd": 2})
            post("/dial", {"turn": "fd", "steps": 3})
            until(lambda: json.loads(get("/state"))["dial"] == "M" and json.loads(get("/state"))["sfd"] == 2)
            assert prop("turn-fd") == 3
            bad = urllib.request.Request(url + "/key", b'{"name": "nokey", "down": true}', method="POST")
            try:
                urllib.request.urlopen(bad, timeout=10)
                raise AssertionError("unknown key accepted")
            except urllib.error.HTTPError as e:
                assert e.code == 400
            assert json.loads(get("/sources"))["current"] == "test:"   # the frame source device (kp-framesrc)
            req = urllib.request.Request(url + "/upload?name=pic.png", b"\x89PNG fake", method="POST")
            spec = json.loads(urllib.request.urlopen(req, timeout=10).read())["spec"]
            assert spec in [s["spec"] for s in json.loads(get("/sources"))["sources"]]   # upload landed in media-dir
            assert post("/source", {"spec": spec})["spec"] == spec and prop_fs("source") == spec
            try:
                post("/source", {"spec": "/nonexistent/clip.mp4"})
                raise AssertionError("missing file accepted")
            except urllib.error.HTTPError as e:
                assert e.code == 400
            assert "no such file" in json.loads(get("/state"))["source_error"]
            print("ok")
        finally:
            proc.terminate()
            proc.wait(10)


if __name__ == "__main__":
    main()
