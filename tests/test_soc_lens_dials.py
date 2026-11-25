"""Lens model (--set lens=kaf) and runtime dial rotation (mode dial, fd, rd, sfd, sd) acceptance test (~35 s wall).

The mode dial is checked on the screen, not on the emulator's own state: without a lens on A the firmware
shows Av for P, Sv, Tv, TAv and AUTO (as the camera does with the aperture ring off A), so the dial is
turned with the KAF lens mounted. The CC answers a dial turn about 300 ms later.
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import frame, keys
from emu.soc.machine import Machine

ICON = (60, 50)  # top-left corner of the status screen: the exposure-mode icon


def icon(m):
    width, _, rgba, _ = frame.render(m.dev["disp"], m.read)
    w, h = ICON
    return b"".join(rgba[4 * width * y:4 * (width * y + w)] for y in range(h))


# 1. KAF digital lens in M: no mode 120 focal-length prompt; the e-dials change the screen
m = Machine(cores=2, board={"lens": "kaf", "dial": "M"})
assert not m.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")
reason = m.run(ms=800)
assert reason.startswith("time:"), reason
modes = [l for l in m.log if "New Mode Id " in l]
assert any(l.endswith("New Mode Id 1") for l in modes) and not any(l.endswith("New Mode Id 120") for l in modes), modes
icon_m = icon(m)
before = frame.render(m.dev["disp"], m.read)[2]
m.dev["cc_keys"].turn("fd", 3)   # shutter speed 1/125 -> 1/180
m.dev["cc_keys"].turn("rd", -3)  # aperture F8.0 -> F5.6
reason = m.run(ms=800)
assert reason.startswith("time:"), reason
assert frame.render(m.dev["disp"], m.read)[2] != before, "e-dial rotation did not update the status screen"

# 2. Mode dial turned at run time, P -> M: the firmware draws the same icon as when it starts in M
m2 = Machine(cores=2, board={"lens": "kaf", "dial": "P"})
assert not m2.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")
keys.run(m2, "wait 500; dial M")
reason = m2.run(ms=450)
assert reason.startswith("time:"), reason
icon_p = icon(m2)
assert icon_p != icon_m, "P and M draw the same icon"
reason = m2.run(ms=1000)
assert reason.startswith("time:"), reason
assert icon(m2) == icon_m, "runtime turn P -> M did not reach the status screen"

# 3. Smart function dial, then the 3rd dial, on a fresh machine without a lens (the KAF one above still
# shows the mode guide, which ignores the smart function dial): each must change the screen. Position 2 = HDR Capture;
# one click turns HDR OFF -> AUTO (the first click used to be lost, see cc_keys.py).
m3 = Machine(cores=2, board={"dial": "Av"})
assert not m3.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")
assert m3.run(ms=500).startswith("time:")


def left(m):
    """The left 480x420 of the screen: the function's value and title. Without a lens "F --" (top right)
    and E000 (bottom bar) blink by themselves."""
    width, _, rgba, _ = frame.render(m.dev["disp"], m.read)
    return b"".join(rgba[4 * width * y:4 * (width * y + 480)] for y in range(420))


def changes(action):
    shown = left(m3)
    action()
    assert m3.run(ms=1000).startswith("time:")  # the function overlay animates for ~800 ms
    return left(m3) != shown


assert not changes(lambda: None), "the screen changes by itself; the checks below would prove nothing"
assert changes(lambda: m3.dev["cc_keys"].set_sfd(2)), "smart function dial did not change the screen"
assert not changes(lambda: None), "the screen changes by itself; the 3rd-dial check would prove nothing"
assert changes(lambda: m3.dev["cc_keys"].turn("sd", 1)), "3rd dial did not change the screen"
print(f"soc lens+dials ok: KAF M-mode e-dials change the screen, runtime dial P -> M, sfd and 3rd dial shown ({m2.dev['disp'].frames} frames)")
