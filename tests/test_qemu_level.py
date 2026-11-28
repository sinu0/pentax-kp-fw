"""QEMU: the CC accelerometer (qemu/hw/misc/kp-stub-level.c) answers, CC shared data block 10 holds orientation 1
(landscape) and roll 0 by default, and the live-view level gauge follows the QOM knob /machine level ("X,Y,Z" milli-g).
Python twin: tests/test_soc_level.py. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402

_TMP = tempfile.TemporaryDirectory()  # removed at exit

BLOCK10 = 0x413009C0         # CC shared data block 10: orientation, roll, pitch (half degrees) ... (docs/soc.md)
GAUGE = (448, 690, 50, 78)   # x0, x1, y0, y1: the horizontal level gauge, top right of the live-view screen
DEFAULT, TILT = "-707,-707,0", "-669,-743,0"   # level; roll 3 degrees


def block10(q):
    """(orientation, roll, pitch)."""
    b = [int(x, 16) for x in q.qmp.hmp(f"xp /3bx {BLOCK10:#x}").split(":")[1].split()]
    return b[0], (b[1] ^ 0x80) - 0x80, (b[2] ^ 0x80) - 0x80


def gauge(q, path):
    w, h, px, _ = q.screendump(path)
    x0, x1, y0, y1, n = *GAUGE, len(px) // (w * h)
    return b"".join(px[n * (w * y + x0):n * (w * y + x1)] for y in range(y0, y1))


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    tmp = Path(_TMP.name)
    png.write(tmp / "gray.png", 320, 240, bytes((128, 128, 128, 255)) * 320 * 240)  # a still: only the gauge may change
    with Session() as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.qom_set("/machine/kp-framesrc", "source", str(tmp / "gray.png"))
        q.run(1700)   # the CC scans keys from about 1.5 s of guest time
        assert "Accelerometer" not in q.text(), q.text()[-1500:]
        assert block10(q) == (1, 0, 0), f"block 10 at the default level: {block10(q)}"
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 15_000), q.text()[-1500:]
        q.run(1000)
        level = gauge(q, tmp / "level.png")
        q.qom_set("/machine", "level", TILT)
        assert q.qom_get("/machine", "level") == TILT
        q.run(1000)
        tilted, tilt = gauge(q, tmp / "tilt.png"), block10(q)
        q.qom_set("/machine", "level", DEFAULT)
        q.run(1000)
        back = gauge(q, tmp / "back.png")
        q.hold("live", False)
    print("block 10 tilted", tilt, "screens in", tmp)
    assert tilt[:2] == (1, 6), f"block 10 tilted 3 degrees: {tilt}"
    assert tilted != level, "the level gauge did not move"
    assert back == level, "the level gauge did not come back"
    print("ok")


if __name__ == "__main__":
    main()
