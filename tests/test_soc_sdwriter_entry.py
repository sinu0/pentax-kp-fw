"""SD Writer entry (docs/mmio.md "Board version and the updater", stage 2 of docs/recovery-plan.md).

`main` jumps to the SD Writer only when DC P0.5 (shutter full press) and PD.1 (AF/AE-L) read low and, for
board versions above 1, P9.1 (card door, read by the CC as well) reads low too. The LED on P9.2 (card
access LED) blinks twice first. Checked for all 16 board versions and all 8 pin combinations (~40 s wall),
then the CC's switch block is checked for the same three pins on a running machine (~6 s).
"""
import sys
from itertools import product
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import device
from emu.soc.devices.gpio import P0, P9, PD
from emu.soc.machine import Machine

MAIN, AFTER_CHECK, SD_WRITER, PTIMER_WAIT = 0x40313A3C, 0x4030F0EE, 0x40006ADC, 0x403152E0
P9_PDR = 0xD0002024
PINS = (("P0.5 shutter", P0, 0x20), ("PD.1 AF/AE-L", PD, 0x02), ("P9.1 card door", P9, 0x02))


def boot(ver, held):
    """Boot until `main` has passed the check. Returns (entry, normal, rising edges of P9.2)."""
    writes = []
    plain = device.Bus.write

    def spy(self, uc, off, size, value, user):
        if user[1] + off == P9_PDR:
            writes.append(value)
        return plain(self, uc, off, size, value, user)

    device.Bus.write = spy
    try:
        m = Machine(board={"board_ver": ver})
        levels = m.dev["gpio"].levels
        for (_, port, mask), down in zip(PINS, held):
            if down:
                levels[port] &= ~mask
        cpu, seen = m.cpus[0], set()
        cpu.stub(PTIMER_WAIT, lambda c: None)  # the 2 blinks wait on the private timer: 20 s of host time each
        for addr in (MAIN, AFTER_CHECK, SD_WRITER):
            cpu.tap(addr, lambda c, addr=addr: seen.add(addr))
        reason = m.run(ms=70)
    finally:
        device.Bus.write = plain
    assert reason.startswith("time:"), reason
    assert MAIN in seen and (AFTER_CHECK in seen) != (SD_WRITER in seen), (ver, held, seen)
    rising = sum(1 for a, b in zip([0] + writes, writes) if b & 4 and not a & 4)
    return SD_WRITER in seen, AFTER_CHECK in seen, rising


# 1. every board version x every combination of held pins
entered = 0
for ver, held in product(range(16), product((0, 1), repeat=3)):
    want = held[0] and held[1] and (ver < 2 or held[2])  # P9.1 is tested only above version 1
    entry, normal, blinks = boot(ver, held)
    assert entry == bool(want), f"board version {ver}, held {held}: entry {entry}, expected {bool(want)}"
    assert blinks == (2 if want else 0), f"board version {ver}, held {held}: P9.2 rose {blinks} times"
    entered += entry
assert entered == 16 + 2, entered  # all three held on 16 versions, plus shutter + AF/AE-L alone on versions 0 and 1
print(f"16 versions x 8 pin combinations: {entered} entries (all three held: 16; shutter + AF/AE-L only: versions 0, 1)")

# 2. buttons released (the default levels): a normal boot, never the SD Writer, P9.2 quiet
for ver in range(16):
    entry, normal, blinks = boot(ver, (0, 0, 0))
    assert normal and not entry and blinks == 0, (ver, entry, normal, blinks)
print("buttons released: normal boot on all 16 versions, P9.2 stays low")

# 3. the CC carries the same pins: switch block byte 5 bit 1 = swr (P0.5), bit 0 = afstart (PD.1),
# byte 7 bit 2 = P9.1 (card door); a pressed key reads 0 and the CC scans every 42 ms
BLOCK = 0x41300020


def block(held):
    m = Machine(cores=2)
    assert m.run(ms=1700).startswith("time:")  # the CC scans from ~1500 ms (emu/soc/keys.py)
    levels = m.dev["gpio"].levels
    for (_, port, mask), down in zip(PINS, held):
        if down:
            levels[port] &= ~mask
    assert m.run(ms=1000).startswith("time:")  # afstart and the door are debounced over several scans (~200-400 ms, more under load)
    return m.read(BLOCK, 17)


idle, down = block((0, 0, 0)), block((1, 1, 1))
assert idle[5] & 3 == 3 and idle[7] & 4, idle.hex()
assert down[5] & 3 == 0 and not down[7] & 4, down.hex()
assert [b for i, b in enumerate(idle) if i not in (5, 7)] == [b for i, b in enumerate(down) if i not in (5, 7)]
assert (idle[5] & ~3, idle[7] & ~4) == (down[5] & ~3, down[7] & ~4)
print("CC switch block: P0.5 -> byte 5 bit 1, PD.1 -> byte 5 bit 0, P9.1 -> byte 7 bit 2; nothing else moves")
