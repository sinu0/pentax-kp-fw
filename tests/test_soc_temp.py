"""Python emulator: the CC's thermistor A/D conversions answer `--set temp_c` (emu/soc/stubs/level.py): the inverse of the DC's
formulas round-trips over -10..70 C, and the shared block 0x41301288 written by the CC follows the knob (~40 s wall)."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path
sys.path.insert(0, str(ROOT / "tests"))

from emu.soc.machine import Machine
from emu.soc.stubs.level import temp_code
from test_qemu_temp import ad_to_c

for c in range(-10, 71):
    for ch, mux in ((0x12, 0), (2, 0), (4, 0), (3, 0), (3, 2)):
        got = ad_to_c({0x12: 0, 2: 1, 4: 4, 3: 2}[ch] if mux != 2 else 5, temp_code(c, ch, mux))
        assert abs(got - c) < 1, f"{c} C channel {ch} mux {mux}: {got:.1f}"

SHARED_WRITE = 0x400E280C  # FUN_400e280c(shared, region, offset, src, n)
m = Machine(cores=2)
regions = {}
m.cpus[1].tap(SHARED_WRITE, lambda cpu: regions.__setitem__(cpu.arg(1), int.from_bytes(m.read(cpu.arg(3), 2), "big")) if 0x38 <= cpu.arg(1) <= 0x3E else None)
m.run(ms=2500)
assert not [x for x in m.log if "Temperature AD-Code 0" in x]
for c in (25, 60):
    m.board["temp_c"] = c
    regions.clear()
    m.run(ms=1500)
    assert len(regions) == 7, regions
    for rid, id in ((0x38, 0), (0x39, 1), (0x3A, 2), (0x3B, 3), (0x3C, 4), (0x3D, 5)):
        got = ad_to_c(id, regions[rid])
        assert abs(got - c) < 1, f"temp_c={c}: id {id} code {regions[rid]} is {got:.1f} C"
print("soc temp ok: the inverse round-trips, the CC's block follows temp_c")
