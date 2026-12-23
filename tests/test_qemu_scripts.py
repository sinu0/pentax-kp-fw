#!/usr/bin/env python3
"""The launcher's Scripts tab (menu.c) on QEMU: C:\\script\\*.TTL files run firmware shell commands beside the camera.

- Refused as a whole, with the line on the screen, and nothing of the file runs: commands of the shared filter
  (kphb_shell.h; also quoted, as the firmware's shell unquotes them), commands off the script allow list, other TTL
  statements, the card's own startup.ttl.
- In live view `camctl_drivefocus` moves the lens (it waits for tasks an open menu has suspended, so the menu closes
  first; SW_menu leaves the control panel that INFO of GREEN+INFO opened); SW_sws + SW_swr take a picture and are let go at the end (else the menu would not open again); OK on a
  running script stops it.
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

REFUSED = {   # file text: the line and the text shown
    'sendln "MED_nfformat"': "1: MED_nfformat",
    '; a comment\r\nsendln "camctl_drivefocus 600"\r\n\r\nsendln \'SYS_reg set 0x20000000 4 0\'': "4: SYS_reg set 0x20000000 4 0",
    "sendln '\"MED_mwrite\" 0 0'": '1: "MED_mwrite" 0 0',
    'mpause 10\r\nsendln "SYS_rcf C:\\X.TXT"': "2: SYS_rcf C:\\X.TXT",
    'sendln "rlsdrv_rls"': "1: rlsdrv_rls",
    'sendln "camctl_drivefocusx 1"': "1: camctl_drivefocusx 1",
    'sendln "SW_sws 0" "SW_menu 0"': "1: SW_sws 0",
    'sendln "SW_sws 0': '1: sendln "SW_sws 0',
    'for i 1 9\r\nsendln "SW_sws 0"\r\nnext': "1: for i 1 9",
    "mpause 100000": "1: mpause 100000",
}

LEAVE_PANEL = 'mpause 500\r\nsendln "SW_menu 0"\r\nmpause 150\r\nsendln "SW_menu 1"\r\nmpause 50\r\nsendln "SW_menu 255"\r\nmpause 2500\r\n'


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-scr-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        startup = (sd / "script/startup.ttl").read_bytes()
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            def log(at):
                return "\n".join(line for _, line in q.log[at:])

            def script(name, text):   # the only file, so the first row
                for f in (sd / "script").iterdir():
                    f.unlink()
                (sd / "script" / name).write_bytes(text if isinstance(text, bytes) else text.encode())

            def scripts_tab():
                at = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, at), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(300)
                for _ in range(4):
                    q.press("info", 80)
                    q.run(150)

            def close():
                at = len(q.log)
                q.press("menu", 80)
                assert q.wait(r"\[MENU\] close", 5000, at), q.text()[-1500:]

            script("R.TTL", startup)
            scripts_tab()
            at = len(q.log)
            for text, why in [(startup.decode(), "1: SYS_mm file"), *REFUSED.items()]:
                (sd / "script/R.TTL").write_bytes(text.encode())   # read at each OK
                shot = len(q.log)
                q.press("ok", 80)
                assert q.wait(re.escape(f"[MENU] script R.TTL refused, line {why}"), 2000, shot), log(shot)[-1500:]
                q.run(150)
                px = q.screendump(Path(td) / "tab.png")[2]
                step = len(px) // (720 * 480)
                white = sum(tuple(px[i * step:i * step + 3]) == (0xF0,) * 3 for i in range(424 * 720, 440 * 720))
                assert white > 200, f"{why}: no message on the screen ({white} px)"
            close()
            q.run(300)
            assert "script line" not in log(at), log(at)[-1500:]

            def run(name, text):
                script(name, text)
                scripts_tab()
                at = len(q.log)
                q.press("ok", 80)
                assert q.wait(r"\[MENU\] close", 5000, at), log(at)[-1500:]
                return at

            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            pos = q.qom_get("/machine/kp-af", "pos")
            at = run("FOCUS.TTL", LEAVE_PANEL + "; focus\r\nsendln \"camctl_drivefocus 600\"\r\nmpause 500\r\nSENDLN 'camctl_drivefocus 600' ; again\r\n")
            assert q.wait(r"script FOCUS.TTL: done, commands 5$", 15_000, at), log(at)[-2500:]
            q.run(500)
            moved = q.qom_get("/machine/kp-af", "pos") - pos
            print("live view: lens moved", moved)
            assert moved > 200, log(at)[-2500:]
            at = len(q.log)
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 20_000, at), log(at)[-1500:]
            q.run(1000)

            at = run("SHOT.TTL", 'sendln "SW_sws 0"\r\nmpause 1500\r\nsendln "SW_swr 0"\r\nmpause 300\r\n')
            assert q.wait(r"script SHOT.TTL: done, commands 2$", 10_000, at), log(at)[-2500:]
            q.run(6000)
            print(sorted(str(p.relative_to(sd)) for p in sd.rglob("*.*") if "DCIM" in str(p)))
            assert list(sd.rglob("IMGP*")), log(at)[-2500:]

            at = run("LONG.TTL", 'sendln "camctl_drivefocus 600"\r\nmpause 90000\r\nsendln "SW_swr 0"\r\n')
            assert q.wait(r"script line 1: camctl_drivefocus 600 rc=0", 3000, at), log(at)[-1500:]
            scripts_tab()
            q.press("ok", 80)
            close()
            assert q.wait(r"script LONG.TTL: stopped at line 2$", 3000, at), log(at)[-1500:]
            assert "SW_swr" not in log(at), log(at)[-1500:]
    print("qemu scripts ok")


if __name__ == "__main__":
    main()
