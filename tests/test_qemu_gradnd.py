#!/usr/bin/env python3
"""Grad ND Shooting (`gradnd.kphb`, backported from K-3 III v2.10 / K-1 II v2.40) acceptance test on QEMU.

Pre-seeds two synthetic uncompressed 16-bit Bayer DNG exposures on SD card:
  - C:\\KPHB\\GRADND\\SHOT1.DNG (underexposed sky: uniform 4000)
  - C:\\KPHB\\GRADND\\SHOT2.DNG (bright foreground: uniform 20000)
Launches [Grad ND] from the Launcher menu, adjusts horizon & tilt, triggers the 2-shot
smoothstep blend via OK, verifies OUT.DNG preserves the TIFF/DNG header and smoothly blends
from ~4000 at top (sky) -> ~12000 at horizon -> ~20000 at bottom (foreground), and exits cleanly!
"""
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.dng_sample import make_kp_dng, read_kp_dng  # noqa: E402
from tools import kp_app  # noqa: E402


def make_16bit_dng(w: int, h: int, val: int) -> bytes:
    """Create a valid minimal uncompressed 16-bit single-strip little-endian TIFF/DNG."""
    # Header (8 B) + IFD0 (2 + 6*12 + 4 = 78 B) -> strip starts at offset 96
    strip_off = 96
    strip_bytes = w * h * 2
    entries = [
        (256, 4, 1, w),            # ImageWidth
        (257, 4, 1, h),            # ImageLength
        (258, 3, 1, 16),           # BitsPerSample = 16
        (259, 3, 1, 1),            # Compression = 1 (None)
        (273, 4, 1, strip_off),    # StripOffsets
        (279, 4, 1, strip_bytes),  # StripByteCounts
    ]
    hdr = struct.pack("<2sHI", b"II", 42, 8)
    ifd = struct.pack("<H", len(entries))
    for tag, typ, cnt, v in entries:
        ifd += struct.pack("<HHII", tag, typ, cnt, v)
    ifd += struct.pack("<I", 0)
    pad = b"\x00" * (strip_off - len(hdr) - len(ifd))
    pix = struct.pack(f"<{w * h}H", *([val] * (w * h)))
    return hdr + ifd + pad + pix


def main():
    if not QEMU.exists():
        print("skip")
        return

    w, h = 128, 96
    with tempfile.TemporaryDirectory(prefix="kp-gradnd-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Grad ND]\r\nbin=C:\\KPHB\\APPS\\GRADND.KPHB\r\ndesc=Grad ND\r\n",
            newline="",
        )
        gdir = sd / "KPHB/GRADND"
        gdir.mkdir(parents=True, exist_ok=True)
        (gdir / "SHOT1.DNG").write_bytes(make_16bit_dng(w, h, 4000))
        (gdir / "SHOT2.DNG").write_bytes(make_16bit_dng(w, h, 20000))

        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms(), turbo=True)

            q.hold("green")
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000), q.text()[-1500:]
            q.hold("green", False)
            q.hold("info", False)
            q.run(400)

            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[GRADND\] open", 5000, at), q.text()[-1500:]
            q.run(300)

            # Run 2-shot DNG Grad ND blend (default horizon=50%, Medium 25%, tilt=0)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[GRADND\] blend done fmt=DNG 128x96 horiz=50 trans=25 tilt=0 rev=0", 8000, at), q.text()[-1500:]
            q.run(300)

            # The KP's own format (lossless JPEG): the last two shots of the newest DCIM folder, GRADND gone
            plain = (gdir / "OUT.DNG").read_bytes()
            shutil.rmtree(gdir)                          # as on a card that never had it
            for folder, no, val in (("100_1201", 9, 1), ("101_1223", 7, 500), ("101_1223", 8, 4000), ("101_1223", 12, 12000)):
                (sd / "DCIM" / folder).mkdir(parents=True, exist_ok=True)
                (sd / f"DCIM/{folder}/IMGP{no:04d}.DNG").write_bytes(make_kp_dng([[val + (x & 1) + 384 * (no == 12) for x in range(w)]] * h,
                                                                                        black=512 if no == 12 else 128))
            (sd / "DCIM/101_1223/IMGP0013.JPG").write_bytes(b"no DNG")
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[GRADND\] the last two shots, up to C:\\DCIM\\101_1223\\IMGP0012\.DNG", 8000, at), q.text()[-1500:]
            assert q.wait(r"\[GRADND\] blend done fmt=DNG 128x96", 8000, at), q.text()[-1500:]
            q.run(300)
            packed = (gdir / "OUT.DNG").read_bytes()

            # Exit cleanly back to launcher
            at = len(q.log)
            q.press("erase", 150)
            assert q.wait(r"\[GRADND\] close", 5000, at), q.text()[-1500:]
            assert q.wait(r"\[MENU\] back from Grad ND rc=0", 5000, at), q.text()[-1500:]

            # Power switch off inside the app: it closes, so the paused camera can run and turn off
            q.run(400)
            at = len(q.log)
            q.press("ok", 150)
            assert q.wait(r"\[GRADND\] open", 5000, at), q.text()[-1500:]
            q.run(400)
            q.hold("main", False)
            assert q.wait(r"\[GRADND\] close", 5000, at), q.text()[-1500:]

        raw = plain
        assert raw[:4] == b"II*\x00" and len(raw) == 96 + w * h * 2
        pix = struct.unpack_from(f"<{w * h}H", raw, 96)
        top_v = pix[5 * w + 64]
        mid_v = pix[(h // 2) * w + 64]
        bot_v = pix[(h - 6) * w + 64]
        assert top_v == 4000, f"sky pixel {top_v} != 4000"
        assert 11500 <= mid_v <= 12500, f"horizon mid pixel {mid_v} not ~12000"
        assert bot_v == 20000, f"foreground pixel {bot_v} != 20000"
        print(f"  ok  16-bit DNG Grad ND verified: top(sky)={top_v}, mid(horizon)={mid_v}, bot(ground)={bot_v}")

        rows = read_kp_dng(packed, b"\xff\xd8\xff\xe0")   # and a new preview
        assert rows[5][64:66] == [4000, 4001] and rows[h - 6][64:66] == [12000, 12001] and abs(rows[h // 2][64] - 8000) < 300, rows[h // 2][64]
        print(f"  ok  KP's own DNG (packed, from DCIM): top={rows[5][64]}, mid={rows[h // 2][64]}, bot={rows[h - 6][64]}")

    print("qemu gradnd ok: 16-bit Bayer DNG blended smoothly across horizon, header preserved, clean exit")


if __name__ == "__main__":
    main()
