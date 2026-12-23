#!/usr/bin/env python3
"""State snapshot app (`snap.kphb`) on QEMU: RAW appends the state to KPHB/SNAP.TXT, in the status screen and in live view.

The file is checked against what QEMU itself holds at that moment: the LCD's OSD1 address, the GIC enable words and the
audio objects (read from guest memory over QMP), and the stock task names.
Skips without a QEMU build.
"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-snap-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("[State snapshot]\r\nbin=C:\\KPHB\\APPS\\SNAP.KPHB\r\nbg=1\r\ndesc=snap\r\n", newline="")
        out = sd / "KPHB/SNAP.TXT"
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            def words(addr, n):
                f = Path(td) / "mem.bin"
                q.qmp.call("pmemsave", val=addr, size=4 * n, filename=str(f))
                b = f.read_bytes()
                return [int.from_bytes(b[i:i + 4], "little") for i in range(0, 4 * n, 4)]

            def start_stop(pattern):
                at = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, at), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(300)
                q.press("ok", 80)
                q.run(200)
                q.press("menu", 80)
                assert q.wait(r"\[SNAP\] " + pattern, 5000, at), q.text()[-1500:]
                q.run(500)

            def snap(n):
                at = len(q.log)
                q.press("raw", 100)
                assert q.wait(rf"\[SNAP\] {n}: \d+ bytes", 5000, at), q.text()[-1500:]
                text = out.read_text().split("=== SNAP ")
                assert len(text) == n + 1 and text[n].startswith(f"{n}, ms "), text[0][:200]
                t = text[n]
                assert t.endswith("\n") and all(s in t for s in ("[gic]", "[lcd]", "[audio]", "[tasks]")), t[-300:]
                tasks = re.findall(r"^(\d+) (\d+) (\d+) ([0-9a-f]{4}) ([0-9a-f]{4}) (\d+) (\S.*)$", t[t.index("[tasks]"):], re.M)
                names = {x[6] for x in tasks}
                assert len(tasks) > 60 and {"GuiApp", "SwitchService", "Scheduler"} <= names, tasks
                return t

            start_stop("running")
            t = snap(1)
            print(t[:3000])
            enable = [int(x, 16) for x in re.search(r"enable\+100:((?: \w{8})+)", t).group(1).split()]
            assert len(enable) == 8 and enable[0] & 1 << 30, enable   # IRQ 30: the RTOS tick
            svc, drv = (int(x, 16) for x in re.search(r"service (\w+) driver (\w+)", t).groups())
            dump = [int(x, 16) for line in re.findall(r"^service\+\w+:(.*)$", t, re.M) for x in line.split()]
            assert len(dump) == 0x118 // 4 and dump[0x30] == drv and dump[0] == words(svc, 1)[0], (hex(svc), hex(drv))
            osd1 = dict(x.split("=") for x in re.search(r"^osd1 (.*)$", t, re.M).group(1).split())
            assert osd1["440"] == f"{words(0x200C7440, 1)[0]:08x}", osd1

            q.press("menu", 100)   # out of the control panel that INFO opened
            q.run(1500)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1000)
            lv = snap(2)
            assert "GUI mode 3\n" in lv, lv[:100]
            main_ysa = re.search(r"^main .*210=(\w+)", lv, re.M).group(1)
            assert int(main_ysa, 16) and "main 100=00000003" in lv, lv[:2500]
            start_stop("stopped")
    print("qemu snap ok")


if __name__ == "__main__":
    main()
