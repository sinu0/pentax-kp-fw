"""`./kp app MODE [viewer args]`: run a zero-flash SD app (doom, hello, patcher) in `qemu view`, as on the camera.

The card is made by tools/zeroflash_sd.py, the same files the real camera gets (`C:\\script\\startup.ttl` + KPHB loader),
in ext/kp-app/<mode>/sd (kept: photos and logs stay there). The firmware is stock unpacked/main.bin with one change:
QEMU has no persistent CAMERA_MODE flash yet, so SCRIPT_EN_MODE is forced on (`FUN_40416dd4` returns 1), as
tests/test_zeroflash.py does.
"""
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools import zeroflash_sd  # noqa: E402

SCRIPT_EN = 0x40416DD4   # FUN_40416dd4: SCRIPT_EN_MODE flag getter
MODES = ("doom", "hello", "patcher", "launcher")


def prepare(mode, base):
    """base/root: stock main.bin with SCRIPT_EN_MODE on; base/sd: the zero-flash card for `mode`. Returns both."""
    root = base / "root"
    root.mkdir(parents=True, exist_ok=True)
    mb = bytearray((ROOT / "unpacked/main.bin").read_bytes())
    struct.pack_into("<2I", mb, SCRIPT_EN - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    (root / "main.bin").write_bytes(mb)
    if not (root / "res").exists():
        (root / "res").symlink_to((ROOT / "unpacked/res").resolve())
    zeroflash_sd.prepare_sd(base / "sd", mode)
    return root, base / "sd"


def menu_goto(q, name, tabs=1):
    """In an open menu (tab bar on looks): RIGHT `tabs` times (looks -> mods), then DOWN until the menu logs
    `[MENU] at <name>` (an APPS.INI name or a MODS.INI key; menu.c next_row)."""
    import re
    for _ in range(tabs):
        q.press("right", 120)
        q.run(150)
    for _ in range(45):
        at = len(q.log)
        q.press("down", 120)
        q.run(150)
        if q.wait(rf"\[MENU\] at {re.escape(name)}\s*$", 400, at):
            return
    raise AssertionError(f"menu: no row {name!r} on the mods tab")


def menu_ok(q):
    """OK on the selected row; a feature that drives the hardware (APPS.INI warn=1, the motor and bitrate mods)
    first shows the "untested!" warning with cancel selected: RIGHT to ok, then OK."""
    at = len(q.log)
    q.press("ok", 120)
    q.run(300)
    if q.wait(r"\[MENU\] warning (?!ok|cancel)", 300, at):
        q.press("right", 120)
        q.run(150)
        at = len(q.log)
        q.press("ok", 120)
        q.run(300)
        assert q.wait(r"\[MENU\] warning ok", 1000, at), q.text()[-1500:]


def main(argv):
    if not argv or argv[0] not in MODES:
        raise SystemExit(f"usage: ./kp app {'|'.join(MODES)} [qemu view options]")
    mode, rest = argv[0], argv[1:]
    if mode == "doom" and not zeroflash_sd.DOOM_WAD.exists():
        raise SystemExit(f"missing {zeroflash_sd.DOOM_WAD}: put the shareware DOOM1.WAD there (README.md)")
    root, sd = prepare(mode, ROOT / "ext/kp-app" / mode)
    view = [sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "view", "--root", str(root), "--sdcard", str(sd)]
    if "--lens" not in rest:
        view += ["--lens", "kaf"]
    os.execv(sys.executable, view + rest)


if __name__ == "__main__":
    main(sys.argv[1:])
