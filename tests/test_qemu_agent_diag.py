"""AGENT.KPHB diagnostics over the emulator link (QEMU): KPHB_FRAME outside live view (Studio paces those 40+ ms apart) logs
no [F] slow-frame lines; the PTP task's log lines reach the mirrored log ring through the agent's mailbox; after usbstop +
usbstart the ExtTransferSvc boost runs again and `pri` still reports the PTP task's priority from before the first boost;
stock priorities come back 3 s after the last frame and when the USB session ends.
Run: .venv/bin/python -I tests/test_qemu_agent_diag.py. Skips without a QEMU build."""
import re
import sys
import tempfile
import time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session
from tools import kp_app, kp_usb

if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
with tempfile.TemporaryDirectory(prefix="kp-agentdiag-") as td:
    root, sd = kp_app.prepare("launcher", Path(td))
    (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
    sock = Path(td) / "hl.sock"
    with Session(sdcard=sd, root=root, lens="kaf", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
        assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            for _ in range(25):                       # status screen, frames 60 ms apart (gap > 30 ms each)
                cam.kphb_frame(0x0F)
                time.sleep(0.06)
            q.run(300)
            seq, text = cam.kphb_log(0)
            boost1 = text.count("ExtTransferSvc tid")
            f_lines = text.count("[F] gap")
            print(f"before restart: boost lines {boost1}, [F] lines without LV {f_lines}")
            at = len(q.log)
            cam.kphb_cmd(["usbstop", "usbstart"])
            assert q.wait(r"\[AGENT\] USB PTP session start", 15_000, at), q.text()[-1500:]
            q.run(500)
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            cam.kphb_frame(0x0F)
            q.run(300)
            seq2, text2 = cam.kphb_log(0)
            boost2 = text2.count("ExtTransferSvc tid")
            print(f"after restart: boost lines {boost2}")
            print("\n".join(l for l in text2.splitlines() if "ExtTransferSvc" in l))
            pri = cam.kphb_cmd(["pri"]).strip()
            print(pri)
            for _ in range(8):                         # no frames for > 3 s: stock priorities again (polled: slow host)
                q.run(1000)
                idle = cam.kphb_cmd(["pri"]).strip()
                if "no frame seen yet" in idle:
                    break
            seq3, text3 = cam.kphb_log(0)
            print(idle)
            cam.kphb_frame(0x0F)                       # boosted again, then the session ends within 3 s of the frame
            at = len(q.log)
            cam.kphb_cmd(["usbstop", "usbstart"])
            assert q.wait(r"\[AGENT\] USB PTP session start", 15_000, at), q.text()[-1500:]
            q.run(500)
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            xt = re.findall(r"ExtTransferSvc tid (\d+)", text2)[-1]
            ptp, pri0 = re.search(r"tid (\d+) was (\d+)", pri).groups()
            end_xt = cam.kphb_cmd([f"pri 0 {xt}"]).strip()
            end_ptp = cam.kphb_cmd([f"pri 0 {ptp}"]).strip()
            print(end_xt, end_ptp, sep="\n")
    assert f_lines == 0 and boost1 == 1 and boost2 == 2, (f_lines, boost1, boost2)
    assert " was 15 " not in pri, pri   # the original priority, not the boosted one
    assert "feed idle: PTP tasks back to stock priorities" in text3 and "no frame seen yet" in idle, (idle, text3[-500:])
    assert end_xt.endswith(" now 22") and end_ptp.endswith(f" now {pri0}"), (end_xt, end_ptp, pri0)
    print("qemu agent diag ok: no [F] lines without LV, boost again after a USB restart, pri reports the original priority, stock priorities after 3 s without frames and after a session that ends right after a frame")
