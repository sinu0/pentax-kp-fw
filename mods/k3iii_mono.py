"""K-3 Mark III Monochrome B&W Profiles & Optical Color Filters into KP's Muted slot (0x40B766A0).

Maps hardware-ISP 14-bit Monochrome film-simulation matrices (identical R/G/B luminance rows
summing to 8192 in Q2.13) onto KP's Muted Custom Image slot (`0x40B766A0`, ColorMatrix slot 8
@ `0x41055fc8`). Completely independent of `custom_image_satobi` (which uses Radiant `0x40B766D6`),
so SATOBI/KF color looks and K-3 III Monochrome profiles can be active simultaneously!

Available presets (via `MODS.INI` `custom_image_mono=...` or `patcher.kphb`):
  - `std`    : K-3 III Mono Standard (Rec.709 panchromatic: 21.3% R, 71.5% G, 7.2% B)
  - `hard`   : K-3 III Mono Hard / Tri-X punch (40% R, 55% G, 5% B — dark skies, crisp contrast)
  - `soft`   : K-3 III Mono Soft / Orthochromatic (12.5% R, 62.5% G, 25% B — smooth portraits)
  - `red`    : Red #25 Optical Filter (75% R, 22.5% G, 2.5% B — dramatic black skies)
  - `orange` : Orange #21 Optical Filter (60% R, 35% G, 5% B — classic street/landscape B&W)
  - `yellow` : Yellow #8 Optical Filter (45% R, 50% G, 5% B — natural sky separation)
"""
import struct

MUTED_MAT_ADDR = 0x40B766A0  # 9 x int16 (18 bytes), ColorMatrix slot 8 (0x41055fc8)
STOCK_MUTED = (6016, 1760, 416, 192, 7296, 704, -32, 1568, 6656)


def _mono_mat(r: int, g: int, b: int) -> tuple[int, ...]:
    assert r + g + b == 8192
    return (r, g, b, r, g, b, r, g, b)


MONO_PROFILES = {
    "std":    _mono_mat(1742, 5859,  591),
    "hard":   _mono_mat(3277, 4506,  409),
    "soft":   _mono_mat(1024, 5120, 2048),
    "red":    _mono_mat(6144, 1843,  205),
    "orange": _mono_mat(4915, 2867,  410),
    "yellow": _mono_mat(3686, 4096,  410),
}

TARGET = "hard"


def apply(fw):
    old = struct.pack("<9h", *STOCK_MUTED)
    new = struct.pack("<9h", *MONO_PROFILES[TARGET])
    fw.patch(MUTED_MAT_ADDR, old, new)


def _eval_muted_isp(emu):
    """Run KP's real ColorMatrix constructor + FUN_40323d84 for Muted (slot 8) and return 9 ISP coeffs."""
    emu.call(0x40A55CA8)
    slot8 = 0x41055FC8
    assert emu.r32(slot8 + 4) == MUTED_MAT_ADDR, hex(emu.r32(slot8 + 4))
    svc = emu.alloc(0x80)
    scratch = emu.alloc(0x20)
    emu.w32(svc + 0x38, scratch)
    emu.write(svc + 0x3C, struct.pack("<HH", 0x100, 2))
    ident = emu.alloc(0x20, struct.pack("<9h", 8192, 0, 0, 0, 8192, 0, 0, 0, 8192))
    sat_tbl = emu.alloc(0x10, struct.pack("<I", ident))
    emu.w32(slot8 + 8, sat_tbl)
    ctx = emu.alloc(0x80)
    emu.w32(ctx + 0x0C, slot8)
    emu.write(ctx + 0x56, b"\x00")
    emu.call(0x40323D84, svc, 0, ctx)
    raw = [emu.r32(svc + 0x0C + i * 4) for i in range(9)]
    return tuple((v - 0x10000) if v & 0x8000 else v for v in raw)


def verify(emu):
    mono_isp = _eval_muted_isp(emu)
    emu.patch(MUTED_MAT_ADDR, struct.pack("<9h", *STOCK_MUTED))
    muted_isp = _eval_muted_isp(emu)
    emu.patch(MUTED_MAT_ADDR, struct.pack("<9h", *MONO_PROFILES[TARGET]))
    assert mono_isp != muted_isp, "Muted ColorMatrixService ISP output did not change"
    # True monochrome ISP output: all 3 output rows produce identical luminance weights (within +-1 LSB row-sum rounding)
    assert all(abs(mono_isp[j] - mono_isp[3 + j]) <= 2 and abs(mono_isp[j] - mono_isp[6 + j]) <= 2 for j in range(3)), (
        f"expected monochrome rows, got {mono_isp}"
    )
    print(f"    ColorMatrixService Muted->K3III Mono ({TARGET}) ISP rows: {mono_isp[0:3]} (stock R-row={muted_isp[0:3]})")
