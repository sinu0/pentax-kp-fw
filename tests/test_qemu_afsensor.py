"""QEMU: the CC's AF-sensor start-up (kp-stub-afsensor.c): M100 is found, its pins answer, and the integrations then run
without errors. Without a lens: no Af*.cpp line, *_ERROR or INT1 dump for 300 ms after the start-up (as the retired Python
model). With a KAF lens only the sensor's own start-up errors are excluded: QEMU still logs AF_SENSOR_READ_ERROR (+INT1 dump)
and VMS_CHANGE_TIME_OVER_ERROR there (docs/af-loop-model.md, soc.md; the Python model had none). Skips without a QEMU build."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

START = r"M100 is not connected|Communication NG|StartUp NG"
BAD = {"none": re.compile(rf"Af\w*\.cpp|_ERROR|INT1 |{START}"), "kaf": re.compile(START)}


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    for lens in BAD:
        with Session(lens=lens) as q:
            assert q.wait(r"M100 Communication", 10_000), q.text()[-1500:]
            at = len(q.log)
            q.run(300)   # about eight integrate / read-out rounds after the start-up
            cc = [t for _, t in q.log if "[CCMain" in t or "[CD]" in t or "[CP]" in t or "[CT]" in t]
            assert any("M100 Communication OK" in t for t in cc), cc[-5:]
            bad = [t for _, t in q.log if not t.startswith("qemu: ") and BAD[lens].search(t)]
            assert not bad, bad[:6]
            assert len(q.log) > at, "the CC went silent"
    print("ok")


if __name__ == "__main__":
    main()
