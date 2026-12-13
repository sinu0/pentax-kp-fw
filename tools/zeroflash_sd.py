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
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --mode launcher [--mods|--no-mods] [--films DIR]   (GREEN+INFO menu)
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --enable-script-mode
"""
import argparse
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KPHB_DIR = ROOT / "mods/assets/kphb"
DOOM_WAD = ROOT / "ext/dl/doom1.wad"
FILMS_DIR = ROOT / "ext/films"   # film looks + 3D LUTs (KPHB/...), local only: third-party LUT data, never committed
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


APPS_INI = (
    "[Doom]\r\nbin=C:\\KPHB\\APPS\\DOOM.KPHB\r\ndesc=Doom shareware: arrows move, AF/shutter fire, OK enter, ERASE back\r\n\r\n"
    "[Hello]\r\nbin=C:\\KPHB\\APPS\\HELLO.KPHB\r\ndesc=OSD1 colour test, writes HELLO.TXT, back after 1.5 s\r\n\r\n"
    "[LV histogram]\r\nbin=C:\\KPHB\\APPS\\LVHIST.KPHB\r\nbg=1\r\ndesc=Luminance histogram in live view; OK again stops it\r\n\r\n"
    "[USB connect]\r\nbin=C:\\KPHB\\APPS\\USBCONN.KPHB\r\ndesc=Tell the camera a USB cable is in (PTP without a cold boot); again = out\r\n\r\n"
    "[USER Mode BOX]\r\nbin=C:\\KPHB\\APPS\\USERBOX.KPHB\r\ndesc=K-3 III USER BOX: save/load 8 setting banks (0..0x1AD) on SD card\r\n\r\n"
    "[Star FWHM]\r\nbin=C:\\KPHB\\APPS\\STARFWHM.KPHB\r\nbg=1\r\ndesc=Astrophoto Assist: live star FWHM focus readout in live view; OK stops\r\n\r\n"
    "[Tone Curve]\r\nbin=C:\\KPHB\\APPS\\TONECURV.KPHB\r\nbg=1\r\ndesc=K-3 III Tone Curve overlay in live view (ISP gamma / LV curve); OK stops\r\n\r\n"
    "[Fine Focus]\r\nbin=C:\\KPHB\\APPS\\FINEFOC.KPHB\r\ndesc=Astrophoto Assist: calibrated micromotion focus stepper (LEFT/RIGHT, OK zero)\r\n\r\n"
    "[Fx While Pressed]\r\nbin=C:\\KPHB\\APPS\\FXHOLD.KPHB\r\nbg=1\r\ndesc=K-3 III While Pressed: hold RAW/Fx to override setting (FXHOLD.INI); OK stops\r\n\r\n"
    "[Star AF]\r\nbin=C:\\KPHB\\APPS\\STARAF.KPHB\r\nbg=1\r\ndesc=Astrophoto Assist: live Star AF V-curve sweep (press RAW in LV); OK stops\r\n\r\n"
    "[AF Point H/V]\r\nbin=C:\\KPHB\\APPS\\AFHV.KPHB\r\nbg=1\r\ndesc=K-3 III AF Point Memory: separate OVF AF point for H/V orientation; OK stops\r\n\r\n"
    "[AstroTracer T3]\r\nbin=C:\\KPHB\\APPS\\ASTRO3.KPHB\r\nbg=1\r\ndesc=K-3 III Astrotracer Type 3: GPS-less optical star drift cal (RAW in LV)\r\n\r\n"
    "[Grad ND]\r\nbin=C:\\KPHB\\APPS\\GRADND.KPHB\r\ndesc=K-3 III Grad ND Shooting: 2-shot tilted smoothstep DNG/PPM blender\r\n\r\n"
    "[Astro Process]\r\nbin=C:\\KPHB\\APPS\\ASTROPRC.KPHB\r\ndesc=K-3 III Astrophoto Processing: 6-stage sky/clarity/star/cast/fringe/vign\r\n\r\n"
    "[LV Tracker]\r\nbin=C:\\KPHB\\APPS\\LVTRACK.KPHB\r\nbg=1\r\ndesc=Live View SAD Subject Tracker: press RAW in LV to lock & track target\r\n\r\n"
    "[Focus Stack]\r\nbin=C:\\KPHB\\APPS\\FOCSTACK.KPHB\r\nbg=1\r\ndesc=Auto Focus Bracketing: press RAW to shoot N frames + micromotion steps\r\n\r\n"
    "[MJPEG Video]\r\nbin=C:\\KPHB\\APPS\\MJPEG.KPHB\r\nbg=1\r\ndesc=HW MJPEG AVI: 2K/2.5K/3K, 1080p50/60, 720p100..360p200 slow-mo + bench (RAW rec, GREEN mode)\r\n"
)


def put_kphb(src: Path, dst: Path) -> None:
    """Copy a KPHB binary to the card under its 8.3 name: X.KPHB is written as X.KPH. On a FAT32 card (the camera
    formats SDHC cards so) the KP firmware opens no long file name, not even through its ~1 alias (2026-12-11). The
    loader and the menu keep the .KPHB spelling in paths (APPS.INI, boot chain) and try X.KPH first. A stale long-name
    copy is removed so the card has one version only."""
    assert dst.suffix == ".KPHB", dst
    dst.unlink(missing_ok=True)
    shutil.copyfile(src, dst.with_suffix(".KPH"))   # copyfile: no macOS metadata, so fewer ._ files on the card


def put_films(src: Path, sd: Path) -> None:
    """Look sets: SRC/KPHB/{LOOK.BIN,FILMS.TXT,FILMS/} is the film set (kp2 tools/kpfilms.py --luts plus hand-added
    LUTs), SRC/KPHB/{MODERN,ADOBE,KF}/ the other sets (kpsets.py). Look files on the card that SRC does not have are
    removed, so a preset has no stale look. KPHB/LUT.OFF (the camera's 3D LUT master switch) is left alone; the chosen
    set and strength (KPHB/STYLE.CFG) too, a card without one starts with modern at 70 (film at 100 without the set)."""
    k = src / "KPHB"
    kinds = (".LK", ".TN", ".LUT", ".MX", ".BIN", ".TXT")

    def files_of(d):
        return [f for f in d.glob("*") if f.suffix in kinds and not f.name.startswith(".")]

    assert files_of(k / "FILMS") and (k / "LOOK.BIN").exists() and (k / "FILMS.TXT").exists(), f"incomplete film set in {src}"
    for name in ("FILMS", "MODERN", "ADOBE", "KF"):
        dst = sd / "KPHB" / name
        for old in files_of(dst):
            old.unlink()
        files = files_of(k / name)
        if not files:
            continue
        dst.mkdir(parents=True, exist_ok=True)
        for f in files:
            shutil.copyfile(f, dst / f.name)
        print(f"{name.lower()} set: {len(files)} files, {sum(f.suffix == '.LUT' for f in files)} 3D LUTs")
    for name in ("LOOK.BIN", "FILMS.TXT"):
        shutil.copyfile(k / name, sd / "KPHB" / name)
    if (k / "MODERN").is_dir() and not (sd / "KPHB/STYLE.CFG").exists():
        (sd / "KPHB/STYLE.CFG").write_text("modern 70\r\n", newline="")
    print(f"looks from {src}")


def prepare_sd(sd: Path, mode: str, dump_req: str | None = None,
               enable_script_mode: bool = False, mods: bool | None = None, films: Path | None = None) -> None:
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

    had_patcher = any((sd / "KPHB" / n).exists() for n in ("PATCHER.KPH", "PATCHER.KPHB"))
    # Clean stale triggers from other modes
    (sd / "DUMP.REQ").unlink(missing_ok=True)
    for stale in ("AUTOEXEC.BIN", "MENU.KPHB", "PATCHER.KPHB", "AGENT.KPHB",   # MENU wins over AUTOEXEC.BIN at boot
                  "MENU.KPH", "PATCHER.KPH", "AGENT.KPH"):
        (sd / "KPHB" / stale).unlink(missing_ok=True)

    if mode == "dump":
        req = dump_req if dump_req is not None else "130\r\n"
        (sd / "DUMP.REQ").write_text(req)
        print(f"prepared ZERO-FLASH dump card at {sd} (DUMP.REQ={req.strip()!r})")
    elif mode == "hello":
        shutil.copy2(KPHB_DIR / "hello.kphb", sd / "KPHB/AUTOEXEC.BIN")
        print(f"prepared ZERO-FLASH hello.kphb card at {sd}")
    elif mode == "patcher":
        shutil.copy2(KPHB_DIR / "patcher.kphb", sd / "KPHB/AUTOEXEC.BIN")
        (sd / "KPHB/MODS.OFF").unlink(missing_ok=True)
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
        put_kphb(KPHB_DIR / "menu.kphb", sd / "KPHB/MENU.KPHB")
        put_kphb(KPHB_DIR / "agent.kphb", sd / "KPHB/AGENT.KPHB")   # USB test agent: polls KPHB/AGENT.IN
        put_kphb(KPHB_DIR / "hello.kphb", sd / "KPHB/APPS/HELLO.KPHB")
        put_kphb(KPHB_DIR / "lvhist.kphb", sd / "KPHB/APPS/LVHIST.KPHB")
        put_kphb(KPHB_DIR / "usbconn.kphb", sd / "KPHB/APPS/USBCONN.KPHB")
        put_kphb(KPHB_DIR / "userbox.kphb", sd / "KPHB/APPS/USERBOX.KPHB")
        put_kphb(KPHB_DIR / "starfwhm.kphb", sd / "KPHB/APPS/STARFWHM.KPHB")
        put_kphb(KPHB_DIR / "tonecurve.kphb", sd / "KPHB/APPS/TONECURV.KPHB")
        put_kphb(KPHB_DIR / "finefocus.kphb", sd / "KPHB/APPS/FINEFOC.KPHB")
        put_kphb(KPHB_DIR / "fxhold.kphb", sd / "KPHB/APPS/FXHOLD.KPHB")
        put_kphb(KPHB_DIR / "staraf.kphb", sd / "KPHB/APPS/STARAF.KPHB")
        put_kphb(KPHB_DIR / "afhv.kphb", sd / "KPHB/APPS/AFHV.KPHB")
        put_kphb(KPHB_DIR / "astro3.kphb", sd / "KPHB/APPS/ASTRO3.KPHB")
        put_kphb(KPHB_DIR / "gradnd.kphb", sd / "KPHB/APPS/GRADND.KPHB")
        put_kphb(KPHB_DIR / "astroproc.kphb", sd / "KPHB/APPS/ASTROPRC.KPHB")
        put_kphb(KPHB_DIR / "lvtrack.kphb", sd / "KPHB/APPS/LVTRACK.KPHB")
        put_kphb(KPHB_DIR / "focstack.kphb", sd / "KPHB/APPS/FOCSTACK.KPHB")
        put_kphb(KPHB_DIR / "mjpeg.kphb", sd / "KPHB/APPS/MJPEG.KPHB")
        ini = APPS_INI
        if DOOM_WAD.exists() and (KPHB_DIR / "doom.kphb").exists():   # doom.kphb: built locally (GPL doomgeneric)
            put_kphb(KPHB_DIR / "doom.kphb", sd / "KPHB/APPS/DOOM.KPHB")
            shutil.copy2(DOOM_WAD, sd / "KPHB/DOOM1.WAD")
        else:
            ini = ini[ini.index("[Hello]"):]
            print(f"no {DOOM_WAD} or doom.kphb (mods/assets/kphb/doom/build_doom.py): Doom left out")
        (sd / "KPHB/APPS.INI").write_text(ini, newline="")
        # The patcher is always there so that the menu can switch the mods on. MODS.OFF is that switch: a card
        # that gets the patcher for the first time starts off; later runs keep the choice unless --mods/--no-mods.
        put_kphb(KPHB_DIR / "patcher.kphb", sd / "KPHB/PATCHER.KPHB")
        if not (sd / "KPHB/MODS.INI").exists():
            (sd / "KPHB/MODS.INI").write_text(DEFAULT_MODS_INI)
        off = sd / "KPHB/MODS.OFF"
        if mods is None:
            mods = had_patcher and not off.exists()
        if mods:
            off.unlink(missing_ok=True)
        else:
            off.write_text("runtime mods off (launcher menu, Mods tab)\r\n")
        if films:
            put_films(films, sd)
        else:
            print("no film set: film looks and 3D LUTs left out")
        print(f"prepared ZERO-FLASH launcher card at {sd} (hold GREEN+AF for the menu{', mods on' if mods else ', mods off'})")
    else:
        raise ValueError(f"unknown mode: {mode}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("sd", type=Path, help="target SD card mount directory")
    ap.add_argument("--mode", choices=("dump", "hello", "patcher", "doom", "launcher"), default="dump")
    ap.add_argument("--mods", action=argparse.BooleanOptionalAction, default=None,
                    help="launcher: switch the runtime mods at boot on/off (default: off on a new card, else unchanged; "
                         "also in the menu's Mods tab)")
    ap.add_argument("--films", type=Path, help="launcher: film set directory (default ext/films when it exists)")
    ap.add_argument("--dump-req", help="override C:\\DUMP.REQ contents (e.g. '130\\r\\n' or '130 rom\\r\\n')")
    ap.add_argument("--enable-script-mode", action="store_true",
                    help="write DEVELOP.MOD + 00078380.581 to enable SCRIPT_EN_MODE + DEBUG_MODE once")
    opts = ap.parse_args()
    prepare_sd(opts.sd, opts.mode, opts.dump_req, opts.enable_script_mode, opts.mods,
               opts.films or (FILMS_DIR if FILMS_DIR.exists() else None))


if __name__ == "__main__":
    main()
