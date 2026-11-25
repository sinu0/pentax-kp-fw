"""Lens model (--set lens=kaf) and runtime dial rotation (mode dial, fd, rd, sfd, sd) acceptance test (~25 s wall).

The mode dial is checked on the screen, not on the emulator's own state: without a lens on A the firmware
shows Av for P, Sv, Tv, TAv and AUTO (as the camera does with the aperture ring off A), so the dial is
turned with the KAF lens mounted. With that lens the CC reacts about 400 ms late (it is busy with
AF-sensor errors, no AF sensor is modelled).
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import frame
from emu.soc.machine import Machine

ICON = (60, 50)  # top-left corner of the status screen: the exposure-mode icon


def icon(m):
    width, _, rgba, _ = frame.render(m.dev["disp"], m.read)
    w, h = ICON
    return b"".join(rgba[4 * width * y:4 * (width * y + w)] for y in range(h))


# 1. KAF digital lens in M: no mode 120 focal-length prompt; the e-dials change the screen
m = Machine(cores=2, board={"lens": "kaf", "dial": "M"})
reason = m.run(ms=900)
assert reason.startswith("time:"), reason
modes = [l for l in m.log if "New Mode Id " in l]
assert any(l.endswith("New Mode Id 1") for l in modes) and not any(l.endswith("New Mode Id 120") for l in modes), modes
icon_m = icon(m)
before = frame.render(m.dev["disp"], m.read)[2]
m.dev["cc_keys"].turn("fd", 3)   # shutter speed 1/125 -> 1/180
m.dev["cc_keys"].turn("rd", -3)  # aperture F8.0 -> F5.6
reason = m.run(ms=400)
assert reason.startswith("time:"), reason
assert frame.render(m.dev["disp"], m.read)[2] != before, "e-dial rotation did not update the status screen"

# 2. Mode dial turned at run time, P -> M: the firmware draws the same icon as when it starts in M
m2 = Machine(cores=2, board={"lens": "kaf", "dial": "P", "keys": "wait 1000; dial M; wait 100; sfd 2; sd +2"})
reason = m2.run(ms=950)
assert reason.startswith("time:"), reason
icon_p = icon(m2)
assert icon_p != icon_m, "P and M draw the same icon"
reason = m2.run(ms=1000)
assert reason.startswith("time:"), reason
assert icon(m2) == icon_m, "runtime turn P -> M did not reach the status screen"
# sfd and sd: only the input side is checked (what the firmware does with them is not traced yet)
assert m2.dev["cc_keys"].sfd_pos == 2
print(f"soc lens+dials ok: KAF M-mode e-dials change the screen, runtime dial P -> M shown ({m2.dev['disp'].frames} frames)")
