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
    .venv/bin/python -I tools/zeroflash_sd.py /path/to/sd --enable-script-mode
"""
import argparse
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KPHB_DIR = ROOT / "mods/assets/kphb"
DOOM_WAD = ROOT / "ext/dl/doom1.wad"
DEVELOP_KEY_A = bytes.fromhex("07012c1f10031e16052d")

# Bulletproof Cortex-A9 cache-safe zero-flash bootstrap:
# 1. SYS_rcftb loads 8 KiB sector-aligned LOADER.BIN directly into RWX DRAM at 0x48F00000
# 2. SYS_reg patches the first 4 words of never-called SYS_mm (0x4055D590) via non-cacheable RW alias 0xC055D590:
#      0x4055D590: svc #10          (0xEF00000A — Clean+Invalidate ALL L1 D-cache + DSB!)
#      0x4055D594: isb              (0xF57FF06F)
#      0x4055D598: ldr pc, [pc, #-4](0xE51FF004)
#      0x4055D59C: .word 0x48F00000 (kphb_ram_entry, which immediately restores SYS_mm)
# 3. SYS_reg triggers PL310 L2 Clean+Invalidate all 8 ways (0xF81027BC = 0xFF) and waits 20 ms
# 4. SYS_mm jumps cleanly to kphb_ram_entry -> run_stage4_dump() + run_kphb_loader()
STARTUP_TTL = (
    'sendln "SYS_rcftb C:\\KPHB\\LOADER.BIN 0x48F00000 0x4000"\r\n'
    'mpause 50\r\n'
    'sendln "SYS_reg set 0xC055D590 4 0xEF00000A"\r\n'
    'sendln "SYS_reg set 0xC055D594 4 0xF57FF06F"\r\n'
    'sendln "SYS_reg set 0xC055D598 4 0xE51FF004"\r\n'
    'sendln "SYS_reg set 0xC055D59C 4 0x48F00000"\r\n'
    'sendln "SYS_reg set 0xF81027BC 4 0x000000FF"\r\n'
    'mpause 20\r\n'
    'sendln "SYS_mm"\r\n'
)

DEFAULT_MODS_INI = (
    "# Pentax KP fw 1.31 runtime mods (applied in RAM at boot, zero NAND writes)\r\n"
    "bitrate_factor_pct=150\r\n"
    "no_25min_limit=1\r\n"
    "zebra_high=235\r\n"
    "zebra_low=16\r\n"
    "movie_af_speed=1250\r\n"
    "movie_af_wobble_pct=75\r\n"
)


def prepare_sd(sd: Path, mode: str, dump_req: str | None = None,
               enable_script_mode: bool = False) -> None:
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
    shutil.copy2(loader, sd / "KPHB/LOADER.BIN")

    # Clean stale triggers from other modes
    (sd / "DUMP.REQ").unlink(missing_ok=True)
    (sd / "KPHB/AUTOEXEC.BIN").unlink(missing_ok=True)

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
    else:
        raise ValueError(f"unknown mode: {mode}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("sd", type=Path, help="target SD card mount directory")
    ap.add_argument("--mode", choices=("dump", "hello", "patcher", "doom"), default="dump")
    ap.add_argument("--dump-req", help="override C:\\DUMP.REQ contents (e.g. '130\\r\\n' or '130 rom\\r\\n')")
    ap.add_argument("--enable-script-mode", action="store_true",
                    help="write DEVELOP.MOD + 00078380.581 to enable SCRIPT_EN_MODE + DEBUG_MODE once")
    opts = ap.parse_args()
    prepare_sd(opts.sd, opts.mode, opts.dump_req, opts.enable_script_mode)


if __name__ == "__main__":
    main()
