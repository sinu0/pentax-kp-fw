"""CC accelerometer (emu/soc/stubs/level.py): ElectronicLevelService starts, writes CC shared data block 10, and its
roll / pitch follow the `level` knob (~40 s wall)."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc.machine import Machine

SHARED_WRITE = 0x400E280C  # FUN_400e280c(shared, block, offset, src, n): CC shared data
LEVEL_INIT = 0x18          # ElectronicLevelService+0x18: 1 once Initialize found the chip

m = Machine(cores=2)
blocks, this = [], []


def shared_write(cpu):
    if cpu.arg(1) == 10:
        blocks.append(m.read(cpu.arg(3), cpu.arg(4)))


m.cpus[1].tap(SHARED_WRITE, shared_write)
m.cpus[1].tap(0x400B6A2C, lambda cpu: this.append(cpu.arg(0)))  # FUN_400b6a2c(service): copies to block 10
reason = m.run(ms=2000, until=r"New Mode Id 1$")
assert reason.startswith("log:"), reason
m.run(ms=500)  # the filter settles after 6 samples (12.5 Hz)


def angles():
    b = blocks[-1]
    return b[0], int.from_bytes(b[1:2], "big", signed=True), int.from_bytes(b[2:3], "big", signed=True)


bad = [line for line in m.log if "Accelerometer" in line or "ACC-IC" in line]
assert not bad, bad[:3]
assert blocks and this, "block 10 never written"
assert m.read(this[-1] + LEVEL_INIT, 1)[0] == 1
assert angles() == (1, 0, 0), f"default: orientation, roll, pitch {angles()}, want landscape (1), level"
# Roll 10 degrees either way (the CC's units are half degrees), then pitch.
for vec, want in (("-587,-839,0", (1, 20, 0)), ("-839,-587,0", (1, -20, 0)), ("-696,-696,174", (1, 0, -20))):
    m.board["level"] = vec
    m.run(ms=700)
    assert angles() == want, f"level={vec}: {angles()}, want {want}"
print(f"soc level ok: block 10 written {len(blocks)} times, landscape level by default, roll/pitch follow the knob")
