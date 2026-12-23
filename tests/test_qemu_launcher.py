"""Launcher menu (docs/launcher-menu-plan.md phase 1) on QEMU MTTCG, zero-flash on stock fw 1.31:
boot -> camera (mode 1) -> GREEN+INFO opens the menu (its colours on the LCD) -> the Mods tab turns a mod on (in RAM at once), saves
MODS.INI and turns all off -> Hello runs and comes back -> Doom runs, ERASE comes back ->
Doom again (same slot) -> MENU closes the menu -> the stock MENU key opens mode 74. While the menu or an app is up the
camera must not change mode or take a picture. Skips without a QEMU build or DOOM1.WAD."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, mods_ini, zeroflash_sd  # noqa: E402


BAR, BG, SEL = (0x1C, 0x3F, 0x6B), (0x16, 0x1E, 0x2A), (0xE8, 0x9B, 0x2C)   # menu.c C_BAR, C_BG, C_SEL as RGB


def pixel(pixels, x, y):
    step = len(pixels) // (720 * 480)
    return tuple(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3])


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
                q.run(1800 - q.guest_ms(), turbo=True)   # the CC scans keys from about 1.5 s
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
            # menu.c colours (0xAABBGGRR): title bar, background, the selected first app row
            assert [pixel(menu, *xy) for xy in ((714, 24), (700, 300), (700, 80))] == [BAR, BG, SEL], \
                [pixel(menu, *xy) for xy in ((714, 24), (700, 300), (700, 80))]

            # Mods tab: OK turns the first mod on, Save (below the mods) writes MODS.INI with the others commented out
            n = len(mods_ini.defaults())
            q.press("info", 150)
            q.run(300)
            mods_tab = q.screendump(Path(td) / "mods.png")[2]
            assert [pixel(mods_tab, *xy) for xy in ((300, 6), (700, 70), (700, 300))] == [SEL, SEL, BG], "Mods tab"
            words = mods_ini.live()[0][3]   # the first mod's (tag, va, size, stock, new)

            def ram():
                return [int(q.qmp.hmp(f"xp /1wx {va:#x}").split(":")[1], 16) for _, va, *_ in words]
            q.press("ok", 120)
            q.run(300)
            assert ram() == [w[4] for w in words], "OK in the Mods tab changes RAM at once"
            on = q.screendump(Path(td) / "mods_on.png")[2]
            assert on != mods_tab, "the tab shows the new state"
            for k in ["down"] * n + ["ok"]:
                q.press(k, 120)
                q.run(150)
            assert q.wait(r"\[MENU\] MODS.INI saved \(1\)", 3000, mark), q.text()[-1500:]
            ini = (sd / "KPHB/MODS.INI").read_text().splitlines()
            assert ini[1:4] == ["bitrate_factor_pct=150", "#no_25min_limit=1", "#zebra_high=235"], ini
            assert len(ini) == n + 1 and ini[-1].startswith("#debug_banner="), ini
            for k in ("down", "ok"):   # All off: RAM only, MODS.INI keeps what was saved
                q.press(k, 120)
                q.run(300)
            assert ram() == [w[3] for w in words], "All off restores the stock words at once"
            assert (sd / "KPHB/MODS.INI").read_text().splitlines() == ini
            for _ in range(4):   # Info, Crash, Scripts, then back to Apps
                q.press("info", 150)
                q.run(300)

            def run_app(steps, started, ended):
                at = len(q.log)   # match only lines from this run on
                for k in steps:
                    q.press(k, 150)
                    q.run(200)
                assert q.wait(started, 20_000, at), q.text()[-2000:]
                return q.wait(ended, 20_000, at) if ended else None

            # LEFT = the last group: USB connect, Firmware log, State snapshot, Hello (quits after 1.5 s), Doom
            assert run_app(["left", "down", "down", "down", "ok"], r"\[HELLO\] drew", r"\[MENU\] back from Hello rc=0"), q.text()[-2000:]
            for _ in range(2):   # Doom twice: the same fixed slot may be reloaded
                at = len(q.log)
                run_app(["down", "ok"], r"\[DOOM\] frame 3", None)
                # Doom's music/sfx buffers go through the play stub (kp-stub-audio.c): each done IRQ lets the
                # driver kick the next one, so plays keep coming and the queue drains
                q.run(1500)
                plays = [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"\[AUDIO\] play (\d+) bytes", line))]
                assert len(plays) >= 5 and all(n % 4 == 0 and n > 0 for n in plays), plays
                q.hold("erase")
                assert q.wait(r"\[DOOM\] exit\(0\)", 10_000, at), q.text()[-2000:]
                q.hold("erase", False)
                assert q.wait(r"\[MENU\] back from Doom rc=0", 10_000, at), q.text()[-2000:]
                sound = (sd / "KPHB/SOUND.LOG").read_text()
                # each done IRQ starts the driver's next buffer and AudioService sets the one after (kp-stub-audio.c
                # gives the HDMAC stop status "normal end"): the queue drains with no 400 ms watchdog stalls
                done, stalls = map(int, re.findall(r"exit .* done=(\d+) .*stalls=(\d+)", sound)[-1])
                assert done >= 8 and stalls == 0, sound[-800:]
            q.run(300)
            q.press("menu", 150)
            assert q.wait(r"\[MENU\] close", 5000), q.text()[-2000:]
            inside = "\n".join(line for _, line in q.log[mark:])
            assert "New Mode Id" not in inside and "IMGP" not in inside, inside[-2000:]

            # shortcut: the stock GUI sees INFO before the menu pauses it and opens the control panel (mode 28),
            # so the camera comes back there; MENU leaves it. A hotkey the GUI ignores would fix it (owner's choice)
            q.run(700)
            if not any(re.search(r"New Mode Id 1$", line) for _, line in q.log[mark:]):   # else the panel timed out by itself
                at = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 1$", 5000, at), q.text()[-2000:]
            q.run(500)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000, at), q.text()[-2000:]
    print("qemu launcher ok: menu, Hello, Doom x2, back to the camera, stock MENU works")


if __name__ == "__main__":
    main()
