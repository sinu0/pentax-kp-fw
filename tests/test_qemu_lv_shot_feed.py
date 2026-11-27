"""A shot from live view while a client keeps pulling KPHB_FRAME with the HW JPEG flag (KP Studio's LV JPG), over the
emulator link: the agent must not encode LV on the JPEG codec while the camera's own capture uses it. Before the fix
(2026-11-27) an encode during the shot (GUI 259 / 4) hung the camera in WaitProcessMode (7) with no file, and Studio's
feed froze. Lens `none` (no focus priority, so the full press always shoots). Skips without a QEMU build."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

SHOT = ["hold sws", "sleep 400", "hold swr", "sleep 150", "release swr", "release sws"]   # Studio's (studio/server/src/jobs.rs)
FLAGS = 0x4F   # LV, OSD0, OSD1, RLE, HW JPEG


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvshotfeed-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        with Session(sdcard=sd, root=root, lens="none", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                cam.kphb_cmd(["hold live"])
                assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
                for _ in range(20):
                    assert cam.kphb_frame(FLAGS)["lv_len"], "no LV before the shot"
                    q.run(50)
                at = len(q.log)
                cam.kphb_cmd(SHOT, async_run=True)
                for _ in range(200):                       # frames all through the shot, as a busy client would
                    fr = cam.kphb_frame(FLAGS)
                    q.run(50)
                    if fr["gui_mode"] == 3 and any("New Mode Id 4" in line for _, line in q.log[at:]):
                        break
                modes = [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"New Mode Id (\d+)$", line))]
                q.run(500)
                lv = cam.kphb_frame(FLAGS)["lv_len"]
                text = q.text()
        jpgs = sorted(sd.rglob("*.JPG"))
    assert "HW JPEG: no answer" not in text, "the agent's LV encode timed out during the shot"
    assert modes[:3] == [259, 4, 3], f"modes {modes} (7 = hung in WaitProcessMode)\n{text[-1500:]}"
    assert len(jpgs) == 1, jpgs
    assert lv, "no LV after the shot"
    print(f"qemu lv shot feed ok: modes {modes[:3]}, {jpgs[0].name}, LV frames before, during and after the shot")


if __name__ == "__main__":
    main()
