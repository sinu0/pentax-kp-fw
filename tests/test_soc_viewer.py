"""`soc view`: boots, serves the page, a MENU press over HTTP changes the frame (~15 s wall)."""
import json
import struct
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
proc = subprocess.Popen([sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "soc", "view", "--port", "0", "--quiet"],
                        cwd=ROOT, stdout=subprocess.PIPE, text=True)
try:
    line = proc.stdout.readline()
    assert line.startswith("viewer: http://127.0.0.1:"), line
    url = line.split()[1].rstrip("/")

    def get(path):
        with urllib.request.urlopen(url + path, timeout=10) as r:
            return r.read()

    def state():
        return json.loads(get("/state"))

    def wait_guest(ms):
        deadline = time.monotonic() + 60
        while (s := state())["guest_ms"] < ms:
            assert not s["stop"] and time.monotonic() < deadline, s
            time.sleep(0.2)
        return s

    assert b"<script>" in get("/") and b"MENU" in get("/")
    if (ROOT / "emu/soc/kp_rear.jpg").is_file():  # local only, not in git
        assert get("/body.jpg")[:2] == b"\xff\xd8"
    s = wait_guest(2000)  # no-lens boot: first frame ~1500 ms
    assert s["frames"] > 0, s
    status = get("/frame.png")
    # Quick click (down + up back-to-back with no delay, like a real mouse click) must still register
    for down in (True, False):
        req = urllib.request.Request(url + "/key", json.dumps({"name": "MENU", "down": down}).encode(), method="POST")
        assert json.loads(urllib.request.urlopen(req, timeout=10).read()) == {"ok": True}
    wait_guest(state()["guest_ms"] + 1000)
    menu = get("/frame.png")
    assert menu[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", menu[16:24]) == (720, 480)
    assert menu != status, "MENU did not change the frame"
    # Mode dial + e-dial rotation over HTTP
    req = urllib.request.Request(url + "/dial", json.dumps({"dial": "M"}).encode(), method="POST")
    assert json.loads(urllib.request.urlopen(req, timeout=10).read()) == {"ok": True}
    req = urllib.request.Request(url + "/dial", json.dumps({"turn": "fd", "steps": 2}).encode(), method="POST")
    assert json.loads(urllib.request.urlopen(req, timeout=10).read()) == {"ok": True}
    wait_guest(state()["guest_ms"] + 200)
    assert state()["dial"] == "M", state()
    bad = urllib.request.Request(url + "/key", b'{"name": "nokey", "down": true}', method="POST")
    try:
        urllib.request.urlopen(bad, timeout=10)
        raise AssertionError("unknown key accepted")
    except urllib.error.HTTPError as e:
        assert e.code == 400
    srcs = json.loads(get("/sources"))
    assert srcs["current"] == "logo:" and srcs["sources"][0]["kind"] == "test", srcs
    req = urllib.request.Request(url + "/upload?name=clip.mp4", b"\0" * 100, method="POST")
    up = json.loads(urllib.request.urlopen(req, timeout=10).read())
    req = urllib.request.Request(url + "/source", json.dumps({"spec": up["spec"]}).encode(), method="POST")
    assert json.loads(urllib.request.urlopen(req, timeout=10).read())["spec"] == up["spec"]
    assert json.loads(get("/sources"))["current"] == up["spec"] and state()["source"] == up["spec"]
    for spec in ("/nonexistent.mp4", None):
        bad = urllib.request.Request(url + "/source", json.dumps({"spec": spec}).encode(), method="POST")
        try:
            urllib.request.urlopen(bad, timeout=10)
            raise AssertionError("bad source accepted")
        except urllib.error.HTTPError as e:
            assert e.code == 400
    print("soc viewer ok", state())
finally:
    proc.terminate()
    proc.wait(10)
