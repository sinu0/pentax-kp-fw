"""KP Studio's interval job with exposure ramping (`ramp`, docs/kp-studio-api.md) against QEMU over the emulator link.
The scene's light is /machine scene-ev, which the firmware's own AE program turns into the meter reading of M mode.
- Sunset: 8 frames while the scene loses 1 EV a frame. Exif of the pictures: the exposure goes one way only, at most one
  step a frame, the shutter first (limit 1/60), then ISO; the job's message has the exposure and the trend; one file per
  frame (no extra shutter action); the camera is left at the last exposure and the job says so.
- Steady scene: 5 frames, the same exposure in all.
- Cancel: `cancelled`, the message says where the exposure was left, no key held.
- Refused (job `failed`, nothing shot): not in M, live view, Sensitivity Steps on whole EV (the pictures would jump).
- A shot of 8 s: /api/shoot answers after the exposure, with the camera back on the status screen.
Skips without a QEMU build or cargo."""
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]

from emu.kp.keys import parse_dial  # noqa: E402
from emu.targets.qemu import QEMU  # noqa: E402
from test_studio_emu import SERVER, Api, boot, free_port  # noqa: E402
from tools import kp_app  # noqa: E402

EVERY = 11  # s: a shot takes ~7 s here on a busy host


def secs(shutter):
    return 1 / float(shutter[2:]) if shutter.startswith("1/") else float(shutter.rstrip('"s'))


def main():
    if not QEMU.exists() or not shutil.which("cargo"):
        print(f"skip: needs {QEMU} and cargo")
        return
    subprocess.run(["cargo", "build", "--release", "--manifest-path", str(ROOT / "studio/server/Cargo.toml")], check=True,
                   stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory(prefix="kp-tl-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock, port = Path(td) / "hl.sock", free_port()
        q = boot(sd, root, sock)
        log = open(Path(td) / "server.log", "wb")
        srv = subprocess.Popen([str(SERVER), "--emu", str(sock), "--port", str(port), "--sessions-dir", str(Path(td) / "sessions")],
                               stdout=log, stderr=subprocess.STDOUT)
        api = Api(port)

        def scene(ev):
            q.qom_set("/machine", "scene-ev", ev)

        def dial(name):
            q.qom_set("/machine/kp-keys", "dial", parse_dial(name))
            end = time.time() + 15
            while api.get("/api/exposure")[1]["mode"] != name and time.time() < end:
                time.sleep(0.3)
            assert api.get("/api/exposure")[1]["mode"] == name

        def files():
            return sorted(p.name for p in (sd / "DCIM").rglob("*.JPG"))

        def job(frames, on_frame=lambda n, j: None, **ramp):
            """Runs the job; its last state, the messages seen, and (shutter, ISO) of each new picture by its Exif."""
            before = set(files())
            code, r = api.post("/api/jobs", {"type": "interval", "every_s": EVERY, "frames": frames, "bulb_s": None, "ramp": ramp})
            assert code == 200, r
            seen, msgs = 0, []
            end = time.time() + 60 + 2 * EVERY * frames
            while time.time() < end:
                j = next(x for x in api.get("/api/jobs")[1]["jobs"] if x["id"] == r["id"])
                if j["msg"] and j["msg"] not in msgs:
                    msgs.append(j["msg"])
                if j["done"] > seen:
                    seen = j["done"]
                    on_frame(seen, j)
                if j["state"] != "running":
                    break
                time.sleep(0.3)
            shots = []
            for name in sorted(set(files()) - before):
                path = next(f["path"] for f in api.get("/api/gallery")[1]["files"] if f["path"].endswith(name))
                e = api.get("/api/exif?path=" + urllib.parse.quote(path))[1]["exif"]
                shots.append((e["shutter"], int(e["iso"])))
            print(*msgs, f"-> {j}", shots, sep="\n  ", flush=True)
            return j, msgs, shots

        try:
            for _ in range(100):
                try:
                    api.state()
                    break
                except OSError:
                    time.sleep(0.1)
            api.wait_state(lambda s: s["connected"] and s["gui_mode"] == 1, 30, "connected on the status screen")

            # refused before the first frame
            j, _, shots = job(2, iso_max=800)
            assert j["state"] == "failed" and "mode dial to M" in j["msg"] and not shots, j   # P
            dial("M")
            api.post("/api/key", {"key": "live", "action": "down"})
            api.wait_state(lambda s: s["gui_mode"] == 3, 15, "live view")
            j, _, shots = job(2, iso_max=800)
            assert j["state"] == "failed" and "status screen" in j["msg"] and not shots, j
            api.post("/api/key", {"key": "live", "action": "up"})
            api.wait_state(lambda s: s["gui_mode"] == 1, 15, "status screen")

            j, _, shots = job(2, iso_max=800)
            assert j["state"] == "failed" and "Sensitivity Steps" in j["msg"] and not shots, j
            assert api.post("/api/setting", {"id": 0x174, "val": 1})[0] == 200

            # sunset: 1 EV darker after each frame
            scene(12)
            time.sleep(2)
            j, msgs, shots = job(8, lambda n, _: scene(12 - n), shutter_max_s=1 / 60, iso_max=3200)
            assert j["state"] == "done" and j["done"] == 8 and len(shots) == 8, (j, shots)
            assert shots[0] == ("1/125", 100), shots
            light = [secs(s) * iso for s, iso in shots]
            steps = [b / a for a, b in zip(light, light[1:])]
            assert all(0.99 < s < 1.35 for s in steps), f"one way, one 1/3 EV step a frame at most: {shots}"
            assert shots[-1][0] == "1/60" and shots[-1][1] > 100, f"the shutter to its limit, then ISO: {shots}"
            assert all(iso == 100 for s, iso in shots if s != "1/60"), shots
            assert any("falling" in m and "ISO" in m and "light -" in m for m in msgs), msgs
            left = api.get("/api/exposure")[1]
            assert j["msg"] == f"camera left at {left['shutter']} ISO {left['iso']} (started at 1/125 ISO 100)", (j, left)
            assert (left["shutter"], int(left["iso"])) == shots[-1], (left, shots)

            # steady scene: nothing changes
            time.sleep(1)
            j, msgs, steady = job(5, shutter_max_s=1, iso_max=3200)
            assert j["state"] == "done" and j["msg"] == "" and steady == [shots[-1]] * 5, (j, steady)
            assert all("steady" in m for m in msgs if "light" in m), msgs

            # cancel once the exposure has moved
            def cancel(n, j):
                scene(15)
                if n == 4:
                    assert api.call("DELETE", f"/api/jobs/{j['id']}")[0] == 200
            j, _, shots = job(20, cancel, shutter_max_s=1, iso_max=3200)
            assert j["state"] == "cancelled" and j["msg"].startswith("camera left at") and len(shots) == 4, (j, shots)
            assert shots[-1][1] < shots[0][1], f"brighter: ISO comes down first: {shots}"
            assert api.state()["held"] == [], api.state()

            # a long exposure is waited for
            while secs(api.get("/api/exposure")[1]["shutter"]) < 8:
                for _ in range(3):
                    api.post("/api/dial", {"dial": "fd", "val": -1})
                    time.sleep(0.4)
                time.sleep(1.1)   # /api/exposure follows once a second
            before, t = files(), time.time()
            code, r = api.post("/api/shoot", timeout=90)
            took = time.time() - t
            assert code == 200 and r["file"] and len(files()) == len(before) + 1, r
            mode = int(api.post("/api/cmd", {"lines": ["ping"]})[1]["out"].split("mode=")[1].split()[0])
            assert took > 8 and mode == 1, (took, mode)
            print(f"long exposure: {api.get('/api/exposure')[1]['shutter']}, answered after {took:.1f} s on GUI mode {mode}")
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
    print("ok")


if __name__ == "__main__":
    main()
