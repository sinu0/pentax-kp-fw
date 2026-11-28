"""Q8: the status screen shows Tv/Av in P only while the metering gate is open (docs/qemu-plan.md): power hold (StateInformationService
id 4), photometry done (byte 0x4104e6e7, set by a `shortcut:` hook at the AE write-out since the AE sensor is not modelled) and AE
ids 0x23 + 0x24 (bits 0x30 of AE data byte 0x23). After a half press in P all three are set and the status screen changes (the Tv/Av
boxes appear); after the release and the power hold timeout they are 0 again.
The viewfinder Bv follows the QOM knob /machine scene-ev (EV at ISO 100, default 10 = the AE defaults 1/125 F2.8): a brighter
scene gives a faster shutter in P (a `shortcut:` hook hands the AE program the photometry's Bv, AE id 0x2b).
Run: .venv/bin/python -I tests/test_qemu_ae.py. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

_TMP = tempfile.TemporaryDirectory()  # removed at exit

REGISTRY = 0x41049D84


def word(q, addr, unit="w"):
    return int(q.qmp.hmp(f"xp /1{unit}x {addr:#x}").split(":")[1], 16)


def data(q, svc, first, off):   # service data byte: buffers at svc+first, index after them (bit 15: write on, read the other)
    idx = word(q, svc + first + 8)
    return word(q, word(q, svc + first + 4 * ((~idx & 1) if idx & 0x8000 else idx & 1)) + 4 + off, "b")


def gate(q):
    """(power hold, photometry done, AE byte 0x23 & 0x30) from RAM."""
    return (data(q, word(q, REGISTRY + 8), 4, 0) >> 7 & 1, word(q, 0x4104E6E7, "b"),
            data(q, word(q, REGISTRY + 0x14), 0xC, 0x23) & 0x30)


def tv_av(q):
    """AE ids 2 and 3 (Tv, Av: data bytes 0x10, 0x11; 8 steps per EV, 1/125 = 124, F2.8 = 92)."""
    ae = word(q, REGISTRY + 0x14)
    return data(q, ae, 0xC, 0x10), data(q, ae, 0xC, 0x11)


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    shot = Path(_TMP.name) / "lcd.png"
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
        assert tv_av(q) == (124, 92), f"default scene-ev: Tv/Av {tv_av(q)}, want the AE defaults 1/125 F2.8"
        seen = {}
        for ev in (15, 5):
            q.qom_set("/machine", "scene-ev", ev)
            q.run(600)
            seen[ev] = tv_av(q), q.screendump(shot)[2]
            print("scene-ev", ev, "Tv/Av", seen[ev][0])
        assert seen[15][0][0] > seen[5][0][0], f"Tv does not follow the scene: EV 15 {seen[15][0]}, EV 5 {seen[5][0]}"
        assert seen[15][1] != seen[5][1], "status screen the same for EV 15 and EV 5"
        q.qom_set("/machine", "scene-ev", 10)
        q.run(600)
        assert q.screendump(shot)[2] == shown[2], "status screen not back to the default after scene-ev 10"
    print("ok")


if __name__ == "__main__":
    main()
