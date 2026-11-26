"""Astrotracer Type 2 (half-speed starscapes): scale Earth rotation rate omega in Orbit_calc by 50 %.

Backported from Pentax K-3 Mark III / K-1 Mark II v2.40+ / KF v1.33 (docs/firmware-backport-analysis.md).
KP's CC AstroTracer (`FUN_400cf5b0` -> `FUN_400d04fc` Orbit_calc) advances the celestial tracking angle
by `theta = t_sec * omega`, where `omega` is the float32 literal at 0x400d07d0 (7.27220468e-5 rad/s =
2*pi/86400). Halving `omega` to 3.63610234e-5 rad/s (0x3818825a) produces exact half-speed starscape
tracking (Astrotracer Type 2), keeping both foreground landscapes and stars sharp on longer exposures.
"""
import struct

from unicorn.arm_const import UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP

OMEGA_ADDR = 0x400D07D0  # float32 literal used by Orbit_calc (FUN_400d04fc)
OMEGA_STOCK = 0x3898825A  # 7.27220468e-5 rad/s (Type 1: 100%)
OMEGA_TYPE2 = 0x3818825A  # 3.63610234e-5 rad/s (Type 2: 50%, exact exponent - 1)


def apply(fw):
    fw.patch(OMEGA_ADDR, struct.pack("<I", OMEGA_STOCK), struct.pack("<I", OMEGA_TYPE2))


def _run_orbit(emu, t_sec: int):
    """Run real Orbit_calc (FUN_400d04fc) with deterministic sky angles and 50 mm focal length."""
    def fake_angles(e):
        # FUN_400cfca0(ctx, &r1=az, &r2=alt, &r3=lat_cos, [sp]=lat_sin, [sp+4]=t_sec)
        e.w32(e.uc.reg_read(UC_ARM_REG_R1), struct.unpack("<I", struct.pack("<f", 0.5))[0])
        e.w32(e.uc.reg_read(UC_ARM_REG_R2), struct.unpack("<I", struct.pack("<f", 0.7))[0])
        e.w32(e.uc.reg_read(UC_ARM_REG_R3), struct.unpack("<I", struct.pack("<f", 0.8))[0])
        sp = e.uc.reg_read(UC_ARM_REG_SP)
        e.w32(e.r32(sp), struct.unpack("<I", struct.pack("<f", 0.6))[0])
        return 0

    emu.stub(0x400CFCA0, fn=fake_angles)      # GPS/compass -> celestial angles
    emu.stub(0x400C10A0, ret=50 * 8)          # focal length (scaled by 2^-3 in Orbit_calc -> 50.0 mm)
    emu.stub(0x400CF678, ret=0)               # debug trace logger
    ctx = emu.alloc(0x40)
    out = emu.alloc(0x10)
    emu.call(0x400D04FC, ctx, out, t_sec)
    return struct.unpack("<3h", emu.read(out, 6))


def verify(emu):
    # Measure patched (Type 2: 50%) at t=60s vs t=120s:
    # Because theta(t) = omega * t, Type 2 at t=120s must match Type 1 at t=60s!
    t2_60 = _run_orbit(emu, 60)
    t2_120 = _run_orbit(emu, 120)
    # Restore stock omega temporarily inside this scratch Emu to compare directly against Type 1
    emu.patch(OMEGA_ADDR, struct.pack("<I", OMEGA_STOCK))
    t1_60 = _run_orbit(emu, 60)
    assert t2_120 == t1_60, f"Type 2 @120s {t2_120} != Type 1 @60s {t1_60}"
    assert any(abs(a) > 10 for a in t1_60), f"degenerate orbit output: {t1_60}"
    assert t2_60 != t1_60, f"Type 2 @60s {t2_60} should differ from Type 1 @60s {t1_60}"
    print(f"    Orbit_calc SR shifts (x,y,roll): Type1@60s={t1_60}, Type2@60s={t2_60}, Type2@120s={t2_120}")
