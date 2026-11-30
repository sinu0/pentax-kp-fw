"""A Studio shot (/api/shoot, KP Studio server over the emulator link) from live view with an AF lens (`kaf`) writes a
file: the server holds the half press until the firmware's contrast-AF search ends (ContrastAfService +0x154, read with
KPHB_PEEK) and only then presses the shutter fully. The old fixed 400 ms half press came before the end of the search
(1.5-6 guest s, tests/test_qemu_lv_af.py), and focus priority dropped the full press: no file. MTTCG, as `./kp studio
--emu`: the server's waits are host time, and under icount (guest ~4x slower) the first search after entering live view
outlasted the 3 s LV_AF_FRESH cap (`no search seen`, no file); the drive no longer starves under MTTCG
(docs/af-loop-model.md 4.1). Skips without a QEMU build or cargo."""
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_studio_emu import SERVER, Api, free_port  # noqa: E402
from tools import kp_app  # noqa: E402

AF = "/machine/kp-af"


def main():
    if not QEMU.exists() or not shutil.which("cargo"):
        print(f"skip: needs {QEMU} and cargo")
        return
    subprocess.run(["cargo", "build", "--release", "--manifest-path", str(ROOT / "studio/server/Cargo.toml")], check=True,
                   stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory(prefix="kp-lvafshot-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock, port = Path(td) / "hl.sock", free_port()
        logf = Path(td) / "server.log"
        with Session(sdcard=sd, root=root, lens="kaf",
                     args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q, open(logf, "wb") as log:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
            srv = subprocess.Popen([str(SERVER), "--emu", str(sock), "--port", str(port), "--sessions-dir", str(Path(td) / "s")],
                                   stdout=log, stderr=subprocess.STDOUT)
            api = Api(port)
            try:
                for _ in range(100):
                    try:
                        api.state()
                        break
                    except OSError:
                        time.sleep(0.1)
                api.wait_state(lambda s: s["connected"] and s["gui_mode"] == 1, 60, "connected on the status screen")
                assert api.post("/api/key", {"key": "live", "action": "down"}) == (200, {"ok": True})
                api.wait_state(lambda s: s["gui_mode"] == 3, 60, "live view")
                q.run(1500)
                q.qom_set(AF, "target", q.qom_get(AF, "pos") + 400)
                q.run(200)   # the subject moves before the half press (test_qemu_lv_af.py)
                at, t0 = len(q.log), time.time()
                code, shot = api.post("/api/shoot", timeout=120)
                took = time.time() - t0
                q.run(200)
                af = [line for _, line in q.log[at:] if "liveview: contrast AF" in line]
                assert code == 200 and shot["ok"] and shot["file"], (code, shot, af, q.text()[-1500:])
                on_card = sd / shot["file"][3:].replace("\\", "/")
                assert on_card.is_file() and on_card.stat().st_size > 10_000, on_card
                assert af and "in focus" in af[0] and "out of" not in af[0], af
                assert api.post("/api/key", {"key": "live", "action": "up"}) == (200, {"ok": True})
            finally:
                srv.send_signal(signal.SIGINT)
                try:
                    srv.wait(timeout=10)
                finally:
                    if srv.poll() is None:
                        srv.kill()
        text = logf.read_text()
        assert "live-view AF in focus" in text, text[-1500:]
        print(f"{af[0].removeprefix('qemu: ')}; {shot['file']} {on_card.stat().st_size} bytes in {took:.1f} s; server: "
              + next(line for line in text.splitlines() if "live-view AF" in line))
    print("qemu lv af shot ok")


if __name__ == "__main__":
    main()
