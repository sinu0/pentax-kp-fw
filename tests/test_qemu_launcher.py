"""Launcher menu (docs/launcher-menu-plan.md phase 1) on QEMU MTTCG, zero-flash on stock fw 1.31:
boot -> camera (mode 1) -> GREEN+INFO opens the menu on the tools tab (its colours on the LCD) -> the live tab starts
and stops an overlay -> the looks tab changes the look set, its strength, 3D LUTs and the theme -> the boot tab turns a
mod on and saves MODS.INI -> about -> tools: Hello runs and comes back -> Doom runs, ERASE comes back ->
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
from tools import kp_app, mods_ini, zeroflash_sd  # noqa: E402


BG, PANEL, SEL = (0, 0, 0), (10, 10, 10), (0xFF, 0xFF, 0xFF)   # menu.c THEMES[0] (electric mint): bg, panel, hi
MINT = (0x3C, 0xF5, 0xC8)   # its text
ROW_Y_LOOKS = 95   # menu.c ROW_Y: the looks tab's first row, not selected while the theme row is


def n_mods():
    """Rows in menu.c's MODS[] table (the boot tab, below mods at boot)."""
    src = (ROOT / "mods/assets/kphb/menu.c").read_text()
    table = src[src.index("MODS[] = {"):]
    return table[:table.index("\n};")].count('\n    {"')


def tab_x(i):
    """Middle of tab i when there are five (menu.c draw: 136 px wide, 5 apart from x 8)."""
    return 8 + i * 141 + 120


def pixel(pixels, x, y):
    step = len(pixels) // (720 * 480)
    return tuple(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3])


def main():
    if not QEMU.exists() or not zeroflash_sd.DOOM_WAD.exists():
        print(f"skip: needs {QEMU} and {zeroflash_sd.DOOM_WAD}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-launcher-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/MODS.INI").unlink()   # start from an empty boot tab: every row off
        (sd / "KPHB/THEME.CFG").unlink()   # the card tool picks a theme at random: start from the default, electric mint
        (sd / "KPHB/FILMS.TXT").write_text(
            "KP film looks\r\n\r\n"
            "Bright         -> Gold 200 / Ektacolor Edge  (recipe 45)\r\n"
            "Radiant        -> Ektar 100 / Supra Endura  (recipe 62)\r\n"
            "Natural          -> Kodak 5218 (Vision3 500T) / Kodak 2383 print   (Adobe Photoshop LUT, kplut fit)\r\n"
            "Cross Processing -> Fuji ETERNA 250D / Kodak 2395 print\r\n",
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
            # menu.c colours: ground beside the panel, the empty panel, the selected first tool, the selected tab (tools)
            at_xy = [pixel(menu, *xy) for xy in ((715, 300), (500, 300), (600, 100), (tab_x(0), 45), (tab_x(1), 45))]
            assert at_xy == [BG, PANEL, SEL, SEL, BG], at_xy
            assert not (sd / "KPHB/CRASH.TXT").exists()   # five tabs: tools, live, looks, boot, about

            def press(*keys):
                for k in keys:
                    q.press(k, 120)
                    q.run(150)

            # UP from the first row: the tab bar (a bright line under it); LEFT/RIGHT change the tab there, DOWN goes back
            press("up", "right")
            bar = q.screendump(shots / "tabbar.png")[2]
            assert [pixel(bar, *xy) for xy in ((tab_x(1), 45), (tab_x(0), 45), (360, 85), (600, 100))] == [SEL, BG, SEL, PANEL]
            press("left")
            assert pixel(q.screendump(Path(td) / "tabbar2.png")[2], tab_x(0), 45) == SEL
            press("down")
            assert pixel(q.screendump(Path(td) / "tools.png")[2], 600, 100) == SEL

            # live tab: the first overlay (Histogram); its check box (inside: 76,111) is filled while it runs
            press("info")
            q.run(150)
            assert pixel(q.screendump(shots / "live-off.png")[2], 76, 111) == SEL
            q.press("ok", 150)
            q.run(500)
            assert pixel(q.screendump(shots / "live-on.png")[2], 76, 111) == BG
            q.press("ok", 150)
            q.run(500)
            assert pixel(q.screendump(shots / "live-off2.png")[2], 76, 111) == SEL

            # looks tab: everything here is kept on the card at once
            press("info")
            q.run(150)
            looks = q.screendump(Path(td) / "looks.png")[2]
            at_xy = [pixel(looks, *xy) for xy in ((tab_x(2), 45), (600, 100), (500, 300), (tab_x(0), 45))]
            assert at_xy == [SEL, SEL, PANEL, BG], f"looks tab {at_xy}"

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
            press("down")
            style("left", "film 90")
            style("right", "film 100")
            press("down")
            mark = len(q.log)
            # row 3: 3D LUTs (KPHB/LUT.OFF + `lut master` for the agent in AGENT.IN)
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
            q.run(500)
            # row 4: the theme (KPHB/THEME.CFG; none = electric mint). Right: baby pink, row 1's text in it; left: back
            press("down")
            for key, want in (("right", "pink"), ("left", "mint")):
                at = len(q.log)
                q.press(key, 120)
                assert q.wait(rf"\[MENU\] theme {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/THEME.CFG").read_text().strip() == want
                q.run(500)
                shot = q.screendump(shots / f"theme-{want}.png")[2]
                ink = {pixel(shot, x, y) for x in range(100, 200) for y in range(ROW_Y_LOOKS, ROW_Y_LOOKS + 30)}
                assert ((0xFF, 0x91, 0xA4) if want == "pink" else MINT) in ink, (want, sorted(ink)[:8])

            # boot tab: mods at boot (KPHB/MODS.OFF); the card starts off, on, off, on
            press("info")
            q.run(150)
            assert (sd / "KPHB/MODS.OFF").exists()
            for want in ("on", "off", "on"):
                at = len(q.log)
                q.press("ok", 120)
                assert q.wait(rf"\[MENU\] mods {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/MODS.OFF").exists() == (want == "off")
                q.run(500)   # the menu redraws; a press during it is missed
            q.screendump(shots / "boot-on.png")
            # OK turns the first mod on and writes MODS.INI at once (no Save row), the others commented out
            n = n_mods()
            at = len(q.log)
            press("down", "ok")
            assert q.wait(r"\[MENU\] MODS.INI saved \(1\)", 3000, at), q.text()[-1500:]
            ini = (sd / "KPHB/MODS.INI").read_text().splitlines()
            first = [line for _, _, line in mods_ini.defaults()]
            assert ini[1] == first[0] and ini[2:4] == ["#" + x for x in first[1:3]], ini
            assert len(ini) == n + 1 and ini[-1].startswith("#debug_banner="), ini
            press("info")   # about: the film per Custom Image style, from FILMS.TXT
            q.run(150)
            q.screendump(shots / "about.png")
            assert q.wait(r"\[MENU\] 4 films in FILMS\.TXT", 100), q.text()[-1500:]
            press("info")   # no crash record: back to tools
            q.run(150)

            def run_app(steps, started, ended):
                at = len(q.log)   # match only lines from this run on
                for k in steps:
                    q.press(k, 150)
                    q.run(200)
                assert q.wait(started, 20_000, at), q.text()[-2000:]
                return q.wait(ended, 20_000, at) if ended else None

            # Hello is the last tool, Doom the one before it; Hello quits after 1.5 s
            tools = re.findall(r"\[([^\]]+)\]\r\nbin=[^\r]*\r\n(?!bg=1)", (sd / "KPHB/APPS.INI").read_text(newline=""))
            assert tools[-2:] == ["Doom", "Hello"], tools
            assert run_app(["down"] * (len(tools) - 1) + ["ok"], r"\[HELLO\] drew",
                           r"\[MENU\] back from Hello rc=0"), q.text()[-2000:]
            for again in range(2):   # Doom (the row above Hello) twice: the same fixed slot may be reloaded
                at = len(q.log)
                run_app(["ok"] if again else ["up", "ok"], r"\[DOOM\] frame 3", None)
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
            q.press("sws", 150)   # a half-press of the shutter closes the menu (and takes no picture)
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
    print("qemu launcher ok: menu, tab bar, autosave, Hello, Doom x2, half-press closes, stock MENU works")


if __name__ == "__main__":
    main()
