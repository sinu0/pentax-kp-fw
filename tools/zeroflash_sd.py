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


APPS_INI = (
    "[Doom]\r\nbin=C:\\KPHB\\APPS\\DOOM.KPHB\r\ndesc=Doom shareware: arrows move, AF/shutter fire, OK enter, ERASE back\r\n\r\n"
    "[Hello]\r\nbin=C:\\KPHB\\APPS\\HELLO.KPHB\r\ndesc=OSD1 colour test, writes HELLO.TXT, back after 1.5 s\r\n\r\n"
    "[LV histogram]\r\nbin=C:\\KPHB\\APPS\\LVHIST.KPHB\r\nbg=1\r\nuses=screen\r\ndesc=Luminance histogram in live view; OK again stops it\r\n\r\n"
    "[USB connect]\r\nbin=C:\\KPHB\\APPS\\USBCONN.KPHB\r\ndesc=Tell the camera a USB cable is in (PTP without a cold boot); again = out\r\n\r\n"
    "[USER Mode BOX]\r\nbin=C:\\KPHB\\APPS\\USERBOX.KPHB\r\ndesc=K-3 III USER BOX: save/load 8 setting banks (0..0x1AD) on SD card\r\n\r\n"
    "[Star FWHM]\r\nbin=C:\\KPHB\\APPS\\STARFWHM.KPHB\r\nbg=1\r\nuses=screen\r\ndesc=Astrophoto Assist: live star FWHM focus readout in live view; OK stops\r\n\r\n"
    "[Tone Curve]\r\nbin=C:\\KPHB\\APPS\\TONECURV.KPHB\r\nbg=1\r\nuses=screen\r\ndesc=K-3 III Tone Curve overlay in live view (ISP gamma / LV curve); OK stops\r\n\r\n"
    "[Fx While Pressed]\r\nbin=C:\\KPHB\\APPS\\FXHOLD.KPHB\r\nbg=1\r\nuses=raw\r\ndesc=K-3 III While Pressed: hold RAW/Fx to override setting (FXHOLD.INI); OK stops\r\n\r\n"
    "[Star AF]\r\nbin=C:\\KPHB\\APPS\\STARAF.KPHB\r\nbg=1\r\ndesc=Astrophoto Assist: live Star AF V-curve sweep (press RAW in LV); OK stops\r\n\r\n"
    "[AF Point H/V]\r\nbin=C:\\KPHB\\APPS\\AFHV.KPHB\r\nbg=1\r\nuses=none\r\ndesc=K-3 III AF Point Memory: separate OVF AF point for H/V orientation; OK stops\r\n\r\n"
    "[AstroTracer T3]\r\nbin=C:\\KPHB\\APPS\\ASTRO3.KPHB\r\nbg=1\r\ndesc=K-3 III Astrotracer Type 3: GPS-less optical star drift cal (RAW in LV)\r\n\r\n"
    "[Grad ND]\r\nbin=C:\\KPHB\\APPS\\GRADND.KPHB\r\ndesc=K-3 III Grad ND Shooting: the last two DNG shots (or KPHB/GRADND/SHOT1+2) across a tilted horizon\r\n\r\n"
    "[Astro Process]\r\nbin=C:\\KPHB\\APPS\\ASTROPRC.KPHB\r\ndesc=Astro look for the last DNG shot (half-size JPEG): sky/clarity/stars/cast/fringe/vignette\r\n\r\n"
    "[LV Tracker]\r\nbin=C:\\KPHB\\APPS\\LVTRACK.KPHB\r\nbg=1\r\ndesc=Live View SAD Subject Tracker: press RAW in LV to lock & track target\r\n\r\n"
    "[Fine Focus and Stack]\r\nbin=C:\\KPHB\\APPS\\FOCSTACK.KPHB\r\nbg=1\r\ndesc=Live view, AF lever on AF: RAW opens focus steps and the stack; OK stops\r\n\r\n"
    "[MJPEG Video]\r\nbin=C:\\KPHB\\APPS\\MJPEG.KPHB\r\nbg=1\r\ndesc=HW MJPEG AVI: 2K/2.5K/3K, 1080p50/60, 720p100..360p200 slow-mo + bench (RAW rec, GREEN preset list)\r\n\r\n"
    "[Firmware log]\r\nbin=C:\\KPHB\\APPS\\FWLOG.KPHB\r\nbg=1\r\nuses=none\r\ndesc=Appends the camera's own log to KPHB/FW.LOG (hangs, resets); OK again stops\r\n\r\n"
    "[State snapshot]\r\nbin=C:\\KPHB\\APPS\\SNAP.KPHB\r\nbg=1\r\nuses=raw\r\ndesc=RAW appends tasks, LCD, audio and interrupt state to KPHB/SNAP.TXT; OK stops\r\n\r\n"
    "[Motion Shot]\r\nbin=C:\\KPHB\\APPS\\MOTION.KPHB\r\nbg=1\r\ndesc=Live view: a picture when something moves. RAW arms it; KPHB/MOTION.INI; OK stops\r\n\r\n"
    "[Time-lapse]\r\nbin=C:\\KPHB\\APPS\\TIMELAPS.KPHB\r\nbg=1\r\nuses=screen,raw\r\ndesc=M, MF, status screen: RAW starts a series that follows the light; KPHB/TIMELAPS.INI; OK stops\r\n\r\n"
    "[Trails ND HDR Focus]\r\nbin=C:\\KPHB\\APPS\\STARTRL.KPHB\r\ndesc=Last N DNG shots into one: trails, comet, ND filter, HDR / low noise, focus stack (KPHB/TRAILS)\r\n"
)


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
            ini = ini[ini.index("[Hello]"):]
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
