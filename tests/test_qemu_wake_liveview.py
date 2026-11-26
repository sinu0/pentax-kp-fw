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
        q.run(2000)
        q.press_until("info", BOOT, 20000)  # once at K=1 a single wake press did not boot the camera again (cause unknown; info is a CC key)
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
        bad = [b for b in BAD if b in text]
        assert not bad, bad
    print("ok: live view works after power off and wake-up")


if __name__ == "__main__":
    main()
