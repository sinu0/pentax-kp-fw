"""QEMU: the CC's thermistor A/D conversions answer the QOM knob /machine temp-c (qemu/hw/misc/kp-stub-level.c): the shared
block 0x41301288 (7 x u16 big-endian AD codes) decodes with the DC's formulas (docs/temperature.md) to the knob's
temperature. Skips without a QEMU build."""
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

BLOCK = 0x41301288


def ad_to_c(id, x):
    """The DC's formulas, as studio/server/src/temp.rs `ad_to_c`."""
    if id in (2, 3):
        k = 4034 / (math.log(0.75 * (1024 - x) / x - 0.06912) + 13.53)
    elif id == 4:
        k = 4250 / (math.log(0.2 * x / (1024 - x)) + 14.254)
    else:
        k = 4100 / (math.log(0.44118 * x / (1024 - x)) + 13.751)
    return k - 273.15


def codes(q):
    b = [int(x, 16) for ln in q.qmp.hmp(f"xp /14bx {BLOCK:#x}").splitlines() for x in ln.split(":")[1].split()]
    return [b[2 * i] << 8 | b[2 * i + 1] for i in range(7)]


def check(c, ad):
    assert all(ad), f"a thermistor read 0: {ad}"
    for id in (0, 1, 2, 3, 4, 5):   # id 6 is a copy of id 2's raw code read with formula A in Studio
        got = ad_to_c(id, ad[id])
        assert abs(got - c) < 1, f"temp-c {c}: id {id} code {ad[id]} is {got:.1f} C"


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with Session() as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.run(1700)
        assert "Temperature AD-Code 0" not in q.text(), q.text()[-1500:]
        check(25, codes(q))
        for c in (-10, 60.5):
            q.qom_set("/machine", "temp-c", c)
            q.run(1500)
            check(c, codes(q))
        bad = q.qmp.call("qom-set", path="/machine", property="temp-c", value=-300)   # -273.15 would divide by zero
        assert "desc" in bad and q.qom_get("/machine", "temp-c") == 60.5, (bad, q.qom_get("/machine", "temp-c"))
    print("ok")


if __name__ == "__main__":
    main()
