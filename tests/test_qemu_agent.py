"""USB test agent (agent.kphb) on QEMU: the PC drops C:\\KPHB\\AGENT.IN on the card (here: into the SD directory),
the agent runs it and writes AGENT.OUT; `press menu` goes through the stock key emulation and opens the menu
(mode 74), `peek` reads RAM. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-agent-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[AGENT\] resident", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms())
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(b"id 7\r\nping\r\npeek 0x40000000 8\r\npress menu\r\nbogus\r\n")
            assert q.wait(r"\[AGENT\] done", 5000, at), q.text()[-2000:]
            res = (sd / "KPHB/AGENT.OUT").read_text()
            assert not (sd / "KPHB/AGENT.IN").exists()
            assert (sd / "KPHB/CMD.TXT").exists(), "the boot shell-command file must survive the agent"
            lines = res.splitlines()
            assert lines[0] == "id 7" and lines[1].startswith("ping ok "), res
            assert "peek ok" in res and "press ok menu" in res and "bogus err" in res, res
            assert q.wait(r"New Mode Id 74$", 3000, at), q.text()[-2000:]
            # USB connect (menu app) -> AGENT.IN "usbstart" -> the agent starts ExtComApp's PTP session on its own
            # task; QEMU has no USB controller (mwusb_initialize fails) but the camera must keep working
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(b"id 8\r\nrun C:\\KPHB\\APPS\\USBCONN.KPHB\r\n")
            assert q.wait(r"\[AGENT\] USB PTP session start", 10_000, at), q.text()[-2000:]
            started = len(q.log)
            assert q.wait(r"\[AGENT\] done", 10_000, started), q.text()[-2000:]   # class switch: 2.5 s
            assert "usbstart ok task" in (sd / "KPHB/AGENT.OUT").read_text(), (sd / "KPHB/AGENT.OUT").read_text()
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(b"id 9\r\npress menu\r\n")
            assert q.wait(r"New Mode Id 1$", 5000, at), q.text()[-2000:]   # MENU leaves the menu: GuiApp still runs
    print("qemu agent ok: AGENT.IN taken, AGENT.OUT written, emulated MENU opened mode 74, USB session started")


if __name__ == "__main__":
    main()
