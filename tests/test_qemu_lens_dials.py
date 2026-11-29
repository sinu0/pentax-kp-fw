"""Lens model (lens=kaf) and runtime dial rotation (mode dial, fd, rd, sfd, sd) acceptance test on QEMU (~35 s wall),
driven by qom-set on /machine/kp-keys (tests/backend.py; skips without a build).

The mode dial is checked on the screen, not on the emulator's own state: without a lens on A the firmware
shows Av for P, Sv, Tv, TAv and AUTO (as the camera does with the aperture ring off A), so the dial is
turned with the KAF lens mounted. The CC answers a dial turn about 300 ms later.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # -I keeps the script's folder off sys.path

import backend

if not backend.q.QEMU.exists():
    print("skip")
    sys.exit()

BOOT = r"New Mode Id 1$"


def icon(cam):
    """Top-left 60x50 of the status screen: the exposure-mode icon."""
    width, _, rgba = cam.frame()
    return b"".join(rgba[4 * width * y:4 * (width * y + 60)] for y in range(50))


def left(cam):
    """The left 480x420 of the screen: the function's value and title. Without a lens "F --" (top right)
    and E000 (bottom bar) blink by themselves."""
    width, _, rgba = cam.frame()
    return b"".join(rgba[4 * width * y:4 * (width * y + 480)] for y in range(420))


# 1. KAF digital lens in M: no mode 120 focal-length prompt; the e-dials change the screen
with backend.session(lens="kaf", dial="M") as cam:
    cam.run(until=BOOT)
    cam.run(ms=800)
    modes = [l for l in cam.log if "New Mode Id " in l]
    assert any(l.endswith("New Mode Id 1") for l in modes) and not any(l.endswith("New Mode Id 120") for l in modes), modes
    icon_m = icon(cam)
    before = cam.frame()[2]
    cam.turn("fd", 3)   # shutter speed 1/125 -> 1/180
    cam.turn("rd", -3)  # aperture F8.0 -> F5.6
    cam.run(ms=800)
    assert cam.frame()[2] != before, "e-dial rotation did not update the status screen"

# 2. Mode dial turned at run time, P -> M: the firmware draws the same icon as when it starts in M
with backend.session(lens="kaf", dial="P") as cam:
    cam.run(until=BOOT)
    cam.run(ms=500)
    assert icon(cam) != icon_m, "P and M draw the same icon"
    cam.dial("M")
    cam.run(ms=1500)
    assert icon(cam) == icon_m, "runtime turn P -> M did not reach the status screen"

# 3. Smart function dial, then the 3rd dial, on a fresh machine without a lens (the KAF one above still
# shows the mode guide, which ignores the smart function dial): each must change the screen. Position 2 = HDR Capture;
# one click turns HDR OFF -> AUTO (the first click used to be lost, see qemu/hw/misc/kp-keys.c).
with backend.session(dial="Av") as cam:
    cam.run(until=BOOT)
    cam.run(ms=500)

    def changes(action):
        shown = left(cam)
        action()
        cam.run(ms=1000)  # the function overlay animates for ~800 ms
        return left(cam) != shown

    assert not changes(lambda: None), "the screen changes by itself; the checks below would prove nothing"
    assert changes(lambda: cam.sfd(2)), "smart function dial did not change the screen"
    assert not changes(lambda: None), "the screen changes by itself; the 3rd-dial check would prove nothing"
    assert changes(lambda: cam.turn("sd", 1)), "3rd dial did not change the screen"
print(f"lens+dials ok: KAF M-mode e-dials change the screen, runtime dial P -> M, sfd and 3rd dial shown")
