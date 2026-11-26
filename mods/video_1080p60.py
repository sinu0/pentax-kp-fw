"""1080p50 / 1080p60 Progressive Video Unlock (disable forced 1080i interlace).

In stock Pentax KP fw 1.31, `MovieService::IsInterlace(this, size, fpsEnum)` (`0x408E71A4`)
returns `1` for `size == 1 (1920x1080)` when `fpsEnum` is `3` (50 fps) or `4` (60 fps),
forcing `1080i50` / `1080i60` across `SetupMovieMain`, GOP budget, and H.264 encoder setup
(docs/bitrate.md).

Patching `0x408E71D0` (`mov r0, #1` -> `mov r0, #0`) forces progressive mode (`0`) for all
framerates, unlocking progressive 1080p50/60 signaling in `MovieService`.
"""
import struct

ADDR_RET1 = 0x408E71D0  # mov r0, #1 -> mov r0, #0
OLD_INSN = struct.pack("<I", 0xE3A00001)
NEW_INSN = struct.pack("<I", 0xE3A00000)
FN_IS_INTERLACE = 0x408E71A4


def apply(fw):
    fw.patch(ADDR_RET1, OLD_INSN, NEW_INSN)


def verify(emu):
    # Patched: 1080@50 (fpsEnum=3) and 1080@60 (fpsEnum=4) both return 0 (progressive)
    p50 = emu.call(FN_IS_INTERLACE, 0, 1, 3)
    p60 = emu.call(FN_IS_INTERLACE, 0, 1, 4)
    p30 = emu.call(FN_IS_INTERLACE, 0, 1, 2)
    assert (p30, p50, p60) == (0, 0, 0), f"expected progressive (0,0,0), got {(p30, p50, p60)}"
    # Sanity check against stock instruction
    emu.patch(ADDR_RET1, OLD_INSN)
    s50 = emu.call(FN_IS_INTERLACE, 0, 1, 3)
    s60 = emu.call(FN_IS_INTERLACE, 0, 1, 4)
    assert (s50, s60) == (1, 1), f"stock expected (1,1), got {(s50, s60)}"
    emu.patch(ADDR_RET1, NEW_INSN)
    print(f"    MovieService::IsInterlace(1080@50/60): stock=({s50},{s60}) -> patched=({p50},{p60}) [progressive]")
