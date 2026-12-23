#!/usr/bin/env python3
"""Firmware log to the card (`fwlog.kphb`) on QEMU.

- Started from the launcher it writes the lines of the firmware's Log() ring to KPHB/FW.LOG, from the boot on; a mode
  change made later is in the file within about a second, and the file does not grow by itself while nothing happens.
- An old file over 1 MB starts again. A card that cannot be written ends the app instead of retrying for ever.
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
    with tempfile.TemporaryDirectory(prefix="kp-fwlog-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("[Firmware log]\r\nbin=C:\\KPHB\\APPS\\FWLOG.KPHB\r\nbg=1\r\ndesc=log\r\n", newline="")
        fw = sd / "KPHB/FW.LOG"
        fw.write_bytes(b"old\n" * 300_000)
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            def toggle(pattern):
                at = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, at), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 120)   # starts or stops it and closes the launcher
                q.run(1000)
                assert q.wait(r"\[FWLOG\] " + pattern, 5000, at), q.text()[-1500:]

            toggle("running")
            q.run(2500)
            text = fw.read_text(errors="replace")
            assert text.startswith("=== FWLOG start\n[") and "old" not in text[:200], text[:300]
            assert "New Mode Id 1" in text, text[-1500:]   # from the boot, before the app ran

            n = len(re.findall(r"New Mode Id", text))
            q.press("menu", 150)   # GREEN+INFO opened the control panel: MENU closes it, or opens the menu
            q.run(2500)
            text = fw.read_text(errors="replace")
            assert len(re.findall(r"New Mode Id", text)) > n, text[-1500:]
            assert re.search(r"^\[\d+\] .*New Mode Id", text, re.M), text[-1500:]

            size = fw.stat().st_size
            q.run(4000)
            idle = fw.stat().st_size - size
            print(f"{size} bytes, {idle} more in 4 s idle")
            assert idle < 4096, fw.read_text(errors="replace")[-1500:]
            toggle(r"stopped: \d+ bytes, 0 gaps")

            fw.unlink()
            fw.mkdir()   # nothing can be opened there
            toggle("cannot write")
            at = len(q.log)
            q.run(1500)
            assert "[FWLOG]" not in "\n".join(line for _, line in q.log[at:]), q.text()[-1500:]
    print("qemu fwlog ok")


if __name__ == "__main__":
    main()
