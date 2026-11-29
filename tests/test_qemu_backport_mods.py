#!/usr/bin/env python3
"""Backported runtime mods acceptance test on QEMU (`patcher.kphb` + `C:\\KPHB\\MODS.INI`).

Verifies all new independent backport runtime mods applied in RAM at boot:
  - astrotracer_speed_pct=50  (Astrotracer Type 2 half-speed starscapes)
  - custom_image_radiant=satobi (Pentax KF v1.33 3x3 ColorMatrix into Radiant slot)
  - afc_sensitivity=5         (K-3 III 5-level AF.C Focus Sensitivity)
"""
import contextlib
import io
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.armenc import EQ, movw  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kpmod, pfw  # noqa: E402

PATCHER_KPHB = ROOT / "mods/assets/kphb/patcher.kphb"


def qmp_read_u32(q: Session, addr: int) -> int:
    out = q.qmp.hmp(f"xp /1wx 0x{addr:08x}")
    m = re.search(r":\s*0x([0-9a-fA-F]+)", out)
    assert m, f"cannot parse HMP xp output for 0x{addr:08x}: {out!r}"
    return int(m.group(1), 16)


def main():
    if not QEMU.exists():
        print("skip")
        return

    with tempfile.TemporaryDirectory(prefix="kp-backport-mods-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_dump_only.bin"
        kpmod.build(["dump"], fw_out)
        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        sd = tmp / "sd"
        (sd / "KPHB").mkdir(parents=True)
        shutil.copy2(PATCHER_KPHB, sd / "KPHB/AUTOEXEC.BIN")
        (sd / "KPHB/MODS.INI").write_text(
            "# Backport runtime mods test\r\n"
            "astrotracer_speed_pct=50\r\n"
            "custom_image_radiant=satobi\r\n"
            "afc_sensitivity=5\r\n"
            "lv_af_speed=9000\r\n"
            "focus_limit_pulses=3000\r\n"
            "crop_43_mode=1.7x\r\n"
            "custom_image_mono=hard\r\n"
            "movie_progressive=1\r\n"
        )

        # 1 (astro) + 9 (satobi) + 5 (afc_sensitivity) + 1 (lv_af_speed) + 2 (focus_limiter) + 2 (crop) + 9 (mono) = 29 patches; movie_progressive=1 (retired) is logged and ignored
        with Session(sdcard=sd, root=unpacked, lens="kaf") as q:
            assert q.wait(r"\[PATCHER\] done: ok=29 err=0", 10_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(200)

            # 1. Astrotracer Type 2 omega = 0x3818825a (3.63610234e-5 rad/s)
            assert qmp_read_u32(q, 0x400D07D0) == 0x3818825A
            # 2. Custom Image SATOBI matrix at 0x40b766d6 (first two i16: 7198, 1159 -> 0x40b766d4 high16 + 0x40b766d8 low16)
            w_d4 = qmp_read_u32(q, 0x40B766D4)
            w_d8 = qmp_read_u32(q, 0x40B766D8)
            assert (w_d4 >> 16) == 7198, hex(w_d4)
            assert (w_d8 & 0xFFFF) == 1159, hex(w_d8)
            # 3. AF.C Sensitivity Level 5
            assert qmp_read_u32(q, 0x400850FC) == struct.unpack("<I", movw(1, 200, EQ))[0]
            assert qmp_read_u32(q, 0x40085108) == struct.unpack("<I", movw(1, 400, EQ))[0]
            assert qmp_read_u32(q, 0x40085114) == struct.unpack("<I", movw(1, 600, EQ))[0]
            assert qmp_read_u32(q, 0x40085404) == 0xE2835009
            assert qmp_read_u32(q, 0x40055824) == 0xE3A03009
            # 4. Still LV screw-drive AF speed cap 9000 pulses/s
            assert qmp_read_u32(q, 0x405CA6E8) == struct.unpack("<I", movw(6, 9000, EQ))[0]
            # 5. Universal Contrast-AF Focus Limiter 3000 pulses
            assert qmp_read_u32(q, 0x405C7ED0) == struct.unpack("<I", movw(0, 3000, 1))[0]
            assert qmp_read_u32(q, 0x405C7ED4) == struct.unpack("<I", movw(0, 3000, EQ))[0]
            # 6. 1.7x Crop Mode (3520x2352 on 4:3 L)
            assert qmp_read_u32(q, 0x4050756C) == struct.unpack("<I", movw(3, 3520, EQ))[0]
            assert qmp_read_u32(q, 0x40507570) == struct.unpack("<I", movw(1, 2352, EQ))[0]
            # 7. K-3 III Monochrome Hard (3277, 4506, 409) in Muted slot (0x40B766A0)
            w_a0 = qmp_read_u32(q, 0x40B766A0)
            assert (w_a0 & 0xFFFF) == 3277 and (w_a0 >> 16) == 4506, hex(w_a0)
            # 8. movie_progressive is retired: an old card line leaves IsInterlace stock (mov r0, #1)
            assert qmp_read_u32(q, 0x408E71D0) == 0xE3A00001

        log_txt = (sd / "KPHB/PATCHER.LOG").read_text()
        assert "TOTAL ok=29 err=0" in log_txt and "movie_progressive: retired" in log_txt, log_txt

    print("qemu backport mods ok: 7 runtime backport mods (29 RAM patches), movie_progressive retired verified in RAM")


if __name__ == "__main__":
    main()
