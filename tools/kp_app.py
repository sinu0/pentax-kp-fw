"""`./kp app MODE [viewer args]`: run a zero-flash SD app (doom, hello, patcher) in `qemu view`, as on the camera.

The card is made by tools/zeroflash_sd.py, the same files the real camera gets (`C:\\script\\startup.ttl` + KPHB loader),
in ext/kp-app/<mode>/sd (kept: photos and logs stay there). The firmware is stock unpacked/main.bin with one change:
QEMU has no persistent CAMERA_MODE flash yet, so SCRIPT_EN_MODE is forced on (`FUN_40416dd4` returns 1), as
tests/test_zeroflash.py does.

`./kp app --card SD_DIR [--check | viewer args]`: boot with a copy of that card directory (the owner's card as it is),
in ext/kp-app/card/sd, made anew each time; SD_DIR is only read. PATCHER.LOG and SOUND.LOG are taken out of the copy
first, so that what is there afterwards is this run's. When the viewer ends (--check: a headless boot to the GUI, no
viewer) both logs are printed side by side, the card's own on the left.
"""
import itertools
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools import zeroflash_sd  # noqa: E402

SCRIPT_EN = 0x40416DD4   # FUN_40416dd4: SCRIPT_EN_MODE flag getter
MODES = ("doom", "hello", "patcher", "launcher")


LOGS = ("PATCHER.LOG", "SOUND.LOG")


def firmware(base):
    """base/root: stock main.bin with SCRIPT_EN_MODE on."""
    root = base / "root"
    root.mkdir(parents=True, exist_ok=True)
    mb = bytearray((ROOT / "unpacked/main.bin").read_bytes())
    struct.pack_into("<2I", mb, SCRIPT_EN - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    (root / "main.bin").write_bytes(mb)
    if not (root / "res").exists():
        (root / "res").symlink_to((ROOT / "unpacked/res").resolve())
    return root


def prepare(mode, base):
    """The firmware and, in base/sd, the zero-flash card for `mode`. Returns both."""
    root = firmware(base)
    zeroflash_sd.prepare_sd(base / "sd", mode)
    return root, base / "sd"


def find(card, name):
    """card/KPHB/name whatever the case (a FAT card mounted on Linux may show lower case), or None."""
    for d in card.iterdir():
        if d.is_dir() and d.name.upper() == "KPHB":
            return next((f for f in d.iterdir() if f.name.upper() == name), None)
    return None


def side_by_side(card, copy):
    for name in LOGS:
        cols = []
        for d in (card, copy):
            f = find(d, name)
            cols.append(f.read_text(errors="replace").expandtabs().splitlines() if f else ["(no file)"])
        width = max(len(line) for line in [*cols[0], "card"])
        print(f"\n=== {name}\n{'card':<{width}}   QEMU")
        for a, b in itertools.zip_longest(*cols, fillvalue=""):
            print(f"{a:<{width}} {' ' if a == b else '|'} {b}".rstrip())


def run_card(card, base, rest):
    card, sd = Path(card).resolve(), (base / "sd").resolve()
    if not card.is_dir():
        raise SystemExit(f"--card {card}: not a directory")
    if card.is_relative_to(base.resolve()) or sd.is_relative_to(card):
        raise SystemExit(f"--card {card}: overlaps the working copy {sd}")
    base.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(sd, ignore_errors=True)
    size, free = sum(f.stat().st_size for f in card.rglob("*") if f.is_file()), shutil.disk_usage(base).free
    if size > free - (1 << 30):
        raise SystemExit(f"--card {card}: {size >> 20} MiB does not fit ({free >> 20} MiB free, 1 GiB is kept)")
    shutil.copytree(card, sd)
    for p in (sd, *sd.rglob("*")):
        p.chmod(p.stat().st_mode | 0o200)   # a read-only source must not make a read-only card
    for name in LOGS:
        if f := find(sd, name):
            f.unlink()
    print(f"copy of {card} in {sd}")
    root = firmware(base)
    if "--check" in rest:
        from emu.targets.qemu import Session
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            if q.wait(r"New Mode Id [123]$", 60_000):
                q.run(8000)   # past the agent's and the menu's start
            else:
                print("the boot did not reach the GUI; last lines:", *[l for _, l in q.log[-20:]], sep="\n")
    else:
        view = [sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "view", "--root", str(root), "--sdcard", str(sd)]
        try:
            subprocess.run(view + ([] if "--lens" in rest else ["--lens", "kaf"]) + rest)
        except KeyboardInterrupt:   # how the viewer is ended
            pass
    side_by_side(card, sd)


def main(argv):
    if len(argv) >= 2 and argv[0] == "--card":
        return run_card(argv[1], ROOT / "ext/kp-app/card", argv[2:])
    if not argv or argv[0] not in MODES:
        raise SystemExit(f"usage: ./kp app {'|'.join(MODES)} [qemu view options]\n       ./kp app --card SD_DIR [--check | qemu view options]")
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
