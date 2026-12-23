"""Safe mode (QEMU, docs/mods.md "Safe mode"): a launcher card with PATCHER.KPHB and MODS.INI.
Boot 1: the patcher applies the mod and creates C:\\KPHB\\BOOTING; the agent deletes it 5 s after the GUI has a
mode. Boot 2, with a BOOTING mark left over: no mod word patched, the SAFE MODE line in PATCHER.LOG, "SAFE MODE" in
the debug banner, and the mark deleted (not created again). The `auto=1` app starts by itself in boots 1 and 3, not in
boot 2. Boot 3, without AGENT.KPHB: the mods are back and the
menu deletes the mark.
Run: .venv/bin/python -I tests/test_qemu_safe_mode.py. Skips without a QEMU build."""
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.armenc import AL, movw  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

DEBUG_MODE = (0x40416D24, 0x40416D50)   # as tests/test_qemu_mods_each.py: the DEBUG_MODE flag getters
ZEBRA = 0x4052255C                      # ldrb r2, [r0] -> movw r2, #235 with zebra_high=235
STOCK = 0xE5D02000
BANNER = 0x40E31370                     # "DebugMode\0\0\0"
SAFE_LINE = "SAFE MODE: previous boot did not finish (C:\\KPHB\\BOOTING found); mods off"


def word(q, addr):
    return int(q.qmp.hmp(f"xp /1wx {addr:#x}").split(":")[1], 16)


def card(base):
    root, sd = kp_app.prepare("launcher", base)
    mb = bytearray((root / "main.bin").read_bytes())
    for getter in DEBUG_MODE:
        struct.pack_into("<2I", mb, getter - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    (root / "main.bin").write_bytes(mb)
    shutil.copy2(ROOT / "mods/assets/kphb/patcher.kphb", sd / "KPHB/PATCHER.KPH")
    (sd / "KPHB/MODS.INI").write_text("zebra_high=235\r\n")
    (sd / "KPHB/APPS.INI").write_text("[Hello]\r\nbin=C:\\KPHB\\APPS\\HELLO.KPHB\r\nauto=1\r\n\r\n"   # no bg=1: not started
                                     "[Histogram]\r\nbin=C:\\KPHB\\APPS\\LVHIST.KPHB\r\nbg=1\r\nauto=1\r\n", newline="")
    return root, sd


def mods_boot(sd, root, clearer):
    """A boot that applies the mod: the mark exists from the patcher until `clearer` deletes it ~5 s after GUI."""
    mark = sd / "KPHB/BOOTING"
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
        assert q.wait(r"\[PATCHER\] done: ok=2 err=0", 15_000), q.text()[-1500:]
        assert mark.exists(), "no BOOTING mark after the patcher"
        assert word(q, ZEBRA) == struct.unpack("<I", movw(2, 235, AL))[0]
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        t_gui = q.guest_ms()
        q.run(3000)
        assert mark.exists(), "mark deleted before the stable point"
        assert "[MENU] autostart C:\\KPHB\\APPS\\LVHIST.KPHB rc=1" in q.text(), q.text()[-1500:]
        if clearer == "AGENT":
            assert any("[AGENT] mods on: zebra_high" in l for _, l in q.log), q.text()[-1500:]
        assert q.wait(rf"\[{clearer}\] stable start: C:\\KPHB\\BOOTING deleted", 15_000), q.text()[-1500:]
        assert q.guest_ms() - t_gui >= 4500, q.guest_ms() - t_gui
        assert not mark.exists(), "mark still there after the stable point"
    assert SAFE_LINE not in (sd / "KPHB/PATCHER.LOG").read_text()
    print(f"  ok  mods on, BOOTING created, deleted by {clearer} after the stable point")


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-safe-") as td:
        root, sd = card(Path(td))
        mark = sd / "KPHB/BOOTING"

        mods_boot(sd, root, "AGENT")

        mark.write_bytes(b"")   # as left by a boot that hung
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"\[PATCHER\] SAFE MODE", 15_000), q.text()[-1500:]
            assert q.wait(r"\[PATCHER\] done: ok=3 err=0", 5000), q.text()[-1500:]
            assert not mark.exists(), "boot 2: the mark was not deleted"
            assert word(q, ZEBRA) == STOCK, "boot 2: a mod word was patched in safe mode"
            assert bytes.fromhex(f"{word(q, BANNER):08x}")[::-1] == b"SAFE"
            assert q.wait(r"\[AGENT\] mods: none \(safe mode\)", 10_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(12_000)
            assert not mark.exists(), "boot 2: a mark was created in safe mode"
            assert "[MENU] autostart left out" in q.text() and "LVHIST.KPHB rc=" not in q.text(), q.text()[-1500:]
        log = (sd / "KPHB/PATCHER.LOG").read_text()
        assert SAFE_LINE in log and "zebra" not in log, log
        print("  ok  boot 2: leftover mark -> SAFE MODE logged, banner, no mod words, mark deleted")

        (sd / "KPHB/MODS.INI").unlink()   # no patcher this boot; the last boot's PATCHER.LOG stays on the card
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"\[AGENT\] mods: none\s*$", 25_000), q.text()[-1500:]
        print("  ok  no MODS.INI: the agent reports no mods")
        (sd / "KPHB/MODS.INI").write_text("zebra_high=235\r\n")
        mark.unlink(missing_ok=True)

        (sd / "KPHB/AGENT.KPH").unlink()
        mods_boot(sd, root, "MENU")
    print("qemu safe mode ok")


if __name__ == "__main__":
    main()
