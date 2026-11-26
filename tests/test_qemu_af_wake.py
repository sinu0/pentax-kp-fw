"""Q7: AF.S after a wake-up. The camera powers off by itself after 1 minute and a key press boots it again; the AF stubs (sensor,
motor, timers) must start over with the machine reset, so that a half press still reaches focus OK afterwards. Real time (MTTCG), about
2 minutes. Run: .venv/bin/python -I tests/test_qemu_af_wake.py. Skips without a QEMU build."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

AF = "/machine/kp-af"
BOOT = r"New Mode Id 1$"


def focus_ok(q, delta):
    """Half press with the lens target `delta` pulses away; True when the AF chain reports focus OK (decision 0xc)."""
    q.qom_set(AF, "target", q.qom_get(AF, "pos") + delta)
    q.qom_set(AF, "log", 1)
    n = len(q.log)
    q.hold("sws")
    for _ in range(30):
        q.run(100)
        if any(re.search(r"ns decision \w+ c ", l) for _, l in q.log[n:]):
            break
    else:
        return False
    q.qom_set(AF, "log", 0)
    q.hold("sws", False)
    q.run(300)
    return True


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with Session(lens="kaf") as q:
        assert q.wait(BOOT, 15_000), "no boot"
        q.run(1700, turbo=True)
        assert focus_ok(q, 300), "no focus OK before the power-off"
        at = len(q.log)
        assert q.wait(r"Good-bye", 90_000, skip=at, turbo=True), "no auto power off after 90 s"
        q.run(2000)
        at = len(q.log)
        q.press("info", 300)
        assert q.wait(BOOT, 20_000, skip=at), "the camera did not boot again"
        q.run(1700, turbo=True)
        assert focus_ok(q, 300), "no focus OK after the wake-up"
    print("ok")


if __name__ == "__main__":
    main()
