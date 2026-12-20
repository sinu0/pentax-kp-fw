"""Launcher menu (KPx, docs/launcher-menu-plan.md phase 1) on QEMU MTTCG, zero-flash on stock fw 1.31:
boot -> camera (mode 1) -> GREEN + Fx3 (+/-, the hotkey from HOTKEY.CFG) opens the menu on the looks tab bar (its colours on the LCD) -> LEFT/RIGHT change
the tab -> looks changes the look set, its strength and 3D LUTs; OK on a preset below selects that Custom Image -> mods starts
and stops an overlay -> settings: the theme (mixed included), mods at boot, auto launch, the hotkey, the DebugMode label and USB (stock by RIGHT, connect by OK),
MODS.INI written at once -> mods, tools: Doom runs, ERASE comes back -> Doom again (same
slot) -> a half-press closes the menu -> the stock MENU key opens mode 74. While the menu or an app is up the camera must
not change mode or take a picture. Skips without a QEMU build or DOOM1.WAD."""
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
ROW_Y = 95   # menu.c ROW_Y: the first row; rows are 34 px apart


def n_mods():
    """Rows in menu.c's MODS[] table (the lines MODS.INI gets)."""
    src = (ROOT / "mods/assets/kphb/menu.c").read_text()
    table = src[src.index("MODS[] = {"):]
    return table[:table.index("\n};")].count('\n    {"')


def tab_x(i):
    """Middle of tab i when there are three (menu.c draw: 231 px wide, 5 apart from x 8)."""
    return 8 + i * 236 + 115


def pixel(pixels, x, y):
    step = len(pixels) // (720 * 480)
    return tuple(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3])


def main():
    if not QEMU.exists() or not zeroflash_sd.DOOM_WAD.exists():
        print(f"skip: needs {QEMU} and {zeroflash_sd.DOOM_WAD}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-launcher-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/MODS.INI").unlink()   # start with every runtime mod off
        (sd / "KPHB/THEME.CFG").unlink()   # the card tool picks a theme at random: start from the default, electric mint
        (sd / "KPHB/FILMS.TXT").write_text(
            "KP film looks\r\n\r\n"
            "Bright         -> Gold 200 / Ektacolor Edge  (recipe 45)\r\n"
            "Radiant        -> Ektar 100 / Supra Endura  (recipe 62)\r\n"
            "Natural          -> Kodak 5218 (Vision3 500T) / Kodak 2383 print   (Adobe Photoshop LUT, kplut fit)\r\n"
            "Cross Processing -> Fuji ETERNA 250D / Kodak 2395 print\r\n",
            newline="")
        shots = Path(os.environ.get("KP_SHOTS") or td)
        # the hotkey from the card: GREEN + Fx3 (+/-). The default, GREEN + AF/AE-L, opens the menu in QEMU too, but
        # AF turns the emulated LCD off before the menu pauses the camera, so the screen checks below would see black
        (sd / "KPHB/HOTKEY.CFG").write_text("fx3\r\n", newline="")
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[MENU\] resident: hold GREEN \+ Fx3 \(\+/-\) to open", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)   # the CC scans keys from about 1.5 s
            camera = q.screendump(Path(td) / "camera.png")[2]

            q.hold("green")
            q.hold("xvavset")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            mark = len(q.log)
            q.hold("green", False)
            q.hold("xvavset", False)
            q.run(500)
            menu = q.screendump(Path(td) / "menu.png")[2]
            assert menu != camera, "the menu is not on the LCD"
            # it opens on the looks tab with the tab bar focused: that tab filled, a bright line under the bar, no row
            # selected; the ground beside the panel and the empty panel
            at_xy = [pixel(menu, *xy) for xy in ((715, 300), (500, 300), (600, 100), (tab_x(0), 45), (tab_x(1), 45),
                                                 (360, 85))]
            assert at_xy == [BG, PANEL, PANEL, SEL, BG, SEL], (at_xy, q.text()[-2500:])
            assert not (sd / "KPHB/CRASH.TXT").exists()   # three tabs: looks, mods, settings

            def press(*keys):
                for k in keys:
                    q.press(k, 120)
                    q.run(150)

            def shot(name):
                return q.screendump(shots / name)[2]

            # LEFT/RIGHT on the tab bar change the tab
            press("right")
            assert [pixel(shot("bar-mods.png"), tab_x(i), 45) for i in (0, 1)] == [BG, SEL]
            press("left")
            assert pixel(shot("bar-looks.png"), tab_x(0), 45) == SEL

            # looks (DOWN: into the list): set, strength and 3D LUTs, at once and kept
            press("down")
            looks = shot("looks.png")
            at_xy = [pixel(looks, *xy) for xy in ((tab_x(0), 45), (600, 100), (500, 300), (tab_x(1), 45))]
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

            # the stock ScreenLcdController stops OSD1 (TRG = 2) or switches its areas at run time, which showed live view
            # through the menu: the menu sees the layer stopped and takes it back within a frame or so
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_text("poke32 0x200C7100 2\n")
            assert q.wait(r"\[AGENT\] done", 3000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] OSD1 retaken: sa 0x[0-9a-f]+ trg 0x2 ", 2000, at), q.text()[-1500:]
            q.run(100)
            assert pixel(shot("osd-retaken.png"), tab_x(0), 45) == SEL, "menu not back on OSD1"

            # the presets below (DOWN past their heading): the film per Custom Image style, from FILMS.TXT. LEFT/RIGHT
            # change nothing (mods at boot stays off); OK on a style only chooses it (its box filled): the menu sends one
            # camctl_setci, for the last choice, when it closes (checked after the half-press below)
            press("down")
            assert q.wait(r"\[MENU\] 4 films in FILMS\.TXT", 100), q.text()[-1500:]
            at = len(q.log)
            press("ok", "right", "down", "ok")   # Bright -> Natural
            assert q.wait(r"\[MENU\] custom image Natural \(0\) chosen", 1000, at), q.text()[-1500:]
            assert not q.wait(r"custom image .* sent|setci complete", 1200, at), q.text()[-1500:]   # nothing sent yet
            assert (sd / "KPHB/MODS.OFF").exists() and not q.wait(r"\[MENU\] (mods|theme|looks|MODS)", 100, at)
            shot("presets.png")

            # mods: topics with apps and mods; the first row is Histogram (live view, below its heading): a check box
            # (inside: 76,145), filled while it runs
            press("info")
            assert pixel(shot("mods-off.png"), 76, 145) == SEL
            q.press("ok", 150)
            q.run(500)
            assert pixel(shot("mods-on.png"), 76, 145) == BG
            q.press("ok", 150)
            q.run(500)
            assert pixel(shot("mods-off2.png"), 76, 145) == SEL

            # settings: theme, mods at boot, auto launch, hotkey, DebugMode label, USB (as stock + connect)
            press("info")
            # row 1: the theme (KPHB/THEME.CFG; none = electric mint). Right: baby pink, row 4's text (hotkey) in it; left: back
            for key, want in (("right", "pink"), ("left", "mint")):
                at = len(q.log)
                q.press(key, 120)
                assert q.wait(rf"\[MENU\] theme {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/THEME.CFG").read_text().strip() == want
                q.run(500)
                img = shot(f"theme-{want}.png")
                ink = {pixel(img, x, y) for x in range(100, 200) for y in range(ROW_Y + 3 * 34, ROW_Y + 3 * 34 + 30)}
                assert ((0xFF, 0x91, 0xA4) if want == "pink" else MINT) in ink, (want, sorted(ink)[:8])
            # mixed (the last: left from mint): one palette per tab; settings is signal yellow
            for key, want in (("left", "mixed"), ("right", "mint")):
                at = len(q.log)
                q.press(key, 120)
                assert q.wait(rf"\[MENU\] theme {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/THEME.CFG").read_text().strip() == want
                q.run(500)
                if want.startswith("mixed"):
                    img = shot(f"theme-{want}.png")
                    ink = {pixel(img, x, y) for x in range(100, 200) for y in range(ROW_Y + 3 * 34, ROW_Y + 3 * 34 + 30)}
                    assert (0xFF, 0xD6, 0x0A) in ink, (want, sorted(ink)[:8])
            # row 2: mods at boot (KPHB/MODS.OFF); the card starts off, on, off, on
            press("down")
            assert (sd / "KPHB/MODS.OFF").exists()
            for want in ("on", "off", "on"):
                at = len(q.log)
                q.press("ok", 120)
                assert q.wait(rf"\[MENU\] mods {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/MODS.OFF").exists() == (want == "off")
                q.run(500)   # the menu redraws; a press during it is missed
            # row 3: auto launch (KPHB/AUTO.ON), off on a new card: on, off
            press("down")
            assert not (sd / "KPHB/AUTO.ON").exists()
            for want in ("on", "off"):
                at = len(q.log)
                q.press("ok", 120)
                assert q.wait(rf"\[MENU\] auto launch {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/AUTO.ON").exists() == (want == "on")
                q.run(500)
            # row 4: the hotkey (KPHB/HOTKEY.CFG, fx3 on this card): OK steps to menu, left back
            press("down")
            for key, want in (("ok", "menu"), ("left", "fx3")):
                at = len(q.log)
                q.press(key, 120)
                assert q.wait(rf"\[MENU\] hotkey {want} \(1\)", 3000, at), q.text()[-1500:]
                assert (sd / "KPHB/HOTKEY.CFG").read_text().strip() == want
                q.run(500)
            # row 5: DebugMode label off = debug_banner=none in MODS.INI, written at once (no Save row); on again
            n = n_mods()
            press("down")
            for want in ("debug_banner=none", "#debug_banner=none"):
                at = len(q.log)
                q.press("ok", 120)
                assert q.wait(r"\[MENU\] MODS.INI saved \(1\)", 3000, at), q.text()[-1500:]
                ini = (sd / "KPHB/MODS.INI").read_text().splitlines()
                assert len(ini) == n + 1 and ini[-1] == want, ini
                q.run(500)
            # row 6: USB. RIGHT = stock (usb_normal, saved at once), OK = USB connect now
            press("down")
            at = len(q.log)
            q.press("right", 120)
            assert q.wait(r"\[MENU\] MODS.INI saved \(1\)", 3000, at), q.text()[-1500:]
            assert "usb_normal=1" in (sd / "KPHB/MODS.INI").read_text().splitlines()
            q.run(500)
            at = len(q.log)
            q.press("ok", 120)
            assert q.wait(r"\[USB\] asked the agent for usbstart", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from USB connect", 5000, at), q.text()[-1500:]
            q.run(500)
            shot("settings.png")

            press("info", "info")   # no crash record: looks, mods (its first row)
            q.run(150)

            def run_app(steps, started, ended):
                at = len(q.log)   # match only lines from this run on
                for k in steps:
                    q.press(k, 150)
                    q.run(200)
                assert q.wait(started, 20_000, at), q.text()[-2000:]
                return q.wait(ended, 20_000, at) if ended else None

            # mods, tools: Doom
            for _ in range(45):
                at = len(q.log)
                press("down")
                if q.wait(r"\[MENU\] at Doom\s*$", 300, at):
                    break
            else:
                raise AssertionError("no Doom row: " + q.text()[-1500:])
            for again in range(2):   # Doom twice: the same fixed slot may be reloaded
                at = len(q.log)
                run_app(["ok"], r"\[DOOM\] frame 3", None)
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
            inside = inside[:inside.index("[MENU] close")]
            assert "New Mode Id" not in inside and "IMGP" not in inside, inside[-2000:]

            # the Custom Image chosen on the looks tab: the camera applies it once it runs again and comes back to its
            # standby screen (modes 0, 259, 1), so any stock screen the hotkey opened is gone; MENU opens mode 74
            at_close = len(q.log)
            assert q.wait(r"\[MENU\] custom image Natural \(0\) sent", 3000, mark), q.text()[-2000:]
            assert q.wait(r"setci complete", 5000, mark), q.text()[-2000:]
            assert q.wait(r"New Mode Id 1$", 5000, at_close), q.text()[-2000:]
            preset = re.search(r":\s*0x([0-9a-f]+)", q.qmp.hmp("xp /1bx 0x410848F6"))
            assert preset and int(preset.group(1), 16) == 0, preset   # Natural
            q.run(500)
            at = len(q.log)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000, at), q.text()[-2000:]

        # auto launch on: the next power-on opens the menu by itself, with no key held; without HOTKEY.CFG the hotkey
        # is the default, GREEN + AF/AE-L
        (sd / "KPHB/AUTO.ON").write_text("on\r\n", newline="")
        (sd / "KPHB/HOTKEY.CFG").unlink()
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[MENU\] resident: hold GREEN \+ AF/AE-L to open", 15_000), q.text()[-1500:]
            assert q.wait(r"\[MENU\] auto launch$", 10_000), q.text()[-1500:]
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.run(500)
            img = q.screendump(Path(td) / "auto.png")[2]
            assert pixel(img, tab_x(0), 45) == SEL, "auto launch: the menu is not on the LCD"
            q.press("sws", 150)
            assert q.wait(r"\[MENU\] close", 5000), q.text()[-2000:]
    print("qemu launcher ok: tab bar, looks (Custom Image by OK), mods, settings (autosave, mixed, auto launch, hotkey; default AF/AE-L), Doom x2, half-press, stock MENU")


if __name__ == "__main__":
    main()
