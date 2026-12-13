"""Every runtime mod of patcher.kphb alone (QEMU): one boot per mod of the menu's Mods tab (menu.c MODS[], default
value), with C:\\KPHB\\MODS.INI holding only that mod, as `./kp e2e mods` does on the KP. Per boot: the patcher applies
at least one patch and no error, PATCHER.LOG has one TOTAL line, every patched word reads back its new value, and the
camera still reaches the status screen (mode 1), live view (3), takes a picture (instant review 4, one JPG) and opens
MENU (74). What a mod changes in a recording or the AF is not checked here (docs/kp-e2e.md, "QEMU and the KP"; eye AF
and a cable plug: test_qemu_mods_behaviour.py). Debug mode is on, as on an unlocked camera. Run: .venv/bin/python -I tests/test_qemu_mods_each.py [--save] [KEY...] (--save writes tools/mods_patches.json, the table
`./kp e2e mods` turns the mods on live with).
Skips without a QEMU build."""
import json
import re
import shutil
import struct
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, mods_ini  # noqa: E402

DEBUG_MODE = (0x40416D24, 0x40416D50)   # as tests/test_qemu_mods.py: the DEBUG_MODE flag getters


def word(q, addr, size):
    return int(q.qmp.hmp(f"xp /1{'w' if size == 4 else 'h'}x {addr:#x}").split(":")[1], 16)


def boot(key, line, base):
    root, sd = kp_app.prepare("launcher", base)
    (sd / "KPHB/MODS.OFF").unlink()   # the card starts with the mods switched off
    mb = bytearray((root / "main.bin").read_bytes())
    for getter in DEBUG_MODE:
        struct.pack_into("<2I", mb, getter - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    (root / "main.bin").write_bytes(mb)
    shutil.copy2(ROOT / "mods/assets/kphb/patcher.kphb", sd / "KPHB/PATCHER.KPHB")
    (sd / "KPHB/MODS.INI").write_text(f"# {key} alone\r\n{line}\r\n")
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
        done = q.wait(r"\[PATCHER\] done: ok=\d+ err=\d+", 15_000)
        assert done, f"{key}: no patcher\n{q.text()[-1500:]}"
        ok, err = map(int, re.search(r"ok=(\d+) err=(\d+)", done).groups())
        assert err == 0 and ok >= 1, f"{key}: {done}"
        assert q.wait(r"New Mode Id 1$", 10_000), f"{key}: no status screen\n{q.text()[-1500:]}"
        q.run(max(0, 2500 - q.guest_ms()))
        log = (sd / "KPHB/PATCHER.LOG").read_text(errors="replace")
        assert len(re.findall(r"TOTAL ok=", log)) == 1 and f"TOTAL ok={ok} err=0" in log, f"{key}: {log}"
        patches = mods_ini.patch_lines(log)
        assert len(patches) == ok, f"{key}: {len(patches)} OK lines for ok={ok}"
        for tag, va, size, _, new in patches:
            got = word(q, va, size)
            assert got == new, f"{key}: {tag} @{va:#x} = {got:#x}, not {new:#x}"
        at = len(q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 20_000, at), f"{key}: no live view\n{q.text()[-1500:]}"
        q.run(1000)
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 8000, at), f"{key}: live view did not end\n{q.text()[-1500:]}"
        q.run(800)
        at = len(q.log)
        q.hold("sws")
        q.run(800)
        q.hold("swr")
        q.run(300)
        q.hold("swr", False)
        q.hold("sws", False)
        assert q.wait(r"New Mode Id 4$", 30_000, at), f"{key}: no shot\n{q.text()[-1500:]}"
        q.run(2500)
        at = len(q.log)
        q.press("menu", 150)
        assert q.wait(r"New Mode Id 74$", 8000, at), f"{key}: MENU did not open"
    jpgs = list(sd.rglob("*.JPG"))
    assert len(jpgs) == 1, f"{key}: {jpgs}"
    return key, ok, line, patches


def main(keys, save=False):
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    mods = [m for m in mods_ini.defaults() if not keys or m[0] in keys]
    assert mods, f"no mod named {keys}"
    with tempfile.TemporaryDirectory(prefix="kp-modeach-") as td:
        with ThreadPoolExecutor(3) as pool:
            res = list(pool.map(lambda m: boot(m[0], m[2], Path(td) / m[0]), mods))
    for key, ok, *_ in res:
        print(f"  {key}: {ok} patches, read back; mode 1, live view, shot, MENU")
    # the live patch table of ./kp e2e mods (tools/mods_ini.live): patcher.c is the source, the table is checked against it
    table = json.loads(mods_ini.PATCHES.read_text()) if mods_ini.PATCHES.exists() else {}
    got = json.loads(json.dumps({k: {"line": line, "patches": p} for k, _, line, p in res}))
    stale = [k for k in got if table.get(k) != got[k]]
    if save:
        table.update(got)   # a run on some keys keeps the others
        mods_ini.PATCHES.write_text(json.dumps(table, indent=1) + "\n")
        print(f"saved {mods_ini.PATCHES.relative_to(ROOT)} ({len(stale)} changed: {stale})")
    else:
        assert not stale, f"{mods_ini.PATCHES.relative_to(ROOT)} is stale for {stale}: rerun with --save"
    print(f"qemu mods each ok: {len(res)} mods, each alone")


if __name__ == "__main__":
    main([a for a in sys.argv[1:] if a != "--save"], "--save" in sys.argv)
