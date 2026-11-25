#!/usr/bin/env python3
"""Stage 5 dump analyzer and real SD-Writer recovery-card builder.

Reads a Stage 4 dump directory (`C:\\DUMP\\` produced by `mods/dump.py`:
`NAND_B0.BIN`, `NAND_STM.BIN`, `LOWRAM.BIN`, `BOOTROM.BIN`, `INFO.TXT`) and:
  1. Parses NAND block 0 page 0 (`FUJITSU!` header, 36 SDRAM.PAR words,
     28 NAND.PAR header words), page 1 (SRAM LUT), and page 2 (SDRAM LUT).
  2. Checks Hypothesis A vs B (docs/sdwriter.md): inspects what the page 1
     SRAM LUT points to (real first-stage loader vs stream chunks 0x3c..0x3f).
  3. Verifies the dumped main stream (`NAND_STM.BIN` reassembled via the
     page 2 SDRAM LUT) against `download/fwdc232b.bin` (or decodes with RELC).
  4. Inspects `LOWRAM.BIN` (MMU L1 table + exception vectors) and `BOOTROM.BIN`
     (if present), searching for Milbeaut boot strings (`FUJITSU!`, `SD.DAT`,
     `SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`, `0xd0000000`, `0x32800000`).
  5. With `--build-recovery DIR`: generates real camera-specific `SDRAM.PAR`,
     `NAND.PAR`, `DATA.BIN` (verified stock fw 1.31 stream + dumped SRAM code)
     and `SHA256SUMS.txt` ready for an SD Writer recovery card (only if
     block 0 has a valid `FUJITSU!` header and non-placeholder PAR words!).

Run as:
    .venv/bin/python -I tools/analyze_dump.py /path/to/DUMP [--fw download/fwdc232b.bin] [--build-recovery OUT_DIR]
"""
from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools import pfw  # noqa: E402

PAGE = 2048
PAGES_PER_BLOCK = 64
BLOCK = PAGE * PAGES_PER_BLOCK  # 131072 (128 KiB)
STREAM_SLOT = pfw.STREAM_SLOT   # 0x1000000 (16 MiB = 128 blocks)

# Denali NAND timing register names for NAND.PAR words 12..27 (docs/sdwriter.md)
NAND_PAR_NAMES = {
    0: "boot_flags (page0 +0x08)",
    1: "sdram_load_addr? (page0 +0x0c)",
    2: "sdram_lut_entries (page0 +0x10)",
    3: "sram_flags? (page0 +0x14)",
    4: "entry/sram_addr? (page0 +0x18)",
    5: "sram_lut_entries (page0 +0x1c)",
    12: "clkgen 0xd0001000+0",
    13: "NAND +0x130 ACC_CLKS",
    14: "NAND +0x1f0 RDWR_EN_LO_CNT",
    15: "NAND +0x200 RDWR_EN_HI_CNT",
    16: "NAND +0x210 MAX_RD_DELAY",
    17: "NAND +0x220 CS_SETUP_CNT",
    18: "NAND +0x100 WE_2_RE",
    19: "NAND +0x290 RE_2_RE",
    20: "NAND +0x110 ADDR_2_DATA",
    21: "NAND +0x120 RE_2_WE",
    22: "page0 +0x100 (reserved)",
    23: "page0 +0x104 (reserved)",
    24: "NAND +0xe0  ECC_ENABLE",
    25: "NAND +0x1b0 ECC_CORRECTION",
    26: "NAND +0xb0  (unknown/skip)",
    27: "page0 +0x114 (reserved)",
}


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def parse_lut(page_bytes: bytes) -> list[int]:
    entries = struct.unpack_from(f"<{len(page_bytes) // 2}H", page_bytes, 0)
    out = []
    for v in entries:
        if v == 0xFFFF:
            break
        out.append(v)
    return out


def parse_block0(b0: bytes) -> dict:
    assert len(b0) >= 3 * PAGE, f"NAND_B0.BIN too small ({len(b0)} bytes)"
    p0 = b0[:PAGE]
    magic = p0[:8]
    nand_lo = list(struct.unpack_from("<12I", p0, 0x008))  # words 0..11
    sdram = list(struct.unpack_from("<36I", p0, 0x038))    # words 0..35
    pad = p0[0x0C8:0x0D8]
    nand_hi = list(struct.unpack_from("<16I", p0, 0x0D8))  # words 12..27
    sram_lut_pages = max(1, (2 * nand_lo[5] + PAGE - 1) // PAGE) if nand_lo[5] and nand_lo[5] <= 0x4000 else 1
    sdram_lut_pages = max(1, (2 * nand_lo[2] + PAGE - 1) // PAGE) if nand_lo[2] and nand_lo[2] <= 0x4000 else 1
    # Standard layout: page 1 = sram LUT, page 2 (or 1 + sram_lut_pages) = sdram LUT
    sram_lut = parse_lut(b0[PAGE : PAGE * (1 + sram_lut_pages)])
    sdram_lut = parse_lut(b0[PAGE * (1 + sram_lut_pages) : PAGE * (1 + sram_lut_pages + sdram_lut_pages)])
    is_placeholder = any((w & 0xFFFF0000) == 0xDEAD0000 for w in sdram + nand_lo + nand_hi)
    return {
        "magic": magic,
        "valid_magic": magic == b"FUJITSU!",
        "nand_lo": nand_lo,
        "sdram": sdram,
        "pad_nonzero": any(pad),
        "nand_hi": nand_hi,
        "sram_lut": sram_lut,
        "sdram_lut": sdram_lut,
        "is_placeholder": is_placeholder,
    }


def extract_lut_blocks(stm: bytes, lut: list[int]) -> bytes | None:
    """Reassemble physical blocks listed in `lut` from `NAND_STM.BIN` (which starts at physical block 1)."""
    if not lut:
        return b""
    max_blk = len(stm) // BLOCK
    out = bytearray()
    for blk in lut:
        if blk < 1 or blk > max_blk:
            return None
        off = (blk - 1) * BLOCK
        out += stm[off : off + BLOCK]
    return bytes(out)


def find_interesting_strings(blob: bytes, limit: int = 40) -> list[tuple[int, str]]:
    kw = (
        "fujitsu", "milb", "sd.dat", "sdram", "nand", "data.bin", "boot", "err",
        "relc", "lut", "sram", "complete", "writer", "usb", "card", "pentax",
    )
    hits = []
    for m in re.finditer(rb"[ -~]{5,}", blob):
        s = m.group().decode("ascii", "ignore")
        lo = s.lower()
        if any(k in lo for k in kw):
            hits.append((m.start(), s[:100]))
            if len(hits) >= limit:
                break
    return hits


def analyze_lowram(lowram: bytes) -> list[str]:
    lines = []
    if len(lowram) < 0x4000:
        return [f"LOWRAM.BIN short ({len(lowram)} bytes)"]
    l1 = struct.unpack_from("<4096I", lowram, 0)
    mapped = []
    cur = None
    for idx, desc in enumerate(l1):
        kind = desc & 3
        if kind == 0:
            if cur:
                mapped.append(cur)
                cur = None
            continue
        pa = desc & 0xFFF00000
        xn = (desc >> 4) & 1
        ap = ((desc >> 15) & 1) << 2 | ((desc >> 10) & 3)
        tex_cb = ((desc >> 12) & 7, (desc >> 2) & 3)
        va = idx << 20
        if cur and cur[1] == va and cur[2] + (cur[1] - cur[0]) == pa and cur[3:] == (kind, xn, ap, tex_cb):
            cur = (cur[0], va + 0x100000, cur[2], kind, xn, ap, tex_cb)
        else:
            if cur:
                mapped.append(cur)
            cur = (va, va + 0x100000, pa, kind, xn, ap, tex_cb)
    if cur:
        mapped.append(cur)
    lines.append(f"MMU L1 table: {len(mapped)} contiguous mapped region(s):")
    for va0, va1, pa0, kind, xn, ap, tex_cb in mapped[:20]:
        lines.append(
            f"  VA 0x{va0:08x}..0x{va1:08x} -> PA 0x{pa0:08x} "
            f"kind={kind} XN={xn} AP={ap} TEX={tex_cb[0]} CB={tex_cb[1]}"
        )
    for interesting in (0x000, 0x010, 0x120, 0xFFF):
        lines.append(f"  L1[0x{interesting:03x}] (0x{interesting<<20:08x}) = 0x{l1[interesting]:08x}")
    return lines


def build_recovery(b0_info: dict, sram_blob: bytes, fw_path: Path, out_dir: Path, allow_placeholder: bool = False) -> None:
    assert b0_info["valid_magic"], "Refusing to build recovery files: NAND_B0.BIN does not start with FUJITSU!"
    if b0_info["is_placeholder"] and not allow_placeholder:
        raise SystemExit(
            "Refusing to build recovery files from placeholder (0xdead00NN) PAR values "
            "(pass --allow-placeholder for emulator-only testing)."
        )
    fw_bytes = fw_path.read_bytes()
    pfw.check(fw_bytes)
    stream = fw_bytes[pfw.CODE_START : pfw.CODE_START + STREAM_SLOT]
    assert len(stream) == STREAM_SLOT

    sdram_vals = b0_info["sdram"]
    nand_vals = (
        list(b0_info["nand_lo"])
        + list(b0_info["nand_hi"])
        + ["P92", "PZ1", 0, 1, STREAM_SLOT]
    )
    # Build PAR files without PLACEHOLDER comment when real values are used
    def fmt_par(vals: list) -> bytes:
        lines = [v if isinstance(v, str) else f"0x{v:x}" for v in vals]
        assert all(len(line) <= 15 for line in lines), "PAR line exceeds 15-char SD Writer buffer"
        return "".join(f"{line}\r\n" for line in lines).encode("ascii")

    sdram_par = fmt_par(sdram_vals)
    assert len(sdram_par) <= 512, f"SDRAM.PAR is {len(sdram_par)} bytes (> 512 single-sector limit!)"
    nand_par = fmt_par(nand_vals)
    data_bin = stream + sram_blob

    out_dir.mkdir(parents=True, exist_ok=True)
    files = {
        "SDRAM.PAR": sdram_par,
        "NAND.PAR": nand_par,
        "DATA.BIN": data_bin,
    }
    sums = []
    for name, content in files.items():
        (out_dir / name).write_bytes(content)
        sums.append(f"{sha256_bytes(content)}  {name}  ({len(content)} bytes)")
    (out_dir / "SHA256SUMS.txt").write_text("\n".join(sums) + "\n")
    print(f"\nRecovery card files written to {out_dir}:")
    for s in sums:
        print(" ", s)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Analyze a Stage 4 Pentax KP dump and optionally build SD Writer recovery files.")
    ap.add_argument("dump_dir", type=Path, help="Directory holding NAND_B0.BIN, NAND_STM.BIN, LOWRAM.BIN, INFO.TXT, [BOOTROM.BIN]")
    ap.add_argument("--fw", type=Path, default=ROOT / "download/fwdc232b.bin", help="Reference stock fw 1.31 file")
    ap.add_argument("--build-recovery", type=Path, metavar="OUT_DIR", help="Generate SDRAM.PAR, NAND.PAR, DATA.BIN + SHA256SUMS.txt")
    ap.add_argument("--allow-placeholder", action="store_true", help="Allow building recovery files from 0xdead00NN emulator placeholders")
    opts = ap.parse_args(argv)

    d = opts.dump_dir
    print(f"=== Pentax KP Stage 4 Dump Analysis: {d} ===")
    for fn in ("INFO.TXT", "NAND_B0.BIN", "NAND_STM.BIN", "LOWRAM.BIN", "BOOTROM.BIN"):
        p = d / fn
        if p.exists():
            print(f"  {fn:14s}: {p.stat().st_size:10d} bytes  sha256={sha256_bytes(p.read_bytes())[:16]}...")
        else:
            print(f"  {fn:14s}: (missing)")

    info_p = d / "INFO.TXT"
    if info_p.exists():
        print("\n--- INFO.TXT ---")
        print(info_p.read_text(errors="replace").strip())

    b0_p = d / "NAND_B0.BIN"
    if not b0_p.exists():
        print("\nERROR: NAND_B0.BIN missing", file=sys.stderr)
        return 1

    b0 = parse_block0(b0_p.read_bytes())
    print("\n--- NAND Block 0 Page 0 ---")
    print(f"  magic          : {b0['magic']!r} ({'OK' if b0['valid_magic'] else 'INVALID'})")
    print(f"  placeholder?   : {b0['is_placeholder']}")
    print(f"  pad +0xc8..d7  : {'NON-ZERO' if b0['pad_nonzero'] else 'all zero'}")
    print(f"  SRAM LUT (p1)  : {len(b0['sram_lut'])} block(s): {b0['sram_lut'][:16]}")
    print(f"  SDRAM LUT (p2) : {len(b0['sdram_lut'])} block(s): {b0['sdram_lut'][:12]}{'...' if len(b0['sdram_lut']) > 12 else ''}")

    print("\n--- NAND.PAR header words (0..11, 12..27) ---")
    all_nand = b0["nand_lo"] + b0["nand_hi"]
    for i, v in enumerate(all_nand):
        label = NAND_PAR_NAMES.get(i, "")
        print(f"  word[{i:2d}] = 0x{v:08x}  {label}")

    print("\n--- SDRAM.PAR words (0..35) ---")
    for row in range(0, 36, 4):
        vals = "  ".join(f"[{row+j:2d}]=0x{b0['sdram'][row+j]:08x}" for j in range(4))
        print(f"  {vals}")

    sram_blob = b""
    stm_p = d / "NAND_STM.BIN"
    if stm_p.exists():
        stm = stm_p.read_bytes()
        print(f"\n--- NAND_STM.BIN ({len(stm)} bytes = {len(stm)//BLOCK} blocks) ---")
        sram_data = extract_lut_blocks(stm, b0["sram_lut"])
        if sram_data is not None and len(sram_data) > 0:
            sram_blob = sram_data
            nz = sum(1 for x in sram_data if x != 0 and x != 0xFF)
            print(f"  SRAM code ({len(sram_data)} B, non-00/FF={nz} B): head={sram_data[:16].hex()}")
            # Check if SRAM LUT overlaps SDRAM LUT (user-updater behaviour: chunks 0x3c..0x3f!)
            overlap = set(b0["sram_lut"]) & set(b0["sdram_lut"])
            if overlap:
                print(f"  NOTE: SRAM LUT overlaps SDRAM LUT on blocks {sorted(overlap)} -> user-updater layout (Hypothesis B supported!).")
            else:
                print("  NOTE: SRAM LUT is disjoint from SDRAM LUT -> separate sram code blocks (check for ARM first-stage loader!).")
            for off, s in find_interesting_strings(sram_data, limit=15):
                print(f"    sram +0x{off:05x}: {s}")

        sdram_data = extract_lut_blocks(stm, b0["sdram_lut"])
        if sdram_data is not None and len(sdram_data) > 0:
            print(f"  SDRAM stream ({len(sdram_data)} B): head={sdram_data[:16].hex()}")
            if opts.fw.exists():
                fw_bytes = opts.fw.read_bytes()
                ref_slot = fw_bytes[pfw.CODE_START : pfw.CODE_START + len(sdram_data)]
                if sdram_data == ref_slot:
                    print(f"  MATCH: reassembled SDRAM stream is 100% byte-identical to {opts.fw.name}+0x200!")
                else:
                    diffs = sum(1 for a, b in zip(sdram_data, ref_slot) if a != b)
                    print(f"  DIFF: {diffs} byte(s) differ from {opts.fw.name}+0x200 (expected if dump mod is installed).")
            try:
                decoded, end = pfw.decompress(sdram_data, 0)
                print(f"  RELC decode OK: {end} compressed B -> {len(decoded)} B (sha256={sha256_bytes(decoded)[:16]}...)")
            except Exception as exc:
                print(f"  RELC decode skipped/incomplete ({len(sdram_data)} B): {exc}")
        else:
            print("  SDRAM LUT blocks extend beyond dumped NAND_STM.BIN (partial dump).")

    low_p = d / "LOWRAM.BIN"
    if low_p.exists():
        print("\n--- LOWRAM.BIN ---")
        for line in analyze_lowram(low_p.read_bytes()):
            print(" ", line)

    rom_p = d / "BOOTROM.BIN"
    if rom_p.exists():
        rom = rom_p.read_bytes()
        print(f"\n--- BOOTROM.BIN ({len(rom)} bytes) ---")
        print(f"  vectors: {[hex(x) for x in struct.unpack_from('<8I', rom, 0)]}")
        hits = find_interesting_strings(rom, limit=30)
        print(f"  interesting strings ({len(hits)}):")
        for off, s in hits:
            print(f"    +0x{off:05x}: {s}")

    if opts.build_recovery:
        build_recovery(b0, sram_blob, opts.fw, opts.build_recovery, allow_placeholder=opts.allow_placeholder)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
