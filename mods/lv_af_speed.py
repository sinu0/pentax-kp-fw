"""Still live-view Contrast-AF screw-drive speed cap 7000 -> 9000 pulses/s (docs/af.md, proposal 3).

Patches `movweq r6, #7000` at 0x405ca6e8 inside ContrastAfService's search-speed
computation so body-driven (screw-drive KAF/FA/DA) lenses sweep faster during still
live-view AF. Does not affect movie mode or SDM/DC lenses.
"""
from emu.armenc import EQ, movw
from emu.targets import af

ADDR = 0x405CA6E8  # movweq r6, #7000
STOCK = 7000
SPEED = 9000


def apply(fw):
    fw.patch(ADDR, movw(6, STOCK, EQ), movw(6, SPEED, EQ))


def verify(emu):
    # Test body-driven (screw-drive) lens: pulse_lens=0 -> hits the 0x405ca6e8 cap
    now = af.search_speed(emu, 72, 60.0, pulse_lens=0, movie=0)[0]
    assert now == SPEED, f"still LV body-driven cap {now} != {SPEED}"
    print(f"    still LV screw-drive AF cap: {STOCK} -> {now} pulses/s")
