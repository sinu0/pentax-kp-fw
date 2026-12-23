#!/usr/bin/env python3
"""USER Mode BOX (`userbox.kphb`, backported from K-3 III v2.00) acceptance test on QEMU.

Boots stock fw 1.31 zero-flash launcher -> opens menu -> launches [USER Mode BOX] ->
saves 430 per-user settings to BOX1.UBX -> loads BOX1 (changed=0) -> selects pre-seeded
BOX2.UBX -> loads BOX2 (changed > 0) -> returns cleanly to launcher -> verifies BOX1.UBX
on SD card after exit! Opened again with the same lens on, the list stands on the box saved with it.
"""
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402
from tests.test_qemu_lens_rom import HEAD, PAGE, TAIL  # noqa: E402  (HD DA 16-85)


def fnv_csum(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def main():
    if not QEMU.exists():
        print("skip")
        return

    with tempfile.TemporaryDirectory(prefix="kp-userbox-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[USER Mode BOX]\r\nbin=C:\\KPHB\\APPS\\USERBOX.KPHB\r\ndesc=USER BOX\r\n",
            newline="",
        )
        # Pre-seed BOX2.UBX with a valid 430-byte bank (setting 0x8E=1 Highlight Alert, others 0)
        (sd / "KPHB/USERBOX").mkdir(parents=True, exist_ok=True)
        box2_data = bytearray(0x1AE)
        box2_data[0x8E] = 1
        box2_hdr = struct.pack("<4I", 0x5842504B, 1, 0x1AE, fnv_csum(bytes(box2_data)))
        (sd / "KPHB/USERBOX/BOX2.UBX").write_bytes(box2_hdr + bytes(box2_data) + b"\x00\x00")

        with Session(sdcard=sd, root=root, lens="kaf:" + (HEAD + TAIL + PAGE).hex()) as q:
            assert q.wait(r"\[MENU\] resident", 15_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.hold("green", False)
            q.hold("info", False)
            q.run(400)

            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[USERBOX\] open .*lens c80[0-9a-f], BOX1$", 5000, at), q.text()[-1500:]   # no box knows the lens yet
            q.run(300)

            assert "DPU Com" not in q.text(), "the lens power-up jams the port chip"   # LENS_POWER_ON in kp-stub-keys.c

            # Save current 430 settings to BOX 1
            at = len(q.log)
            q.press("right", 150)
            assert q.wait(r"\[USERBOX\] saved BOX1 ok=1", 5000, at), q.text()[-1500:]
            q.run(300)

            # Load BOX 1 (matches current -> changed=0)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[USERBOX\] loaded BOX1 ok=1 changed=0", 5000, at), q.text()[-1500:]
            q.run(300)

            # Move down to pre-seeded BOX 2 and load it (must apply non-zero diffs!)
            q.press("down", 150)
            q.run(300)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[USERBOX\] loaded BOX2 ok=1 changed=[1-9]", 5000, at), q.text()[-1500:]
            q.run(300)

            # Return to BOX 1 and restore original settings cleanly!
            q.press("up", 150)
            q.run(300)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[USERBOX\] loaded BOX1 ok=1 changed=[1-9]", 5000, at), q.text()[-1500:]
            q.run(300)

            at = len(q.log)
            q.press("right", 150)   # over the existing file
            assert q.wait(r"\[USERBOX\] saved BOX1 ok=1", 5000, at), q.text()[-1500:]
            q.run(300)

            # Exit back to launcher
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[USERBOX\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from USER Mode BOX rc=0", 5000, at), q.text()[-1500:]

            # A box with another drive mode reaches the CC (it shoots by its own copy) once launcher and panel are closed
            def cc_drive():   # ModeInformationService (docs/kp-shots.md), byte 0x0c: 0 Single, 1 Cont H
                def u32(a):
                    return int(q.qmp.hmp(f"xp /1wx {a:#x}").split(":")[1], 16)
                svc = u32(0x41049D84 + 0x10)
                idx = u32(svc + 0x14)
                return u32(u32(svc + 0xC + 4 * ((~idx if idx & 0x8000 else idx) & 1)) + 4 + 0xC) & 0xFF

            box1 = (sd / "KPHB/USERBOX/BOX1.UBX").read_bytes()
            data = bytearray(box1[16:16 + 0x1AE])
            assert cc_drive() == 0 and data[0] == 0, (cc_drive(), data[0])
            data[0x00] = data[0x01] = data[0x13A] = 1
            (sd / "KPHB/USERBOX/BOX2.UBX").write_bytes(box1[:12] + struct.pack("<I", fnv_csum(bytes(data))) + bytes(data) + box1[-2:])
            (sd / "KPHB/USERBOX/BOX1.UBX").write_bytes(box1[:-2] + b"\0\0")   # as saved before boxes knew the lens
            q.run(300)
            at = len(q.log)
            q.press("ok", 150)   # the launcher is still on this app: reopen it, the new BOX2 is read
            assert q.wait(r"\[USERBOX\] open .*lens c80[0-9a-f], BOX2$", 5000, at), q.text()[-1500:]
            q.run(700)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[USERBOX\] loaded BOX2 ok=1 changed=[1-9]", 5000, at), q.text()[-1500:]
            q.run(300)
            for k, line in (("erase", r"\[MENU\] back from"), ("menu", r"\[MENU\] close"), ("menu", r"New Mode Id 1$")):
                q.run(300)
                at = len(q.log)
                q.press(k, 150)
                assert q.wait(line, 5000, at), q.text()[-1500:]
            q.run(1500)
            assert cc_drive() == 1, f"the CC's drive mode is {cc_drive()}, not 1"

        # Verify BOX1.UBX persisted cleanly to the host SD directory on Session close
        box1 = sd / "KPHB/USERBOX/BOX1.UBX"
        assert box1.exists(), "BOX1.UBX not synced to SD"
        raw = box1.read_bytes()
        assert len(raw) == 16 + 0x1AE + 2, len(raw)
        magic, ver, cnt, csum = struct.unpack_from("<4I", raw, 0)
        assert (magic, ver, cnt) == (0x5842504B, 1, 0x1AE), (hex(magic), ver, cnt)
        assert csum == fnv_csum(raw[16:16 + 0x1AE]), "BOX1.UBX checksum mismatch"

    print("qemu userbox ok: saved BOX1.UBX, loaded BOX2, restored BOX1, drive mode reached the CC, verified checksum on SD")


if __name__ == "__main__":
    main()
