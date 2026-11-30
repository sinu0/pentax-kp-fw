#!/usr/bin/env python3
"""Unit / round-trip test for tools/analyze_dump.py (Stage 5 dump analyzer & recovery card builder).

Run as `.venv/bin/python -I tests/test_analyze_dump.py`.
"""
import hashlib
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools import pfw  # noqa: E402


def main():
    fw_path = ROOT / "download/fwdc232b.bin"
    assert fw_path.exists(), f"missing {fw_path}"
    fw_bytes = fw_path.read_bytes()
    files = pfw.sdwriter_files(fw_bytes)

    with tempfile.TemporaryDirectory(prefix="kp-analyze-dump-") as td:
        tmp = Path(td)
        dump = tmp / "DUMP"
        dump.mkdir()

        # Build a realistic NAND_B0.BIN (128 KiB) with FUJITSU! page 0 + page 1 SRAM LUT + page 2 SDRAM LUT
        b0 = bytearray(b"\xff" * (64 * 2048))
        p0 = bytearray(2048)
        p0[0:8] = b"FUJITSU!"
        sdram_vals = [int(l, 0) for l in files["SDRAM.PAR"].decode().splitlines()[:36]]
        nand_lines = files["NAND.PAR"].decode().splitlines()[:33]
        nand_lo = [int(l, 0) for l in nand_lines[:12]]
        nand_hi = [int(l, 0) for l in nand_lines[12:28]]
        struct.pack_into("<12I", p0, 0x008, *nand_lo)
        struct.pack_into("<36I", p0, 0x038, *sdram_vals)
        struct.pack_into("<16I", p0, 0x0D8, *nand_hi)
        b0[0:2048] = p0
        struct.pack_into("<H", b0, 2048, 1)  # page 1 SRAM LUT = [1]
        for i in range(128):
            struct.pack_into("<H", b0, 4096 + i * 2, 2 + i)  # page 2 SDRAM LUT = [2..129]
        (dump / "NAND_B0.BIN").write_bytes(bytes(b0))

        data_bin = files["DATA.BIN"]
        sram_part = data_bin[pfw.STREAM_SLOT:]
        sdram_part = data_bin[:pfw.STREAM_SLOT]
        (dump / "NAND_STM.BIN").write_bytes(sram_part + sdram_part)
        (dump / "INFO.TXT").write_text("board_ver=0x0f\nchip_mode=0x00000000\n")

        # 1. Must REFUSE building recovery card from 0xdead00NN placeholder PAR words without --allow-placeholder
        rec_fail = tmp / "REC_FAIL"
        r_fail = subprocess.run(
            [sys.executable, "-I", str(ROOT / "tools/analyze_dump.py"), str(dump),
             "--build-recovery", str(rec_fail)],
            capture_output=True, text=True,
        )
        assert r_fail.returncode != 0 and "placeholder" in (r_fail.stderr + r_fail.stdout).lower(), r_fail.stderr
        assert not rec_fail.exists()

        # 2. With --allow-placeholder, must produce exact DATA.BIN, SDRAM.PAR <= 512 B, NAND.PAR, SHA256SUMS.txt
        rec_ok = tmp / "REC_OK"
        r_ok = subprocess.run(
            [sys.executable, "-I", str(ROOT / "tools/analyze_dump.py"), str(dump),
             "--build-recovery", str(rec_ok), "--allow-placeholder"],
            capture_output=True, text=True, check=True,
        )
        assert "100% byte-identical" in r_ok.stdout, r_ok.stdout
        assert "RELC decode OK" in r_ok.stdout, r_ok.stdout
        assert (rec_ok / "DATA.BIN").read_bytes() == data_bin
        assert len((rec_ok / "SDRAM.PAR").read_bytes()) <= 512
        assert (rec_ok / "SHA256SUMS.txt").exists()
        # Check recorded sha256 matches DATA.BIN
        want_sha = hashlib.sha256(data_bin).hexdigest()
        assert want_sha in (rec_ok / "SHA256SUMS.txt").read_text()
        # the host check the SD Writer lacks: good card, one flipped byte, a stream from another update file
        assert pfw.verify_card(rec_ok, fw_bytes) == [], pfw.verify_card(rec_ok, fw_bytes)
        assert subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS.txt"], cwd=rec_ok).returncode == 0
        d = bytearray(data_bin); d[0x1000] ^= 0xFF
        (rec_ok / "DATA.BIN").write_bytes(d)
        assert pfw.verify_card(rec_ok) == ["DATA.BIN: sha256 differs"], pfw.verify_card(rec_ok)
        pfw.write_card(rec_ok, {"DATA.BIN": bytes(d), "SDRAM.PAR": b"", "NAND.PAR": b""})
        assert pfw.verify_card(rec_ok, fw_bytes) == ["DATA.BIN: sdram code is not the boot stream of the update file"]
        r_v = subprocess.run([sys.executable, "-I", str(ROOT / "tools/pfw.py"), "verify", str(rec_ok), str(fw_path)],
                             capture_output=True, text=True)
        assert r_v.returncode == 1 and "boot stream" in r_v.stdout, r_v.stdout

        # 3. With non-placeholder PAR words, must succeed WITHOUT --allow-placeholder
        real_sdram = [0x1000 + i for i in range(36)]
        real_nand_lo = [0, 0x40000000, 0x400, 0, 0x40000000, 0x400, 0, 0, 0, 0, 0, 0]
        real_nand_hi = [0x004410E0, 9, 5, 5, 1, 3, 0x143F, 0x3F, 0x1432, 0x3F, 0, 0, 1, 8, 0, 0]
        struct.pack_into("<12I", p0, 0x008, *real_nand_lo)
        struct.pack_into("<36I", p0, 0x038, *real_sdram)
        struct.pack_into("<16I", p0, 0x0D8, *real_nand_hi)
        b0[0:2048] = p0
        (dump / "NAND_B0.BIN").write_bytes(bytes(b0))
        rec_real = tmp / "REC_REAL"
        subprocess.run(
            [sys.executable, "-I", str(ROOT / "tools/analyze_dump.py"), str(dump),
             "--build-recovery", str(rec_real)],
            capture_output=True, text=True, check=True,
        )
        assert (rec_real / "DATA.BIN").read_bytes() == data_bin
        assert b"PLACEHOLDER" not in (rec_real / "SDRAM.PAR").read_bytes()
        assert b"P92\r\n" in (rec_real / "NAND.PAR").read_bytes()

        # 4. The camera's user-updater layout as the firmware's raw read returns it (docs/recovery-plan.md "The real
        # block 0"): page 1 LUT = stream chunks 0x3c..0x3f, last-sector bytes from 0x7e8 two later, 2 non-data bytes,
        # up to 4 bogus bit flips. The stream must still count as stock, and the sram code must come from the file.
        stream = sdram_part
        struct.pack_into("<4H", b0, 2048, 61, 62, 63, 64)
        for i in range(128):
            struct.pack_into("<H", b0, 4096 + i * 2, 1 + i)
        (dump / "NAND_B0.BIN").write_bytes(bytes(b0))
        raw = bytearray()
        for pg in range(len(stream) // 2048):
            page = stream[pg * 2048:(pg + 1) * 2048]
            raw += page[:0x7E8] + page[0x7EA:] + b"\0\0"
        for bit in range(4):
            raw[5 * 2048 + 0x642 + bit] ^= 1 << bit
        (dump / "NAND_STM.BIN").write_bytes(bytes(raw))
        rec_upd = tmp / "REC_UPD"
        r_upd = subprocess.run([sys.executable, "-I", str(ROOT / "tools/analyze_dump.py"), str(dump), "--build-recovery", str(rec_upd)],
                               capture_output=True, text=True, check=True)
        assert "0 page(s) beyond the raw read artefacts" in r_upd.stdout, r_upd.stdout
        assert (rec_upd / "DATA.BIN").read_bytes() == stream + stream[60 * 0x20000:64 * 0x20000]
        raw[7 * 2048 + 0x10] ^= 1  # a flip outside the last sector is a real difference
        (dump / "NAND_STM.BIN").write_bytes(bytes(raw))
        r_bad = subprocess.run([sys.executable, "-I", str(ROOT / "tools/analyze_dump.py"), str(dump)], capture_output=True, text=True, check=True)
        assert "1 page(s) beyond the raw read artefacts (first: [7])" in r_bad.stdout, r_bad.stdout

    print("ok: tools/analyze_dump.py verified (placeholder refusal + round-trip recovery build)")


if __name__ == "__main__":
    main()
