#!/usr/bin/env python3
"""Several background apps at once (loader bg slots, `uses=` in APPS.INI): two start by themselves at power-on, a third from
the menu; a fourth is refused (three slots), and so is one that needs the screen while another app has it. Stopping one app
stops only that one, its slot is used again, and a stopped app starts again."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

APPS = (("Firmware log", "FWLOG", "none", 1), ("LV histogram", "LVHIST", "screen", 1), ("Fx While Pressed", "FXHOLD", "raw", 0),
        ("AF Point H/V", "AFHV", "none", 0), ("Tone Curve", "TONECURV", "screen", 0))


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-multibg-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("".join(
            f"[{name}]\r\nbin=C:\\KPHB\\APPS\\{file}.KPHB\r\nbg=1\r\nuses={uses}\r\nauto={auto}\r\n" for name, file, uses, auto in APPS),
            newline="")
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            for file in ("FWLOG", "LVHIST"):
                assert q.wait(rf"\[MENU\] autostart \S*{file}\.KPHB rc=1", 5000), q.text()[-1500:]
            q.run(500)
            row, menu = 0, False   # OK that starts or stops an app closes the launcher; a refused one leaves it open

            def ok(name: str, rc: int, log: str = ""):
                nonlocal row, menu
                if not menu:
                    at = len(q.log)
                    q.hold("green")
                    q.hold("info")
                    assert q.wait(r"\[MENU\] open", 3000, at), q.text()[-1500:]
                    q.hold("green", False)
                    q.hold("info", False)
                    q.run(400)
                want = [a[0] for a in APPS].index(name)
                while row != want:
                    q.press("down" if want > row else "up", 120)
                    q.run(150)
                    row += 1 if want > row else -1
                at = len(q.log)
                q.press("ok", 150)
                file = APPS[want][1]
                assert q.wait(rf"\[MENU\] background \S*{file}\.KPHB rc={rc}", 5000, at), (name, q.text()[-1500:])
                if log:
                    assert q.wait(log, 5000, at), (name, q.text()[-1500:])
                menu = rc < 0
                assert menu or q.wait(r"\[MENU\] close", 3000, at), (name, q.text()[-1500:])
                q.run(300)

            ok("Fx While Pressed", 1)
            if len(sys.argv) > 1:
                q.screendump(sys.argv[1])
            ok("Tone Curve", -1)          # the histogram has the screen
            ok("AF Point H/V", -1)        # three run already
            at = len(q.log)
            ok("LV histogram", 0, r"\[LVHIST\] .*(stop|exit|end)")
            others = "\n".join(line for _, line in q.log[at:])
            assert not re.search(r"\[(FWLOG|FXHOLD)\] .*(stop|exit|end)", others), others[-800:]
            ok("Tone Curve", 1)           # in the histogram's slot
            ok("LV histogram", -1)
            ok("Fx While Pressed", 0, r"\[FXHOLD\] .*(stop|exit|end)")
            ok("AF Point H/V", 1)
            ok("Tone Curve", 0, r"\[TONECURVE\] .*(stop|exit|end)")
            ok("LV histogram", 1)         # the same app again, in its own memory block
            text = q.text()
            assert "Data Abort" not in text and "[CRASH]" not in text, text[-1500:]
    print("qemu multibg ok: two autostarted, a third from the menu, a fourth and a second screen app refused, each stops alone")


if __name__ == "__main__":
    main()
