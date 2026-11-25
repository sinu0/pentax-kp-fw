"""Movie AF-C wobble step x0.75: less visible focus breathing (docs/af.md, proposal 2).

One float, 1275.0 -> 956.0 at 0x4091e7b0: step = F x K x 1275 / 100000 pulses, only 0x4091df74 loads it.
The cost is a weaker contrast difference per wobble, so AF-C direction gets less reliable in low contrast.
"""
import struct

from emu.targets import af

STEP = af.WOB_STEP_PATCH  # 956.0


def apply(fw):
    fw.patch(af.WOB_STEP_LITERAL, struct.pack("<f", 1275.0), struct.pack("<f", STEP))


def verify(emu):
    af.wobble_amplitudes(emu)  # installs the lens stubs that wobble_steps needs
    steps = {f: af.wobble_steps(emu, f, 1000) for f in (2.8, 5.6)}  # the firmware's Wobbling step calculation
    assert steps == {2.8: (27, 27, 27), 5.6: (54, 54, 54)}, steps
    print(f"    wobble step at K = 1000: f/2.8 36 -> {steps[2.8][1]}, f/5.6 71 -> {steps[5.6][1]} pulses")
