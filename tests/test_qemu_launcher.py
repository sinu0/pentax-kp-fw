"""Launcher menu (docs/launcher-menu-plan.md phase 1) on QEMU MTTCG, zero-flash on stock fw 1.31:
boot -> camera (mode 1) -> GREEN+INFO opens the menu (its colours on the LCD) -> the Mods tab switches 3D LUTs off and on, turns a mod on and
saves MODS.INI -> Hello runs and comes back -> Doom runs, ERASE comes back ->
Doom again (same slot) -> MENU closes the menu -> the stock MENU key opens mode 74. While the menu or an app is up the
camera must not change mode or take a picture. Skips without a QEMU build or DOOM1.WAD."""
import os
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, zeroflash_sd  # noqa: E402


BG, SEL, BAR = (0x16, 0x1E, 0x2A), (0xE8, 0x9B, 0x2C), (0x1C, 0x3F, 0x6B)   # menu.c K_BG, K_SEL, K_BAR (classic look)


def n_mods():
    """Rows in menu.c's MODS[] table (after the two look rows, 3D LUTs and mods at boot; Save comes after them)."""
    src = (ROOT / "mods/assets/kphb/menu.c").read_text()
    table = src[src.index("MODS[] = {"):]
    return table[:table.index("\n};")].count('\n    {"')


def pixel(pixels, x, y):
    step = len(pixels) // (720 * 480)
    return tuple(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3])


def main():
    if not QEMU.exists() or not zeroflash_sd.DOOM_WAD.exists():
        print(f"skip: needs {QEMU} and {zeroflash_sd.DOOM_WAD}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-launcher-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/MODS.INI").unlink()   # start from an empty Mods tab: every row off
        (sd / "KPHB/FILMS.TXT").write_text(
            "KP film looks\r\n\r\n"
            "Bright         -> Gold 200 / Ektacolor Edge  (recipe 45)\r\n"
            "Radiant        -> Ektar 100 / Supra Endura  (recipe 62)\r\n"
            "Natural          -> Kodak 5218 (Vision3 500T) / Kodak 2383 print   (Adobe Photoshop LUT, kplut fit)\r\n",
            newline="")
        shots = Path(os.environ.get("KP_SHOTS") or td)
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
            # menu.c colours (classic): ground beside and below the rows, the selected first app row, the selected tab
            at_xy = [pixel(menu, *xy) for xy in ((715, 300), (500, 420), (600, 64), (125, 40))]
            assert at_xy == [BG, BG, SEL, SEL], at_xy

            # Mods tab: OK turns the first mod on, Save (below the mods) writes MODS.INI with the others commented out
            n = n_mods()
            q.press("info", 150)
            q.run(300)
            mods_tab = q.screendump(Path(td) / "mods.png")[2]
            at_xy = [pixel(mods_tab, *xy) for xy in ((250, 40), (600, 64), (500, 420), (125, 40))]
            assert at_xy == [SEL, SEL, BG, BAR], f"Mods tab {at_xy}"
            # rows 1 and 2: the look set and its strength (KPHB/STYLE.CFG + `style` for the agent); this card has the
            # film set only, so right goes film -> pentax -> film
            def style(key, want):
                at = len(q.log)
                q.press(key, 120)
                assert q.wait(rf"\[MENU\] looks {want} \(1\)", 3000, at), q.text()[-1500:]
                assert q.wait(r"\[AGENT\] done", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/STYLE.CFG").read_text().strip() == want
                assert f"ok set {want.split()[0]} pct {want.split()[1]}" in (sd / "KPHB/AGENT.OUT").read_text()
                q.run(500)
            style("right", "stock 100")
            style("right", "film 100")
            q.press("down", 120)
            q.run(150)
            style("left", "film 90")
            style("right", "film 100")
            q.press("down", 120)
            q.run(150)
            mark = len(q.log)
            # third row: 3D LUTs, switched at once (KPHB/LUT.OFF + `lut master` for the agent in AGENT.IN)
            q.press("ok", 120)
            assert q.wait(r"\[MENU\] 3D LUTs off \(1\)", 3000, mark), q.text()[-1500:]
            assert q.wait(r"\[AGENT\] done", 3000, mark), q.text()[-1500:]   # the resident agent took the command
            assert (sd / "KPHB/LUT.OFF").exists() and " master off" in (sd / "KPHB/AGENT.OUT").read_text()
            q.run(500)
            at = len(q.log)
            q.press("ok", 120)
            assert q.wait(r"\[MENU\] 3D LUTs on \(1\)", 3000, at), q.text()[-1500:]
            assert q.wait(r"\[AGENT\] done", 3000, at), q.text()[-1500:]
            assert not (sd / "KPHB/LUT.OFF").exists() and " master on" in (sd / "KPHB/AGENT.OUT").read_text()
            # fourth row: mods at boot (KPHB/MODS.OFF); the card starts off, on, off, on
            assert (sd / "KPHB/MODS.OFF").exists()
            q.press("down", 120)
            q.run(150)
            for want in ("on", "off", "on"):
                at = len(q.log)
                q.press("ok", 120)
                assert q.wait(rf"\[MENU\] mods {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/MODS.OFF").exists() == (want == "off")
                q.run(500)   # the menu redraws; a press during it is missed
            q.screendump(shots / "mods-on.png")
            for k in ["down", "ok"] + ["down"] * n + ["ok"]:
                q.press(k, 120)
                q.run(150)
            assert q.wait(r"\[MENU\] MODS.INI saved \(1\)", 3000, mark), q.text()[-1500:]
            ini = (sd / "KPHB/MODS.INI").read_text().splitlines()
            assert ini[1:4] == ["bitrate_factor_pct=150", "#no_25min_limit=1", "#zebra_high=235"], ini
            assert len(ini) == n + 1 and ini[-1].startswith("#debug_banner="), ini
            q.press("info", 150)   # Info: the film per Custom Image style, from FILMS.TXT
            q.run(300)
            q.screendump(shots / "info.png")
            assert q.wait(r"\[MENU\] 3 films in FILMS\.TXT", 100), q.text()[-1500:]
            for _ in range(2):   # Crash, then back to Apps
                q.press("info", 150)
                q.run(300)

            # LV histogram (third app) is an overlay: "[ ]" gets its x (the middle cell, x 40..55) while it runs
            for k in ("down", "down"):
                q.press(k, 120)
                q.run(150)

            def checked(name):
                shot = q.screendump(shots / name)[2]
                return any(pixel(shot, x, y) != SEL for x in range(40, 56) for y in range(134, 166))

            assert not checked("apps-off.png")
            q.press("ok", 150)
            q.run(500)
            assert checked("apps-on.png")
            q.press("ok", 150)
            q.run(500)
            assert not checked("apps-off2.png")
            for k in ("up", "up"):
                q.press(k, 120)
                q.run(150)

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
