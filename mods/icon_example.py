"""Example icon mod: icon 2 (the clock with "OFF") gets yellow letters instead of white.

The PNG is the exported icon (`kpemu.py icon 2 --out mods/assets/icon_0002.png`) with palette
index 0x23 repainted as 0x10. Keep the size and the palette; docs/icons.md has the rules.
"""
from pathlib import Path

from emu.targets import icon
from tools import icons

ICON_ID = 2
PNG = Path(__file__).parent / "assets/icon_0002.png"
ICON_BIN = "A:\\Icon\\Icon.bin"
ICON_BIN_BUFFER = 0x4099C9A4  # size literal of IconDecoder's buffer for the whole file


def apply(fw):
    fw.icon(ICON_ID, PNG)


def verify(emu):
    main, icon_bin = bytes(emu.fw.main), emu.fw.read(ICON_BIN)
    assert len(icon_bin) <= emu.r32(ICON_BIN_BUFFER), "Icon.bin overflows the firmware's buffer"
    decode = icon.native_decoder(emu, icons.read_index(main), icon_bin)  # the firmware's IconDecode
    pixels = icons.png_indices(PNG, main)[2]
    assert decode(ICON_ID)[1] == pixels, f"icon {ICON_ID} does not decode to the PNG's pixels"
    assert 0x10 in pixels and 0x23 not in pixels  # the recolour is really in the PNG
