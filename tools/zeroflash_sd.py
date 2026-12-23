#!/usr/bin/env python3
"""Prepare an SD card for ZERO-FLASH Stage 4 dump / KPHB homebrew / runtime mods on stock Pentax KP fw 1.31.

Uses Pentax's built-in `SCRIPT_EN_MODE` (`C:\\script\\startup.ttl`) + `SYS_rcftb` + `SYS_reg` + `SYS_mm`
to load `mods/assets/kphb/loader_ram.bin` into RAM at `0x48F00000` with ZERO firmware flashing and
ZERO writes to NAND.

Usage:
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode dump
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode hello
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode patcher
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode doom
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode launcher [--mods]   (GREEN+INFO menu)
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --enable-script-mode
"""
import argparse
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KPHB_DIR = ROOT / "mods/assets/kphb"
DOOM_WAD = ROOT / "ext/dl/doom1.wad"
DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")

# 48-byte fixed-width Shell command table for `SYS_rcf C:\KPHB\CMD.TXT` (matches A:\cmd_dc.txt format):
#   kphb_l2 -> 0x403124a0 (firmware PL310 L2 clean+invalidate all ways [0x7FC] + DSB)
#   kphb_go -> 0x48f00000 (kphb_ram_entry in loader_ram.bin)
CMD_TXT = (
    f"{'kphb_l2':32s},   0x403124a0\r\n"
    f"{'kphb_go':32s},   0x48f00000\r\n"
)

# Cleanest possible zero-flash bootstrap (touches ZERO firmware .text bytes!):
# 1. SYS_rcftb loads 8 KiB sector-aligned LOADER.BIN directly into RWX DRAM at 0x48F00000
# 2. SYS_rcf registers `kphb_l2` (0x403124a0) and `kphb_go` (0x48f00000) in Shell's RAM command list
# 3. `kphb_l2` cleans+invalidates all PL310 L2 ways; `kphb_go` calls kphb_ram_entry(argc, argv)
STARTUP_TTL = (
    'sendln "SYS_mm file"\r\n'
    'sendln "SYS_rcftb C:\\KPHB\\LOADER.BIN 0x48F00000 0x4000"\r\n'
    'mpause 50\r\n'
    'sendln "SYS_rcf C:\\KPHB\\CMD.TXT"\r\n'
    'mpause 20\r\n'
    'sendln "kphb_l2"\r\n'
    'mpause 20\r\n'
    'sendln "kphb_go"\r\n'
)

DEFAULT_MODS_INI = (
    "# Pentax KP fw 1.31 runtime mods (applied in RAM at boot, zero NAND writes)\r\n"
    "debug_banner=.\r\n"
    "bitrate_factor_pct=150\r\n"
    "no_25min_limit=1\r\n"
    "zebra_high=235\r\n"
    "zebra_low=16\r\n"
    "movie_af_speed=1250\r\n"
    "movie_af_wobble_pct=75\r\n"
)


# (name, file, group, background, what a background app needs for itself, description of at most two lines of 84). Most used first.
# A background app without `uses` needs the live-view box and the RAW key.
APPS = (
    ("MJPEG Video", "MJPEG", "Video", 1, None,
     "Clips the camera cannot make itself: 2K to 3K, 1080p50, slow motion to 200 fps, the seconds before the press. RAW records, GREEN opens the list"),
    ("Live ND", "LIVEND", "Video", 1, None,
     "Tripod, live view: RAW starts and ends one long exposure without a filter or shutter wear. GREEN: average or lighten. Result in KPHB/LIVEND"),
    ("LV waveform", "LVHIST", "Video", 1, "screen",
     "Brightness for every place across the picture, in live view and before a movie; red at the top = burnt out"),
    ("Tone Curve", "TONECURV", "Video", 1, "screen",
     "The tone curve in use, drawn over live view"),
    ("Fine Focus and Stack", "FOCSTACK", "Shooting", 1, None,
     "Live view, AF lever on AF: RAW opens the focus steps, RAW again shoots the series. Then merge it with Trails ND HDR Focus"),
    ("Motion Shot", "MOTION", "Shooting", 1, None,
     "Live view: a picture whenever something moves. Focus first, then RAW arms it. Sensitivity in KPHB/MOTION.INI"),
    ("Time-lapse", "TIMELAPS", "Shooting", 1, "screen,raw",
     "A series that follows the light from day to night. M, MF, status screen: RAW starts and stops. KPHB/TIMELAPS.INI"),
    ("LV Tracker", "LVTRACK", "Shooting", 1, None,
     "Live view: RAW locks on what is in the middle, a box then follows it"),
    ("Fx While Pressed", "FXHOLD", "Shooting", 1, "raw",
     "A setting that changes only while you hold a button: spot metering, RAW+, HDR, zebra, mono. KPHB/FXHOLD.INI"),
    ("AF Point H/V", "AFHV", "Shooting", 1, "none",
     "Viewfinder: remembers one AF point for the camera held level and one for held upright"),
    ("USER Mode BOX", "USERBOX", "Shooting", 0, None,
     "Eight sets of camera settings on the card. It opens on the one saved with the lens that is on"),
    ("Trails ND HDR Focus", "STARTRL", "Darkroom", 0, None,
     "The last DNG shots into one: star trails, comet, ND filter, HDR / low noise, focus stack. Result in KPHB/TRAILS"),
    ("Grad ND", "GRADND", "Darkroom", 0, None,
     "The last two DNG shots, one for the sky and one for the ground, joined along a tilted horizon. Result in KPHB/GRADND"),
    ("Astro Process", "ASTROPRC", "Darkroom", 0, None,
     "Night sky look for the last DNG shot: darker sky, clarity, stars, colour cast, fringes, corners. JPEG in KPHB/ASTRO"),
    ("Star FWHM", "STARFWHM", "Stars", 1, "screen",
     "Live view: the size of the brightest star in the middle, smaller = sharper"),
    ("Star AF", "STARAF", "Stars", 1, None,
     "Live view: the same, and RAW focuses on that star"),
    ("AstroTracer T3", "ASTRO3", "Stars", 1, None,
     "Live view: RAW measures for 3 s how fast a star drifts and works out the longest exposure"),
    ("USB connect", "USBCONN", "Other", 0, None,
     "Tells the camera that a USB cable is in, so the computer finds it without a restart; again = out"),
    ("Firmware log", "FWLOG", "Other", 1, "none",
     "Writes the camera's own log to KPHB/FW.LOG, for bug reports"),
    ("State snapshot", "SNAP", "Other", 1, "raw",
     "RAW writes what the camera is doing to KPHB/SNAP.TXT, for bug reports"),
    ("Hello", "HELLO", "Other", 0, None,
     "Colour test of the screen, back after 1.5 s"),
    ("Doom", "DOOM", "Other", 0, None,
     "Doom shareware: arrows move, AF or shutter fires, OK is enter, ERASE goes back"),
)
APPS_INI = "\r\n".join(
    f"[{name}]\r\nbin=C:\\KPHB\\APPS\\{file}.KPHB\r\ngroup={group}\r\n" + "bg=1\r\n" * bg + (f"uses={uses}\r\n" if uses else "") + f"desc={desc}\r\n"
    for name, file, group, bg, uses, desc in APPS)


def prepare_sd(sd: Path, mode: str, dump_req: str | None = None,
               enable_script_mode: bool = False, mods: bool = False) -> None:
    sd.mkdir(parents=True, exist_ok=True)
    if enable_script_mode:
        (sd / "DEVELOP.MOD").write_bytes(DEVELOP_KEY_A)
        (sd / "00078380.581").write_text("[SCRIPT_EN_MODE EN]\r\n[DEBUG_MODE EN]\r\n")
        print(f"wrote {sd / 'DEVELOP.MOD'} (10 B) + {sd / '00078380.581'} ([SCRIPT_EN_MODE EN] + [DEBUG_MODE EN])")
        return

    loader = KPHB_DIR / "loader_ram.bin"
    assert loader.exists(), f"missing {loader}; run mods/assets/kphb/build.py"

    (sd / "script").mkdir(exist_ok=True)
    (sd / "KPHB").mkdir(exist_ok=True)
    (sd / "script/startup.ttl").write_text(STARTUP_TTL)
    (sd / "KPHB/CMD.TXT").write_text(CMD_TXT)
    shutil.copy2(loader, sd / "KPHB/LOADER.BIN")

    # Clean stale triggers from other modes
    (sd / "DUMP.REQ").unlink(missing_ok=True)
    for stale in ("AUTOEXEC.BIN", "MENU.KPHB", "PATCHER.KPHB", "AGENT.KPHB", "APPS/FINEFOC.KPHB"):   # MENU.KPHB wins over AUTOEXEC.BIN at boot; FINEFOC drove the lens outside live view
        (sd / "KPHB" / stale).unlink(missing_ok=True)
        (sd / "KPHB" / stale).with_suffix(".KPH").unlink(missing_ok=True)

    if mode == "dump":
        req = dump_req if dump_req is not None else "130\r\n"
        (sd / "DUMP.REQ").write_text(req)
        print(f"prepared ZERO-FLASH dump card at {sd} (DUMP.REQ={req.strip()!r})")
    elif mode == "hello":
        shutil.copy2(KPHB_DIR / "hello.kphb", sd / "KPHB/AUTOEXEC.BIN")
        print(f"prepared ZERO-FLASH hello.kphb card at {sd}")
    elif mode == "patcher":
        shutil.copy2(KPHB_DIR / "patcher.kphb", sd / "KPHB/AUTOEXEC.BIN")
        if not (sd / "KPHB/MODS.INI").exists():
            (sd / "KPHB/MODS.INI").write_text(DEFAULT_MODS_INI)
        print(f"prepared ZERO-FLASH patcher.kphb + MODS.INI card at {sd}")
    elif mode == "doom":
        shutil.copy2(KPHB_DIR / "doom.kphb", sd / "KPHB/AUTOEXEC.BIN")
        assert DOOM_WAD.exists(), f"missing {DOOM_WAD}"
        shutil.copy2(DOOM_WAD, sd / "KPHB/DOOM1.WAD")
        print(f"prepared ZERO-FLASH Doom card at {sd}")
    elif mode == "launcher":
        (sd / "KPHB/APPS").mkdir(exist_ok=True)
        shutil.copy2(KPHB_DIR / "menu.kphb", sd / "KPHB/MENU.KPHB")
        shutil.copy2(KPHB_DIR / "agent.kphb", sd / "KPHB/AGENT.KPHB")   # USB test agent: polls KPHB/AGENT.IN
        shutil.copy2(KPHB_DIR / "hello.kphb", sd / "KPHB/APPS/HELLO.KPHB")
        shutil.copy2(KPHB_DIR / "lvhist.kphb", sd / "KPHB/APPS/LVHIST.KPHB")
        shutil.copy2(KPHB_DIR / "usbconn.kphb", sd / "KPHB/APPS/USBCONN.KPHB")
        shutil.copy2(KPHB_DIR / "userbox.kphb", sd / "KPHB/APPS/USERBOX.KPHB")
        shutil.copy2(KPHB_DIR / "starfwhm.kphb", sd / "KPHB/APPS/STARFWHM.KPHB")
        shutil.copy2(KPHB_DIR / "tonecurve.kphb", sd / "KPHB/APPS/TONECURV.KPHB")
        shutil.copy2(KPHB_DIR / "fxhold.kphb", sd / "KPHB/APPS/FXHOLD.KPHB")
        shutil.copy2(KPHB_DIR / "staraf.kphb", sd / "KPHB/APPS/STARAF.KPHB")
        shutil.copy2(KPHB_DIR / "afhv.kphb", sd / "KPHB/APPS/AFHV.KPHB")
        shutil.copy2(KPHB_DIR / "astro3.kphb", sd / "KPHB/APPS/ASTRO3.KPHB")
        shutil.copy2(KPHB_DIR / "gradnd.kphb", sd / "KPHB/APPS/GRADND.KPHB")
        shutil.copy2(KPHB_DIR / "astroproc.kphb", sd / "KPHB/APPS/ASTROPRC.KPHB")
        shutil.copy2(KPHB_DIR / "lvtrack.kphb", sd / "KPHB/APPS/LVTRACK.KPHB")
        shutil.copy2(KPHB_DIR / "focstack.kphb", sd / "KPHB/APPS/FOCSTACK.KPHB")
        shutil.copy2(KPHB_DIR / "mjpeg.kphb", sd / "KPHB/APPS/MJPEG.KPHB")
        shutil.copy2(KPHB_DIR / "livend.kphb", sd / "KPHB/APPS/LIVEND.KPHB")
        shutil.copy2(KPHB_DIR / "fwlog.kphb", sd / "KPHB/APPS/FWLOG.KPHB")
        shutil.copy2(KPHB_DIR / "snap.kphb", sd / "KPHB/APPS/SNAP.KPHB")
        shutil.copy2(KPHB_DIR / "motion.kphb", sd / "KPHB/APPS/MOTION.KPHB")
        shutil.copy2(KPHB_DIR / "timelaps.kphb", sd / "KPHB/APPS/TIMELAPS.KPHB")
        shutil.copy2(KPHB_DIR / "startrail.kphb", sd / "KPHB/APPS/STARTRL.KPHB")
        ini = APPS_INI
        if DOOM_WAD.exists() and (KPHB_DIR / "doom.kphb").exists():   # doom.kphb: built locally (GPL doomgeneric)
            shutil.copy2(KPHB_DIR / "doom.kphb", sd / "KPHB/APPS/DOOM.KPHB")
            shutil.copy2(DOOM_WAD, sd / "KPHB/DOOM1.WAD")
        else:
            ini = ini[:ini.index("[Doom]")]   # Doom is the last of APPS (tests/test_zeroflash_card.py)
            print(f"no {DOOM_WAD} or doom.kphb (mods/assets/kphb/doom/build_doom.py): Doom left out")
        (sd / "KPHB/APPS.INI").write_text(ini, newline="")
        # the loader runs it at every boot while MODS.INI exists; else the menu's Mods tab or the agent loads it
        shutil.copy2(KPHB_DIR / "patcher.kphb", sd / "KPHB/PATCHER.KPHB")
        if mods:
            if not (sd / "KPHB/MODS.INI").exists():
                (sd / "KPHB/MODS.INI").write_text(DEFAULT_MODS_INI)
        for app in list((sd / "KPHB").rglob("*.KPHB")):   # 8.3 names: a FAT32 card opens no others on the KP; the loader tries X.KPH for X.KPHB
            app.replace(app.with_suffix(".KPH"))
        print(f"prepared ZERO-FLASH launcher card at {sd} (hold GREEN+INFO for the menu{', mods on' if mods else ''})")
    else:
        raise ValueError(f"unknown mode: {mode}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("sd", type=Path, help="target SD card mount directory")
    ap.add_argument("--mode", choices=("dump", "hello", "patcher", "doom", "launcher"), default="dump")
    ap.add_argument("--mods", action="store_true", help="launcher: also a default MODS.INI (runtime mods at boot)")
    ap.add_argument("--dump-req", help="override C:\\DUMP.REQ contents (e.g. '130\\r\\n' or '130 rom\\r\\n')")
    ap.add_argument("--enable-script-mode", action="store_true",
                    help="write DEVELOP.MOD + 00078380.581 to enable SCRIPT_EN_MODE + DEBUG_MODE once")
    opts = ap.parse_args()
    prepare_sd(opts.sd, opts.mode, opts.dump_req, opts.enable_script_mode, opts.mods)


if __name__ == "__main__":
    main()
