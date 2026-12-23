"""The launcher's settings and hotkeys (menu.c, kphb_prefs.h) in QEMU, mode dial on M: AF mode button + INFO opens the launcher with
the exposure as it was and without the camera's control panel; the AF mode button on an app opens its settings, OK writes only what changed to
the INI file and keeps the user's own lines, MENU leaves the file alone; OK starts a background app and closes the launcher; in live
view the AF mode button alone opens the settings of the app that runs, also with the exposure as it was, and the app takes them.
Run from the repository root: python tests/test_qemu_settings.py"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.kp.keys import parse_dial  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

AE = 0x41049D84 + 0x14   # CameraInformationServiceFactory: the AE service (kphb_info.h info_svc_buf)


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-settings-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("".join(f"[{n}]\r\nbin=C:\\KPHB\\APPS\\{f}.KPHB\r\n{x}" for n, f, x in (
            ("Live ND", "LIVEND", "bg=1\r\n"), ("Hello", "HELLO", ""))), newline="")
        ini = sd / "KPHB/LIVEND.INI"
        ini.write_text("# mine\r\nlighten=1\r\nframes=40\r\n", newline="")
        with Session(sdcard=sd, root=root, lens="ka") as q:
            def word(va):
                return int(q.qmp.hmp(f"xp /1wx {va:#x}").split(":")[1], 16)

            def exposure():
                svc = word(AE)
                i = word(svc + 0x14)
                buf = word(svc + 0xC + ((~i if i & 0x8000 else i) & 1) * 4)
                v = word(buf + 4 + 0x10)
                return v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF   # Tv, Av, Sv

            def log(at):
                return "\n".join(line for _, line in q.log[at:] if "qemu:" not in line)

            def launcher(first="afmode"):
                at = len(q.log)
                q.hold(first)
                q.run(200)
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, at), log(at)
                q.hold("info", False)
                q.run(200)                # INFO first: the button still held must not open the settings
                q.hold(first, False)
                q.run(500)
                assert "[MENU] settings" not in log(at), log(at)
                return at

            def keys(*names):
                for k in names:
                    q.press(k, 120)
                    q.run(250)

            assert q.wait(r"\[MENU\] resident", 15_000) and q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.qom_set("/machine/kp-keys", "dial", parse_dial("M"))
            q.run(2500)
            q.press("sws", 200)      # the meter
            q.run(800)
            set_to = exposure()      # 1/125 F8: not the program line, which GREEN sets

            at = launcher()
            keys("afmode")
            assert q.wait(r"\[MENU\] settings C:\\KPHB\\LIVEND.INI", 2000, at), log(at)
            if len(sys.argv) > 1:
                q.screendump(sys.argv[1])
            keys("left", "menu")     # changed, then left alone
            assert "saved" not in log(at) and ini.read_text() == "# mine\nlighten=1\nframes=40\n"
            keys("green", "down", "down", "right", "ok")   # the TIFF; the 40 frames are the user's own
            assert q.wait(r"LIVEND\.INI saved \(1\)", 3000, at), log(at)
            assert ini.read_bytes() == b"# mine\r\nlighten=1\r\nframes=40\r\ntiff=1\r\n", ini.read_bytes()
            keys("down", "afmode")    # Hello has none
            assert len(re.findall(r"\[MENU\] settings", log(at))) == 2, log(at)
            keys("up", "ok")
            assert q.wait(r"\[LIVEND\] started Lighten frames=40 tiff=1", 5000, at), log(at)
            assert q.wait(r"\[MENU\] close", 3000, at), log(at)
            q.run(1000)
            modes = re.findall(r"New Mode Id (\d+)", log(at))
            assert modes in ([], ["28", "1"]), log(at)          # the control panel of INFO is closed; not the camera's menu
            assert exposure() == set_to, (exposure(), set_to)
            print(f"  ok  AF mode + INFO: exposure {set_to} kept, modes {modes}; settings saved, the app started", flush=True)

            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), log(at)
            q.run(2500)
            set_to = exposure()
            at = len(q.log)
            q.press("afmode", 150)
            assert q.wait(r"\[MENU\] settings C:\\KPHB\\LIVEND.INI", 3000, at), log(at)
            q.run(300)
            keys("left", "ok")
            assert q.wait(r"\[LIVEND\] Average frames=40 tiff=1", 4000, at), log(at)
            q.run(800)
            assert "New Mode Id" not in log(at) and exposure() == set_to, (exposure(), set_to, log(at))
            print("  ok  live view: AF mode opens the settings of the running app, which takes them; exposure kept", flush=True)

            launcher("green")        # the old hotkey, and OK stops the app
            at = len(q.log)
            keys("ok")
            assert q.wait(r"\[LIVEND\] stopped", 8000, at) and q.wait(r"\[MENU\] close", 3000, at), log(at)
            q.run(500)
            at = len(q.log)
            q.press("afmode", 150)
            q.run(800)
            assert "[MENU]" not in log(at), log(at)
            print("  ok  GREEN + INFO too; without an app the AF mode button does nothing")


if __name__ == "__main__":
    main()
