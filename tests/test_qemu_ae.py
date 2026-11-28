"""Q8: the status screen shows Tv/Av in P only while the metering gate is open (docs/qemu-plan.md): power hold (StateInformationService
id 4), photometry done (byte 0x4104e6e7, set by a `shortcut:` hook at the AE write-out since the AE sensor is not modelled) and AE
ids 0x23 + 0x24 (bits 0x30 of AE data byte 0x23). After a half press in P all three are set and the status screen changes (the Tv/Av
boxes appear); after the release and the power hold timeout they are 0 again.
Run: .venv/bin/python -I tests/test_qemu_ae.py. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

REGISTRY = 0x41049D84


def gate(q):
    """(power hold, photometry done, AE byte 0x23 & 0x30) from RAM."""
    def word(addr, unit="w"):
        return int(q.qmp.hmp(f"xp /1{unit}x {addr:#x}").split(":")[1], 16)

    def data(svc, first, off):   # service data byte: buffers at svc+first, index after them (bit 15: write on, read the other)
        idx = word(svc + first + 8)
        return word(word(svc + first + 4 * ((~idx & 1) if idx & 0x8000 else idx & 1)) + 4 + off, "b")

    return (data(word(REGISTRY + 8), 4, 0) >> 7 & 1, word(0x4104E6E7, "b"), data(word(REGISTRY + 0x14), 0xC, 0x23) & 0x30)


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    shot = Path(tempfile.mkdtemp()) / "lcd.png"
    with Session(mode="icount", lens="kaf") as q:
        assert q.wait(r"New Mode Id 1$", 20_000), q.text()[-1500:]
        q.run(1700, turbo=True)
        # the power hold is on from the boot, so the gate is open at idle: Tv/Av show in P
        idle, shown = gate(q), q.screendump(shot)
        print("idle", idle)
        assert idle == (1, 1, 0x30), f"gate at idle: power hold, photometry done, AE 0x23/0x24 = {idle}"
        for _ in range(60):   # the metering timer: power hold off, the firmware clears photometry done and AE id 0x23
            q.run(500)
            if gate(q)[:2] == (0, 0):
                break
        closed = gate(q)
        print("after the timeout", closed, "colours", q.screendump(shot)[3])
        assert closed == (0, 0, 0x20), f"gate not closed after the power hold timeout: {closed}"
        assert q.screendump(shot)[2] != shown[2], "status screen unchanged with the gate closed (Tv/Av boxes still there)"
        q.hold("sws")
        q.run(600)
        held = gate(q)
        q.hold("sws", False)
        q.run(1000)
        print("half press", held)
        assert held == (1, 1, 0x30), f"gate not open after a half press: {held}"
        assert q.screendump(shot)[2] == shown[2], "status screen not back to the one with Tv/Av"
    print("ok")


if __name__ == "__main__":
    main()
