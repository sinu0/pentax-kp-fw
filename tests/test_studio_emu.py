"""KP Studio server against AGENT.KPHB in QEMU over the emulator link (`--emu`, docs/kp-studio-api.md v2):
- /api/state connected on the status screen; /ws/feed sends valid KFRM frames, and a later frame has 0 OSD bytes (the
  per-client OSD cache); /api/key menu -> GUI mode 74 and back to 1; /api/ls C:\\KPHB.
- the lever: /api/key live down -> live view (mode 3; composition adjust is off in QEMU), still 3 after 10 s, in
  State.held; a /ws/feed client asking {"flags": 0x2F} gets the LV at half size (360x240, flags_out 0x80, State.lv
  "360x240 half"), and 15 brings it back whole; live up -> 1. /api/dial md 4 (SW_md index) -> /api/exposure mode "Av"; md 255 gives the dial back.
- /api/shoot: the feed pauses while the shot runs, the answer names the new DCIM file, which is on the card; it is in
  /api/gallery, /api/thumb is a JPEG, /api/download saves it in the session folder.
- a job (focus pull) starts, a second one is refused (409), cancel ends it as `cancelled` with no key held.
- QEMU stopped (hung camera): camera calls fail within seconds, /api/state answers at once; it comes back.
- QEMU killed: /api/state says disconnected with a reason, camera calls answer 503 at once; QEMU started again: the
  server reconnects on its own.
Skips without a QEMU build or cargo."""
import base64
import json
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, mods_ini  # noqa: E402

SERVER = ROOT / "studio/server/target/release/kp-studio"


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Api:
    def __init__(self, port):
        self.base = f"http://127.0.0.1:{port}"

    def call(self, method, path, body=None, timeout=60):
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(self.base + path, data=data, method=method, headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                raw, code, ctype = r.read(), r.status, r.headers.get("Content-Type", "")
        except urllib.error.HTTPError as e:
            raw, code, ctype = e.read(), e.code, e.headers.get("Content-Type", "")
        return code, (json.loads(raw) if "json" in ctype else raw)

    def get(self, path, **kw):
        return self.call("GET", path, **kw)

    def post(self, path, body=None, **kw):
        return self.call("POST", path, body or {}, **kw)

    def state(self):
        return self.get("/api/state")[1]

    def wait_state(self, pred, seconds, what):
        end = time.time() + seconds
        while time.time() < end:
            st = self.state()
            if pred(st):
                return st
            time.sleep(0.2)
        raise AssertionError(f"{what}: {st}")


class Ws:
    """The smallest WebSocket client the test needs (binary/text frames, client frames masked)."""

    def __init__(self, port, path):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall(f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
        self.f = self.sock.makefile("rb")
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            head += self.f.read(1)
        assert head.startswith(b"HTTP/1.1 101"), head

    def recv(self):
        b0, b1 = self.f.read(2)
        n = b1 & 0x7F
        if n == 126:
            n, = struct.unpack(">H", self.f.read(2))
        elif n == 127:
            n, = struct.unpack(">Q", self.f.read(8))
        return b0 & 0x0F, self.f.read(n)

    def send_text(self, text):
        data, mask = text.encode(), os.urandom(4)
        assert len(data) < 126
        self.sock.sendall(bytes([0x81, 0x80 | len(data)]) + mask + bytes(c ^ mask[i % 4] for i, c in enumerate(data)))

    def frame(self):
        while True:
            op, data = self.recv()
            if op == 2:
                return data

    def close(self):
        self.sock.close()


def kfrm(b):
    h = struct.unpack_from("<12I", b)
    assert h[0] == 0x4D52464B, hex(h[0])
    assert len(b) == 48 + h[5] + h[8] + h[11], (len(b), h)
    return h


def boot(sd, root, sock):
    sock.unlink(missing_ok=True)
    q = Session(sdcard=sd, root=root, lens="kaf", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]).__enter__()
    assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 20_000), q.text()[-1500:]
    return q


def main():
    if not QEMU.exists() or not shutil.which("cargo"):
        print(f"skip: needs {QEMU} and cargo")
        return
    subprocess.run(["cargo", "build", "--release", "--manifest-path", str(ROOT / "studio/server/Cargo.toml")], check=True,
                   stdout=subprocess.DEVNULL)
    t_start = time.time()
    with tempfile.TemporaryDirectory(prefix="kp-studio-emu-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        port = free_port()
        q = boot(sd, root, sock)
        log = open(Path(td) / "server.log", "wb")
        srv = subprocess.Popen([str(SERVER), "--emu", str(sock), "--port", str(port), "--sessions-dir", str(Path(td) / "sessions")], stdout=log, stderr=subprocess.STDOUT)
        api = Api(port)
        try:
            for _ in range(100):
                try:
                    api.state()
                    break
                except OSError:
                    time.sleep(0.1)
            st = api.wait_state(lambda s: s["connected"] and s["gui_mode"] == 1, 30, "connected on the status screen")
            assert st["usb"] == "emu" and st["error"] is None and st["uptime_ms"] > 0, st
            assert st["focus_pos"] == 0 and st["tether"] == {"on": True, "auto_download": False} and st["job"] is None, st

            # feed: valid frames, then the OSD cache
            feed = Ws(port, "/ws/feed")
            first = kfrm(feed.frame())
            assert first[1] & 0x60 and first[8] + first[11] > 0, first   # an active OSD, sent in full
            later = [kfrm(feed.frame()) for _ in range(10)]
            assert any(h[8] == h[11] == 0 for h in later), [(h[8], h[11]) for h in later]
            print(f"feed: first frame {48 + first[5] + first[8] + first[11]} B, later OSD bytes {[h[8] + h[11] for h in later]}")
            frames = []   # (host time, ticks) of every frame from here on
            stop = threading.Event()

            def pump():
                while not stop.is_set():
                    try:
                        frames.append((time.time(), kfrm(feed.frame())[2]))
                    except (OSError, ValueError, struct.error):
                        return
            threading.Thread(target=pump, daemon=True).start()

            # keys
            assert api.post("/api/key", {"key": "menu", "ms": 120}) == (200, {"ok": True})
            api.wait_state(lambda s: s["gui_mode"] == 74, 10, "menu")
            api.post("/api/key", {"key": "menu", "ms": 120})
            api.wait_state(lambda s: s["gui_mode"] == 1, 10, "back to the status screen")

            # the lever: `live` held = live view as long as it is held; released -> the physical lever (still) again
            assert api.post("/api/key", {"key": "live", "action": "down"}) == (200, {"ok": True})
            st = api.wait_state(lambda s: s["gui_mode"] == 3, 15, "live view while live is held")
            assert st["held"] == ["live"], st
            t = time.time()
            while time.time() - t < 10:
                st = api.state()
                assert st["gui_mode"] == 3, f"live view ended after {time.time() - t:.1f} s with live held: {st}"
                time.sleep(0.5)
            # half size LV on request, whole again after
            feed2 = Ws(port, "/ws/feed")
            for flags, wh, half, name in ((0x2F, (240 << 16) | 360, 0x80, "360x240 half"), (15, (480 << 16) | 720, 0, "720x480")):
                feed2.send_text(json.dumps({"flags": flags}))
                end = time.time() + 10
                while (h := kfrm(feed2.frame()))[4] != wh and time.time() < end:
                    pass
                assert h[4] == wh and h[1] & 0x81 == 0x01 | half and h[5] == (wh & 0xFFFF) * (wh >> 16) * 3 // 2, h
                api.wait_state(lambda s: s["lv"] == name, 5, f"State.lv {name}")
            feed2.close()
            print("feed: LV half size on {\"flags\": 0x2F} (360x240, 129600 B), whole again on 15")
            assert api.post("/api/key", {"key": "live", "action": "up"}) == (200, {"ok": True})
            st = api.wait_state(lambda s: s["gui_mode"] == 1, 15, "status screen after live is released")
            assert st["held"] == [], st
            print("lever: live held -> mode 3 for 10 s, released -> 1")

            # mode dial: /api/dial md takes the SW_md index (4 = Av), not the 4-bit dial code (6)
            assert api.post("/api/dial", {"dial": "md", "val": 4}) == (200, {"ok": True})
            end = time.time() + 10
            while (exp := api.get("/api/exposure")[1])["mode"] != "Av" and time.time() < end:
                time.sleep(0.3)
            assert exp["mode"] == "Av", exp
            assert api.post("/api/dial", {"dial": "md", "val": 255})[0] == 200   # end the emulation: the dial is QEMU's again
            print(f"mode dial: md 4 -> {exp}")

            # runtime mods (the Mods card in the Dev tab): on, the word in RAM, all off
            def mod(args):
                code, r = api.post("/api/cmd", {"lines": [f"mod {args}"]})
                assert code == 200 and r["out"].startswith("mod ok"), r
                return mods_ini.states(r["out"]), int(q.qmp.hmp("xp /1wx 0x4052255c").split(":")[1], 16)
            got, word = mod("zebra_high 240")
            assert got["zebra_high"]["state"] == "on" and word == 0xE30020F0, (got, hex(word))
            got, word = mod("off")
            assert all(m["state"] == "off" for m in got.values()) and word == 0xE5D02000, (got, hex(word))
            print("mods: zebra_high on and all off over /api/cmd, seen in RAM")

            code, ls = api.get("/api/ls?path=" + urllib.parse.quote("C:\\KPHB"))
            assert code == 200 and "AGENT.KPH" in {e["name"] for e in ls["entries"]}, ls

            # shoot: the feed pauses, the file comes back
            t0 = time.time()
            code, shot = api.post("/api/shoot")
            t1 = time.time()
            assert code == 200 and shot["ok"], shot
            # polling stops before the shutter and resumes once the camera rests again (or after 5 s): a gap
            times = [t0] + [t for t, _ in frames if t0 < t < t1] + [t1]
            gap = max(b - a for a, b in zip(times, times[1:]))
            assert gap > 1.0, f"the feed did not pause during the shot (longest gap {gap:.2f} s in {t1 - t0:.1f} s)"
            assert shot["file"] and shot["file"].startswith("C:\\DCIM\\"), shot
            on_card = sd / shot["file"][3:].replace("\\", "/")
            assert on_card.is_file() and on_card.stat().st_size > 10_000, (on_card, on_card.is_file() and on_card.stat().st_size)
            time.sleep(1)
            assert frames and frames[-1][0] > t1, "the feed did not resume"
            print(f"shoot: {shot['file']} in {t1 - t0:.1f} s, feed paused for {gap:.1f} s")
            # the camera is free again: status screen, and a key works (the old agent left swr down, GUI on 259)
            api.wait_state(lambda s: s["gui_mode"] == 1, 10, "status screen after the shot")
            api.post("/api/key", {"key": "menu", "ms": 120})
            api.wait_state(lambda s: s["gui_mode"] == 74, 10, "menu after the shot")
            api.post("/api/key", {"key": "menu", "ms": 120})
            api.wait_state(lambda s: s["gui_mode"] == 1, 10, "back after the shot")

            code, gal = api.get("/api/gallery")
            assert code == 200 and shot["file"] in [f["path"] for f in gal["files"]], gal
            code, jpg = api.get("/api/thumb?path=" + urllib.parse.quote(shot["file"]))
            assert code == 200 and jpg[:2] == b"\xff\xd8", (code, jpg[:40])
            code, dl = api.post("/api/download", {"path": shot["file"]})
            assert code == 200, dl
            code, back = api.get("/" + dl["local"])
            assert back == on_card.read_bytes(), (code, len(back))
            code, r = api.post("/api/rate", {"local": dl["local"], "rating": 4, "pick": True})
            assert code == 200, r
            print(f"gallery: {len(gal['files'])} files, thumb {len(jpg)} B, download {dl['local']}")

            # a job: start (in live view: focus jobs are refused elsewhere), refuse a second, cancel
            assert api.post("/api/jobs", {"type": "pull", "from": 0, "to": 40, "duration_s": 1})[0] == 400
            assert api.post("/api/key", {"key": "live", "action": "down"})[0] == 200
            api.wait_state(lambda s: s["gui_mode"] == 3, 15, "live view for the job")
            code, job = api.post("/api/jobs", {"type": "pull", "from": 0, "to": 40, "duration_s": 20, "ease": "inout"})
            assert code == 200, job
            assert api.post("/api/jobs", {"type": "pull", "from": 0, "to": 1, "duration_s": 1})[0] == 409
            time.sleep(1.0)
            assert api.call("DELETE", f"/api/jobs/{job['id']}")[0] == 200
            end = time.time() + 10
            while time.time() < end:
                jobs = api.get("/api/jobs")[1]["jobs"]
                if jobs[-1]["state"] != "running":
                    break
                time.sleep(0.2)
            assert jobs[-1]["state"] == "cancelled", jobs
            assert api.post("/api/key", {"key": "live", "action": "up"})[0] == 200
            api.wait_state(lambda s: s["gui_mode"] == 1, 15, "status screen after the job")
            assert api.state()["job"] is None and api.post("/api/key", {"key": "lv"})[0] == 400
            print(f"job: {jobs[-1]}")
            stop.set()
            feed.close()

            # the camera hangs (guest stopped, socket open): HTTP still answers, a camera call fails within seconds
            q.qmp.call("stop")
            t = time.time()
            code, r = api.get("/api/ls?path=" + urllib.parse.quote("C:\\KPHB"), timeout=30)
            hung = time.time() - t
            assert code in (502, 503) and r["error"] and hung < 12, (code, r, hung)
            t = time.time()
            api.state()
            assert time.time() - t < 0.5
            q.qmp.call("cont")
            api.wait_state(lambda s: s["connected"] and s["error"] is None, 40, "back after the hang")
            assert api.get("/api/ls?path=" + urllib.parse.quote("C:\\KPHB"))[0] == 200
            print(f"hung camera: /api/ls {code} after {hung:.1f} s ({r['error']!r}), then back")

            # QEMU dies: fast 503s, then reconnect
            q.proc.kill()
            q.proc.wait()
            q.__exit__(None, None, None)
            st = api.wait_state(lambda s: not s["connected"], 15, "disconnect noticed")
            assert st["error"], st
            t = time.time()
            code, r = api.get("/api/ls?path=" + urllib.parse.quote("C:\\KPHB"), timeout=10)
            assert code == 503 and not r["ok"] and r["error"] and time.time() - t < 2, (code, r, time.time() - t)
            print(f"QEMU killed: {st['error']!r}, /api/ls {code} in {time.time() - t:.2f} s")
            q = boot(sd, root, sock)
            st = api.wait_state(lambda s: s["connected"] and s["gui_mode"] == 1, 40, "reconnected")
            assert api.get("/api/ls?path=" + urllib.parse.quote("C:\\KPHB"))[0] == 200
            print(f"reconnected: uptime {st['uptime_ms']} ms")
        finally:
            srv.send_signal(signal.SIGINT)
            try:
                srv.wait(timeout=10)
            finally:
                if srv.poll() is None:
                    srv.kill()
                q.__exit__(None, None, None)
                log.close()
        print((Path(td) / "server.log").read_text()[-1500:])
        assert srv.returncode == 0, srv.returncode
    print(f"studio emu ok in {time.time() - t_start:.0f} s: state, feed + OSD cache, keys, ls, shoot pauses the feed, gallery, "
          "thumb, download, rate, job cancel, QEMU kill -> 503 -> reconnect")


if __name__ == "__main__":
    main()
