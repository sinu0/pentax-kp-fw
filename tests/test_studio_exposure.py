"""KP Studio /api/exposure and State.battery against QEMU (lens=kaf, status screen; docs/usb-live.md "Exposure and
battery"). The values each step expects are the ones QEMU's LCD showed for the same input:
- `./kp usb exposure` (tools/kp_usb.read_exposure) and the server give the same answer;
- mode dial M: M 1/125 F8.0 ISO 100 0.0, battery "DC" (QEMU runs on the AC adapter: the LCD shows DC IN);
- front dial +1: 1/160; rear dial -1: F7.1; mode dial Av: Av, ISO "AUTO ..." (setting 0x69 is on);
- xvavset held + rear dial +2: EV +0.7; mode dial Tv: Tv, no aperture change needed.
Skips without a QEMU build or cargo."""
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tests"))

from emu.targets.qemu import QEMU  # noqa: E402
from test_studio_emu import SERVER, Api, boot, free_port  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

KEYS = "/machine/kp-keys"


def main():
    if not QEMU.exists() or not shutil.which("cargo"):
        print(f"skip: needs {QEMU} and cargo")
        return
    subprocess.run(["cargo", "build", "--release", "--manifest-path", str(ROOT / "studio/server/Cargo.toml")], check=True,
                   stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory(prefix="kp-exposure-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        q = boot(sd, root, sock)
        srv = log = None
        try:
            q.qom_set(KEYS, "dial", 15)   # M
            q.run(1500)
            cam = kp_usb.Camera(kp_usb.SocketLink(str(sock)))
            cam.open()
            tool = kp_usb.read_exposure(cam)
            cam.close()
            want = {"mode": "M", "shutter": "1/125", "aperture": "F8.0", "iso": "100", "ev": "0.0", "battery": "DC"}
            assert tool == want, tool

            log = open(Path(td) / "server.log", "wb")
            port = free_port()
            srv = subprocess.Popen([str(SERVER), "--emu", str(sock), "--port", str(port)], stdout=log, stderr=subprocess.STDOUT)
            api = Api(port)
            for _ in range(100):
                try:
                    api.state()
                    break
                except OSError:
                    time.sleep(0.1)

            def expect(what, **fields):
                end = time.time() + 15
                while True:
                    code, e = api.get("/api/exposure")
                    if code == 200 and all(e[k] == v if not callable(v) else v(e[k]) for k, v in fields.items()):
                        print(f"{what}: {e}")
                        return e
                    if time.time() > end:
                        raise AssertionError(f"{what}: {code} {e}")
                    time.sleep(0.3)

            expect("M", ok=True, **want)
            st = api.wait_state(lambda s: s["battery"] == "DC", 10, "State.battery")
            assert st["connected"], st
            q.qom_set(KEYS, "turn-fd", 1)
            expect("front dial +1", shutter="1/160", aperture="F8.0")
            q.qom_set(KEYS, "turn-rd", -1)
            expect("rear dial -1", shutter="1/160", aperture="F7.1")
            q.qom_set(KEYS, "dial", 6)
            expect("Av", mode="Av", aperture="F7.1", iso=lambda v: v is not None and v.startswith("AUTO"))
            q.hold("xvavset")
            q.run(300)
            q.qom_set(KEYS, "turn-rd", 2)
            q.run(800)
            q.hold("xvavset", False)
            expect("EV +2 clicks", mode="Av", ev="+0.7")
            q.qom_set(KEYS, "dial", 7)
            expect("Tv", mode="Tv", shutter=lambda v: v is not None and v.startswith("1/"), ev="+0.7")
        finally:
            if srv:
                srv.send_signal(signal.SIGINT)
                try:
                    srv.wait(timeout=10)
                finally:
                    if srv.poll() is None:
                        srv.kill()
            q.__exit__(None, None, None)
            if log:
                log.close()
                print((Path(td) / "server.log").read_text()[-800:])
    print("studio exposure ok: kp_usb and /api/exposure agree, M/Av/Tv, dials, EV, ISO AUTO, battery DC")


if __name__ == "__main__":
    main()
