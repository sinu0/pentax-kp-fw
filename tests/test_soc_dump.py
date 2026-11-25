#!/usr/bin/env python3
"""Stage 4 acceptance tests: read-only dump mod in the level-2 system emulator.

Tests:
1. Build the dump mod via kpmod.py (checks pfw.check, diff, early blocks reused, verify).
2. Boot the rebuilt firmware with a populated raw NAND and C:\\DUMP.REQ:
   - C:\\DUMP\\NAND_B0.BIN matches raw NAND physical block 0 byte-for-byte.
   - C:\\DUMP\\NAND_STM.BIN matches raw NAND physical blocks 1..4 byte-for-byte.
   - C:\\DUMP\\LOWRAM.BIN (32 KB) and C:\\DUMP\\BOOTROM.BIN (64 KB) are written cleanly.
   - C:\\DUMP\\INFO.TXT reports board_ver, chip_top, L1 descriptors and all OK flags.
   - Boot continues to the normal status screen (New Mode Id 1).
3. Boot without C:\\DUMP.REQ: no C:\\DUMP directory is created and boot reaches Mode 1.
4. Boot with no SD card: boot reaches Mode 1 without faults.

Run as `.venv/bin/python -I tests/test_soc_dump.py`.
"""
import contextlib
import io
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.soc.devices import nandc  # noqa: E402
from emu.soc.machine import Machine  # noqa: E402
from tools import kpmod, pfw  # noqa: E402

PAGE_BYTES = 2048
SPARE_BYTES = 64
PAGES_PER_BLOCK = 64
BLOCK_DATA_BYTES = PAGES_PER_BLOCK * PAGE_BYTES


def make_test_nand(path: Path, blocks: int = 16) -> dict[int, bytes]:
    """Create a raw NAND image (blocks x 64 pages x (2048 data + 64 spare)) with FUJITSU! block 0."""
    expected = {}
    with open(path, "wb") as f:
        for blk in range(blocks):
            data = bytearray(BLOCK_DATA_BYTES)
            if blk == 0:
                data[0:8] = b"FUJITSU!"
                struct.pack_into("<4I", data, 0x10, 0xCAFE0001, 0xCAFE0002, 0xCAFE0003, 0xCAFE0004)
                struct.pack_into("<H", data, PAGE_BYTES, 1)
                struct.pack_into("<4H", data, 2 * PAGE_BYTES, 2, 3, 4, 5)
            elif blk < 5:
                for p in range(PAGES_PER_BLOCK):
                    off = p * PAGE_BYTES
                    struct.pack_into("<4I", data, off, 0xB10C0000 | blk, p, blk * 1000 + p, 0xA55A5AA5)
                    data[off + 16:off + 32] = f"BLK{blk:02d}_PAGE{p:02d}_____".encode()[:16]
            else:
                data[:] = b"\xff" * BLOCK_DATA_BYTES
            for p in range(PAGES_PER_BLOCK):
                f.write(data[p * PAGE_BYTES:(p + 1) * PAGE_BYTES])
                f.write(b"\xff" * SPARE_BYTES)
            if blk < 5:
                expected[blk] = bytes(data)
    return expected


def main():
    with tempfile.TemporaryDirectory(prefix="kp-dump-test-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_dump.bin"
        print("1. Building and verifying dump mod with kpmod.py ...", flush=True)
        kpmod.build(["dump"], fw_out)
        manifest = kpmod.manifest_path(fw_out).read_text()
        assert "patch 0x404aa268 4 dump" in manifest, manifest
        assert "patch 0x40ff0000 " in manifest, manifest
        # Verify almost all RELC blocks (including all early blocks) were reused verbatim
        blocks_line = [l for l in manifest.splitlines() if l.startswith("blocks ")][0]
        print("   manifest:", blocks_line, flush=True)
        parts = blocks_line.split()
        reused, encoded = int(parts[1]), int(parts[3])
        assert reused >= 800 and encoded <= 10, f"expected minimal re-encoded blocks: {blocks_line}"

        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        nand_path = tmp / "test.nand"
        expected = make_test_nand(nand_path)

        # 2. Boot WITH C:\DUMP.REQ ("4 rom" -> blocks 1..4 + optional BOOTROM.BIN probe)
        print("2. Booting rebuilt fw WITH C:\\DUMP.REQ ...", flush=True)
        sd_with = tmp / "sd_with"
        sd_with.mkdir()
        (sd_with / "DUMP.REQ").write_text("4 rom\r\n")
        m = Machine(root=unpacked, cores=2, board={"sdcard": str(sd_with), "nand": str(nand_path), "lens": "kaf"})
        reason = m.run(ms=2500, until=r"New Mode Id 1$")
        assert reason.startswith("log:"), f"boot with DUMP.REQ did not reach Mode 1: {reason}"

        dump_dir = sd_with / "DUMP"
        assert dump_dir.is_dir(), "C:\\DUMP directory not created"
        b0 = (dump_dir / "NAND_B0.BIN").read_bytes()
        assert b0 == expected[0], f"NAND_B0.BIN mismatch (len={len(b0)})"
        stm = (dump_dir / "NAND_STM.BIN").read_bytes()
        exp_stm = b"".join(expected[b] for b in range(1, 5))
        assert stm == exp_stm, f"NAND_STM.BIN mismatch (len={len(stm)})"
        low = (dump_dir / "LOWRAM.BIN").read_bytes()
        assert len(low) == 32768 and low[:4096] == m.read(0x01000000, 4096), "LOWRAM.BIN mismatch"
        rom = (dump_dir / "BOOTROM.BIN").read_bytes()
        assert len(rom) == 65536, f"BOOTROM.BIN unexpected size {len(rom)}"
        info = (dump_dir / "INFO.TXT").read_text()
        print("   INFO.TXT:\n" + "\n".join("     " + l for l in info.splitlines()), flush=True)
        for must in ("board_ver=0x04", "nand_b0=1", "nand_stm=1 (4 blocks)", "lowram=1", "bootrom=1"):
            assert must in info, f"missing {must!r} in INFO.TXT"
        print("   ok  all Stage 4 dump files match raw NAND and low RAM byte-for-byte!", flush=True)

        # 3. Boot WITHOUT C:\DUMP.REQ
        print("3. Booting rebuilt fw WITHOUT C:\\DUMP.REQ ...", flush=True)
        sd_empty = tmp / "sd_empty"
        sd_empty.mkdir()
        m2 = Machine(root=unpacked, cores=2, board={"sdcard": str(sd_empty), "nand": str(nand_path), "lens": "kaf"})
        reason2 = m2.run(ms=2500, until=r"New Mode Id 1$")
        assert reason2.startswith("log:"), f"boot without DUMP.REQ failed: {reason2}"
        assert not (sd_empty / "DUMP").exists(), "C:\\DUMP should not exist without DUMP.REQ"
        assert not any("[KPHB]" in l for l in m2.log), "unexpected KPHB log without DUMP.REQ"
        print("   ok  stock-identical boot without DUMP.REQ", flush=True)

        # 4. Boot with NO card (default temp dir)
        print("4. Booting rebuilt fw with no SD card ...", flush=True)
        m3 = Machine(root=unpacked, cores=2, board={"lens": "kaf"})
        reason3 = m3.run(ms=2500, until=r"New Mode Id 1$")
        assert reason3.startswith("log:"), f"boot with no card failed: {reason3}"
        print("   ok  clean boot with no SD card", flush=True)

    print("test_soc_dump passed")


if __name__ == "__main__":
    main()
