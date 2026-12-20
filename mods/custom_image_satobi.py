"""Pentax KF v1.33 Custom Image (SATOBI) in KP's Radiant slot (all lenses), read from your own KF firmware.

The six KF looks are 3x3 Q2.13 (row sum 8192) colour matrices in the KF 1.33 main image; KP's Radiant matrix sits at
0x40b766d6 in the same format. No KF data is kept here: set KP_KF_MAIN to the decompressed KF 1.33 main image (loaded
at 0x40000000; kp2 tools/kpfw.py decompress) and the matrix is read from it. Without it apply() stops.
"""
import os
import struct
from pathlib import Path

RADIANT_MAT_ADDR = 0x40B766D6  # 9 x int16 (18 bytes), referenced by ColorMatrix slot 5 (0x41055f08)
STOCK_RADIANT = (9622, -1057, -373, -1619, 11017, -1206, -2663, -4563, 15418)
KF_RAM = 0x40000000
# where each look's matrix is in the KF 1.33 main image (as kp2 tools/kpsets.py KF_LOOKS)
KF_ADDR = {"satobi": 0x40A27CF4, "harubeni": 0x40A27D06, "katen": 0x40A27D18, "kyushu": 0x40A27D2A,
           "fuyuno": 0x40A27D3C, "gold": 0x40A27D4E}


def kf_matrix(name):
    path = os.environ.get("KP_KF_MAIN")
    if not path:
        raise ValueError("custom_image_satobi: set KP_KF_MAIN to your decompressed KF 1.33 main image")
    main = Path(path).read_bytes()
    try:
        m = struct.unpack_from("<9h", main, KF_ADDR[name] - KF_RAM)
    except struct.error as e:
        raise ValueError(f"custom_image_satobi: {path} is too short for a KF 1.33 main image") from e
    if any(sum(m[3 * r:3 * r + 3]) != 8192 for r in range(3)):
        raise ValueError(f"custom_image_satobi: no KF 1.33 matrix at 0x{KF_ADDR[name]:08x} in {path}")
    return m


TARGET = "satobi"


def apply(fw):
    old = struct.pack("<9h", *STOCK_RADIANT)
    new = struct.pack("<9h", *kf_matrix(TARGET))
    fw.patch(RADIANT_MAT_ADDR, old, new)


def _eval_radiant_isp(emu):
    """Run KP's real ColorMatrix constructor + FUN_40323d84 for Radiant (slot 5) and return 9 ISP coeffs."""
    emu.call(0x40A55CA8)  # constructs ColorMatrix slots 0..10 at 0x41055dc8.. (slot 5 = 0x41055f08)
    slot5 = 0x41055F08
    assert emu.r32(slot5 + 4) == RADIANT_MAT_ADDR, hex(emu.r32(slot5 + 4))
    # Build minimal ColorMatrixService (param_1) and tuning context (param_3)
    svc = emu.alloc(0x80)
    scratch = emu.alloc(0x20)
    emu.w32(svc + 0x38, scratch)
    emu.write(svc + 0x3C, struct.pack("<HH", 0x100, 2))  # gain=1.0, neutral scale=0x80
    # Provide an identity saturation-step table at puVar8[2] so FUN_40323cfc multiplies by identity
    ident = emu.alloc(0x20, struct.pack("<9h", 8192, 0, 0, 0, 8192, 0, 0, 0, 8192))
    sat_tbl = emu.alloc(0x10, struct.pack("<I", ident))
    emu.w32(slot5 + 8, sat_tbl)
    ctx = emu.alloc(0x80)
    emu.w32(ctx + 0x0C, slot5)
    emu.write(ctx + 0x56, b"\x00")
    emu.call(0x40323D84, svc, 0, ctx)
    # Signed 12-bit ISP matrix registers stored as u32 at svc+0x0c..svc+0x2c
    raw = [emu.r32(svc + 0x0C + i * 4) for i in range(9)]
    return tuple((v - 0x10000) if v & 0x8000 else v for v in raw)


def verify(emu):
    satobi_isp = _eval_radiant_isp(emu)
    emu.patch(RADIANT_MAT_ADDR, struct.pack("<9h", *STOCK_RADIANT))
    radiant_isp = _eval_radiant_isp(emu)
    assert satobi_isp != radiant_isp, "ColorMatrixService output did not change"
    # Verify SATOBI is visibly less saturated (lower diagonal R/G/B weights) than Radiant
    assert satobi_isp[0] < radiant_isp[0] and satobi_isp[8] < radiant_isp[8], (satobi_isp, radiant_isp)
    print(f"    ColorMatrixService Radiant ISP coeffs: stock={radiant_isp[:3]}.. -> {TARGET}={satobi_isp[:3]}..")
