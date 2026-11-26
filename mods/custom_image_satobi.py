"""Backport Pentax KF v1.33 / K-3 III Custom Image (SATOBI) into KP's Radiant slot (all lenses).

Extracts the exact Q2.13 (row-sum = 8192) 3x3 RGB ColorMatrix from Pentax KF v1.33
(same Milbeaut M-7M ISP and 24 MP APS-C Sony sensor family; docs/firmware-backport-analysis.md).
All 11 stock KP matrices at 0x40b76622..0x40b766d6 are bit-for-bit identical to KF v1.33.
Patching Radiant's 18-byte matrix at 0x40b766d6 lets you shoot SATOBI (or HARUBENI / KATEN /
KYUSHU / FUYUNO / Gold via patcher.kphb) on any lens in stills, live view, movie, and RAW dev.
"""
import struct

RADIANT_MAT_ADDR = 0x40B766D6  # 9 x int16 (18 bytes), referenced by ColorMatrix slot 5 (0x41055f08)
STOCK_RADIANT = (9622, -1057, -373, -1619, 11017, -1206, -2663, -4563, 15418)

# Exact 3x3 Q2.13 ColorMatrices from Pentax KF v1.33 (0x40a27cf4..0x40a27d5e):
KF_MATRICES = {
    "satobi":   (7198,  1159,  -165,  1119,  6130,   943,   810,  1588,  5794),
    "harubeni": (8969,  1010, -1787,  -735, 10060, -1133, -1238,  2711,  6719),
    "katen":    (9436,  -894,  -350,   154,  9509, -1471,   442,  -821,  8571),
    "kyushu":   (8939, -1642,   895,  1247,  5915,  1030,    57,  2165,  5970),
    "fuyuno":   (5924,  2000,   268,   325,  7046,   821,   401,  2237,  5554),
    "gold":     (7736,   385,    71,  -118,  8011,   299,  -186,   175,  8203),
}

TARGET = "satobi"


def apply(fw):
    old = struct.pack("<9h", *STOCK_RADIANT)
    new = struct.pack("<9h", *KF_MATRICES[TARGET])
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
