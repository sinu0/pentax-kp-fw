"""1.3x / 1.7x Crop Mode (backported from Pentax K-3 Mark III) — remaps KP's 4:3 L aspect crop.

Pentax KP's `ImageResolutionTranslator::GetResolution` (`FUN_405074b4`) supplies the in-camera
crop dimensions to `CaptureBayerParameterSettingStill` (`FUN_4054c154`), capture output sizing
(`FUN_403ffc24`), DNG `DefaultCropSize`, and JPEG/file-size calculation (`FUN_408e2a58`).

The two `movweq` instructions at `0x4050756c` (`w = 5312 = 0x14c0`) and `0x40507570`
(`h = 3984 = 0x0f90`) are exclusively executed for `aspect=1 (4:3), size=0 (L)`.
Replacing them gives Pentax KP K-3 III's 3:2 1.7x crop (`3520 x 2352`, 8.3 MP, 16-px aligned;
or 1.3x `4608 x 3072` via `MODS.INI` `crop_43_mode=1.3x`) when selecting 4:3 L, leaving
3:2 (`6016x4000`), 16:9 (`6016x3384`), and 1:1 (`4000x4000`) untouched.
"""
import struct

from emu.armenc import EQ, movw

W_VA = 0x4050756C   # movweq r3, #0x14c0 (5312)
H_VA = 0x40507570   # movweq r1, #0x0f90 (3984)
FN_GET_RES = 0x405074B4

CROP_W, CROP_H = 3520, 2352  # K-3 III 1.7x 3:2 crop (16-px aligned)


def apply(fw):
    fw.patch(W_VA, movw(3, 5312, EQ), movw(3, CROP_W, EQ))
    fw.patch(H_VA, movw(1, 3984, EQ), movw(1, CROP_H, EQ))


def _call_get_res(emu, size_id: int, aspect_id: int) -> tuple[int, int]:
    w_buf = emu.alloc(4)
    h_buf = emu.alloc(4)
    dummy = emu.alloc(16)
    emu.uc.mem_write(w_buf, b"\x00" * 4)
    emu.uc.mem_write(h_buf, b"\x00" * 4)
    emu.call(FN_GET_RES, dummy, size_id, 0, aspect_id, w_buf, h_buf)
    w = struct.unpack("<H", emu.uc.mem_read(w_buf, 2))[0]
    h = struct.unpack("<H", emu.uc.mem_read(h_buf, 2))[0]
    return w, h


def verify(emu):
    w43, h43 = _call_get_res(emu, 0, 1)
    w32, h32 = _call_get_res(emu, 0, 0)
    w11, h11 = _call_get_res(emu, 0, 3)
    assert (w43, h43) == (CROP_W, CROP_H), f"4:3 L expected {(CROP_W, CROP_H)}, got {(w43, h43)}"
    assert (w32, h32) == (6016, 4000), f"3:2 L regressed: {(w32, h32)}"
    assert (w11, h11) == (4000, 4000), f"1:1 L regressed: {(w11, h11)}"
    print(f"    1.7x Crop Mode (FUN_405074b4): 4:3 L={w43}x{h43} (3:2={w32}x{h32}, 1:1={w11}x{h11} intact)")
