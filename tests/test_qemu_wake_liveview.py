"""Live view after an auto power off and a key wake-up (the stubs must start over with the machine reset).

The camera powers off after its default 1 minute and a key press boots it again; live view must then work (frames change).
Run: .venv/bin/python -I tests/test_qemu_wake_liveview.py (about 2 minutes)
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

BOOT = r"New Mode Id 1$"
BAD = ("AfSensorStartUp NG", "is busy", "SLVS-EC Training NG", "Frame Drop by Process")


def main():
    if not QEMU.exists():
        raise SystemExit(f"{QEMU} is missing: run tools/qemu/build.sh")
    with tempfile.TemporaryDirectory() as tmp, Session() as q:
        tmp = Path(tmp)
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=320x240:rate=30", "-t", "2",
                        str(tmp / "a.mp4")], check=True)
        assert q.wait(BOOT, 15000), "no boot"
        q.qom_set("/machine/kp-framesrc", "source", str(tmp / "a.mp4"))
        at = len(q.log)
        assert q.wait(r"Good-bye", 80000, skip=at, turbo=True), "no auto power off after 80 s"
        # kp-stub-ppu.c cuts the supply as the DC enters this log line; a key before the cut wakes nothing (probably why the old fixed
        # 2 s wait once lost the wake press)
        assert q.wait(r"PPU and DC.DC Shut Down", 10000, skip=at), "no power cut"
        q.run(500)
        at = len(q.log)
        q.press("info", 300)
        assert q.wait(BOOT, 20000, skip=at), "the camera did not boot again"
        q.run(2500)
        at = len(q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 20000, skip=at), q.text()[-1500:]
        q.run(1000)
        shots = []
        for i in range(4):
            q.run(250)
            shots.append(q.screendump(tmp / f"lv{i}.png"))
        assert len({s[2] for s in shots}) > 1, "live view picture did not change after the wake-up"
        text = "\n".join(line for _, line in q.log[at:])
        bad = [b for b in BAD if b in text and b != "Frame Drop by Process"]
        assert not bad, bad
        # under MTTCG each screendump holds QEMU's lock ~140 ms (8 VSYNCs at the KP's 60 Hz): a dropped frame per dump is the
        # measurement, not the model; icount stops the guest clock meanwhile, so it stays strict (decision #41)
        assert text.count("Frame Drop by Process") <= len(shots), text.count("Frame Drop by Process")
    print("ok: live view works after power off and wake-up")


if __name__ == "__main__":
    main()
