"""Launcher menu (docs/launcher-menu-plan.md phase 1) on QEMU MTTCG, zero-flash on stock fw 1.31:
boot -> camera (mode 1) -> GREEN+INFO opens the menu -> Hello runs and comes back -> Doom runs, ERASE comes back ->
Doom again (same slot) -> MENU closes the menu -> the stock MENU key opens mode 74. While the menu or an app is up the
camera must not change mode or take a picture. Skips without a QEMU build or DOOM1.WAD."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, zeroflash_sd  # noqa: E402


def main():
    if not QEMU.exists() or not zeroflash_sd.DOOM_WAD.exists():
        print(f"skip: needs {QEMU} and {zeroflash_sd.DOOM_WAD}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-launcher-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[MENU\] resident", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms())   # the CC scans keys from about 1.5 s
            camera = q.screendump(Path(td) / "camera.png")[2]

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            mark = len(q.log)
            q.hold("green", False)
            q.hold("info", False)
            q.run(500)
            menu = q.screendump(Path(td) / "menu.png")[2]
            assert menu != camera, "the menu is not on the LCD"

            def run_app(steps, started, ended):
                at = len(q.log)   # match only lines from this run on
                for k in steps:
                    q.press(k, 150)
                    q.run(200)
                assert q.wait(started, 20_000, at), q.text()[-2000:]
                return q.wait(ended, 20_000, at) if ended else None

            # Hello is second in APPS.INI; it quits after 1.5 s
            assert run_app(["down", "ok"], r"\[HELLO\] drew", r"\[MENU\] back from Hello rc=0"), q.text()[-2000:]
            for _ in range(2):   # Doom twice: the same fixed slot may be reloaded
                at = len(q.log)
                run_app(["up", "ok"], r"\[DOOM\] frame 3", None)
                q.hold("erase")
                assert q.wait(r"\[DOOM\] exit\(0\)", 10_000, at), q.text()[-2000:]
                q.hold("erase", False)
                assert q.wait(r"\[MENU\] back from Doom rc=0", 10_000, at), q.text()[-2000:]
            q.run(300)
            q.press("menu", 150)
            assert q.wait(r"\[MENU\] close", 5000), q.text()[-2000:]
            inside = "\n".join(line for _, line in q.log[mark:])
            assert "New Mode Id" not in inside and "IMGP" not in inside, inside[-2000:]

            # shortcut: the stock GUI sees INFO before the menu pauses it and opens the control panel (mode 28),
            # so the camera comes back there; MENU leaves it. A hotkey the GUI ignores would fix it (owner's choice)
            q.run(500)
            at = len(q.log)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 1$", 5000, at), q.text()[-2000:]
            q.run(500)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000, at), q.text()[-2000:]
    print("qemu launcher ok: menu, Hello, Doom x2, back to the camera, stock MENU works")


if __name__ == "__main__":
    main()
