"""USB full-control agent (agent.kphb) on QEMU:
- Verifies AGENT.KPHB registers all 10 custom KPHB PTP ops (0x9F00..0x9F09) in PtpInstanceHolder.
- Verifies AGENT.IN -> AGENT.OUT, key emulation (MENU -> mode 74), dial emulation (rd), setting get,
  debug shell execution with captured stdout (`shell USB_status`), and RAM peek/poke32.
- Verifies `usbstart` (via USBCONN.KPHB) starts ExtComApp with order 0x19 -> PTP class 2 (+0x92=2,
  +0x93=2) -> mwusb class 3 at 0x41000adc (PID 0x017f, never MSC!), while GuiApp keeps running.
- Verifies `usbstop` cleanly tears down USB and a second `usbstart` succeeds cleanly.
- Verifies `ptptest`: exercises all 10 custom PTP opcodes (KPHB_INFO, PEEK, POKE, CMD, CMD_RES,
  FS_PATH + FWDC safety guard, FS_WRITE, FS_READ, FS_LS, LOG) end-to-end through the real firmware
  PtpInstanceHolder, TranslateBuffer, PtpResponse, and FAT filesystem.
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402


def main():
    kp_usb.selftest()
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-agent-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[AGENT\] registered 10 KPHB PTP ops", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms())

            # 1. Basic commands + shell stdout capture + dial + setting + menu key
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(
                b"id 7\r\n"
                b"ping\r\n"
                b"peek 0x40000000 8\r\n"
                b"setting get 0x2c3\r\n"
                b"setting set 0x2f8 1\r\n"
                b"shell USB_status\r\n"
                b"shell MED_nfformat\r\n"
                b"dial rd 1\r\n"
                b"press menu\r\n"
                b"bogus\r\n"
            )
            assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-2000:]
            res = (sd / "KPHB/AGENT.OUT").read_text()
            assert not (sd / "KPHB/AGENT.IN").exists()
            assert (sd / "KPHB/CMD.TXT").exists(), "boot shell-command file must survive the agent"
            lines = res.splitlines()
            assert lines[0] == "id 7", res
            assert lines[1].startswith("ping ok ") and "mode=1" in lines[1] and "ptp=1" in lines[1], res
            assert "peek ok" in res and "setting ok" in res, res
            assert "setting err" in res, f"out-of-range setting ID 0x2f8 was not refused:\n{res}"
            assert "[USBDet] 0" in res, f"shell stdout capture failed:\n{res}"
            assert "shell err blocked unsafe command" in res, f"unsafe shell cmd was not blocked:\n{res}"
            assert "dial ok rd 1" in res and "press ok menu" in res and "bogus err" in res, res
            assert q.wait(r"New Mode Id 74$", 3000, at), q.text()[-2000:]

            # 2. USB connect (menu app) -> order 0x19 -> PTP (92=2 93=2, mwusb class 3 at 0x41000adc)
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(b"id 8\r\nrun C:\\KPHB\\APPS\\USBCONN.KPHB\r\n")
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 10_000, at), q.text()[-2000:]
            started = len(q.log)
            assert q.wait(r"\[AGENT\] done", 10_000, started), q.text()[-2000:]
            res = (sd / "KPHB/AGENT.OUT").read_text()
            assert "usbstart ok task" in res and "ord=0x19 92=2 93=2 ptp=1" in res, res

            # 3. Verify mwusb class = 3 (PTP, PID 017f), run full 10-op ptptest, stop & restart USB, keep GuiApp alive
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(
                b"id 9\r\n"
                b"peek 0x41000adc 4\r\n"
                b"ptptest\r\n"
                b"usbstop\r\n"
                b"sleep 200\r\n"
                b"usbstart\r\n"
                b"sleep 300\r\n"
                b"peek 0x41000adc 4\r\n"
                b"press menu\r\n"
            )
            assert q.wait(r"\[AGENT\] done", 15_000, at), q.text()[-2500:]
            res = (sd / "KPHB/AGENT.OUT").read_text()
            assert "41000adc: 03 00 00 00" in res, f"expected mwusb PTP class 3:\n{res}"
            assert "ptptest ok all 10 ops" in res, f"ptptest failed:\n{res}"
            assert "usbstop ok 1" in res, f"usbstop failed:\n{res}"
            assert res.count("41000adc: 03 00 00 00") == 2, f"second usbstart did not set class 3:\n{res}"
            assert not (sd / "KPHB/PTPTEST.TXT").exists(), "ptptest should have deleted PTPTEST.TXT"
            assert q.wait(r"New Mode Id 1$", 5000, at), q.text()[-2000:]  # MENU leaves menu: GuiApp still runs
    print("qemu agent ok: PTP class 3 (order 0x19), all 10 custom KPHB PTP ops, shell capture, dials, stop/restart, GuiApp live")


if __name__ == "__main__":
    main()
