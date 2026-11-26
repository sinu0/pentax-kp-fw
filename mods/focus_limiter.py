"""Universal Contrast-AF Focus Limiter (K-3 III / K-1 II / KF FocusLimiter backport for ALL lenses).

Ricoh restricts its official Focus Limiter to only two macro lenses (DFA 100 AW & DA 35 Ltd).
KP's ContrastAfService calls `FUN_405c7ec0` from 9 search/scan sites to get the maximum
focus-drive travel in pulses (0x7fff = 32767 for SDM/DC/PLM, 0xffff = 65535 for screw-drive).
Clamping both return immediates to `LIMIT_PULSES` bounds live-view / movie AF focus hunting
for EVERY K-mount AF lens.
"""
from emu.armenc import EQ, movw

NE = 1  # ARM condition code NE

ADDR_PULSE = 0x405C7ED0  # movwne r0, #0x7fff (SDM/DC/PLM max search travel)
ADDR_SCREW = 0x405C7ED4  # movweq r0, #0xffff (screw-drive max search travel)
LIMIT_PULSES = 3000      # max scan travel in pulses (stock 32767 / 65535)


def apply(fw):
    fw.patch(ADDR_PULSE, movw(0, 0x7FFF, NE), movw(0, LIMIT_PULSES, NE))
    fw.patch(ADDR_SCREW, movw(0, 0xFFFF, EQ), movw(0, LIMIT_PULSES, EQ))


def verify(emu):
    caf = emu.alloc(0x80)
    emu.w32(caf + 0x6C, emu.alloc(0x40))
    # Verify both pulse-driven (SDM/DC/PLM) and screw-drive lenses return LIMIT_PULSES
    emu.stub(0x406C8594, ret=1)
    got_pulse = emu.call(0x405C7EC0, caf)
    emu.stub(0x406C8594, ret=0)
    got_screw = emu.call(0x405C7EC0, caf)
    assert got_pulse == LIMIT_PULSES, f"pulse lens limit {got_pulse} != {LIMIT_PULSES}"
    assert got_screw == LIMIT_PULSES, f"screw lens limit {got_screw} != {LIMIT_PULSES}"
    print(f"    Universal Focus Limiter (FUN_405c7ec0): SDM/DC={got_pulse} pls, screw={got_screw} pls (stock 32767/65535)")
