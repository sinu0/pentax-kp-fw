#!/usr/bin/env python3
"""Unpack and compare newer Pentax camera firmwares against Pentax KP v1.31.

Supports:
- Legacy M-7M container format (KP fwdc232b.bin, K-1 Mark II fwdc240b.bin, KF fwdc245b.bin)
- SC2000A/M10V TLV-in-RELC container format (K-3 Mark III fwdc233b.bin)

Usage:
  tools/fw_compare.py unpack-k3iii FWDC233B.BIN OUTDIR
  tools/fw_compare.py unpack-m7m   FWDCXXXB.BIN OUTDIR
  tools/fw_compare.py summary KP_MAIN OTHER_MAIN [OTHER_MAIN ...]
"""
from __future__ import annotations

import pathlib
import re
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pfw  # noqa: E402


def unpack_k3iii(fw_path: pathlib.Path, out_dir: pathlib.Path) -> list[tuple[str, int, int, int]]:
    """Unpack K-3 Mark III (fwdc233b.bin): 0x80-byte header + single RELC stream of TLV sections."""
    d = fw_path.read_bytes()
    if not d.startswith(b"PENTAX\x00K-3 Mark III"):
        raise ValueError(f"unexpected K-3 Mark III header in {fw_path}")
    raw, end = pfw.decompress(d, 0x80)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "header.bin").write_bytes(d[:0x80])
    (out_dir / "full.bin").write_bytes(raw)
    (out_dir / "tail.bin").write_bytes(d[end:])

    sec_dir = out_dir / "sections"
    sec_dir.mkdir(exist_ok=True)
    sections: list[tuple[str, int, int, int]] = []
    pos = 0
    while pos + 16 <= len(raw):
        tag = raw[pos : pos + 8]
        if not all(32 <= b < 127 or b == 0 for b in tag) or tag == b"\x00" * 8:
            break
        name = tag.rstrip(b"\x00").decode("ascii", "replace")
        f1, f2, slen = struct.unpack_from("<HHI", raw, pos + 8)
        (sec_dir / f"{name}.bin").write_bytes(raw[pos + 16 : pos + 16 + slen])
        sections.append((name, f1, f2, slen))
        pos += 16 + slen
    if pos < len(raw):
        (sec_dir / "RES_DATA.bin").write_bytes(raw[pos:])
    return sections


def unpack_m7m(fw_path: pathlib.Path, out_dir: pathlib.Path) -> dict[str, int]:
    """Unpack M-7M Pentax firmware (KP / K-1 Mark II / KF)."""
    d = fw_path.read_bytes()
    out_dir.mkdir(parents=True, exist_ok=True)
    main_off = pfw.u32(d, 0x30)
    sub_off = pfw.u32(d, 0x3C)
    sub_len = pfw.u32(d, 0x40)
    res_off = pfw.u32(d, 0x48)

    main, _ = pfw.decompress(d, main_off)
    (out_dir / "header.bin").write_bytes(d[:0x200])
    (out_dir / "main.bin").write_bytes(main)

    stats = {"main": len(main), "subcpu": 0, "resources": 0}
    if sub_off != main_off and sub_len:
        sub_comp = struct.unpack_from("<H", d, 0x1F4)[0]
        sub = pfw.decompress(d, sub_off)[0] if sub_comp else d[sub_off : sub_off + sub_len]
        (out_dir / "subcpu.bin").write_bytes(sub)
        stats["subcpu"] = len(sub)

    rcount = pfw.u32(d, res_off)
    stats["resources"] = rcount
    rdir = out_dir / "res"
    rdir.mkdir(exist_ok=True)
    for i in range(rcount):
        ent = d[res_off + 16 + i * 32 : res_off + 16 + (i + 1) * 32]
        rname = ent[:24].split(b"\x00", 1)[0].decode("ascii", "replace")
        roff, rlen = struct.unpack_from("<2I", ent, 24)
        safe = rname.replace(":", "_").replace("\\", "_")
        (rdir / safe).write_bytes(d[res_off + roff : res_off + roff + rlen])
    return stats


def _cpps(buf: bytes) -> set[str]:
    return {m.group(0).decode("ascii") for m in re.finditer(rb"[A-Za-z0-9_]+\.(?:cpp|c|h)\b", buf)}


def summary(kp_path: pathlib.Path, others: list[pathlib.Path]) -> None:
    kp = kp_path.read_bytes()
    kp_c = _cpps(kp)
    print(f"Base KP ({kp_path}): {len(kp):#x} B, {len(kp_c)} source file strings")
    for p in others:
        b = p.read_bytes()
        c = _cpps(b)
        ov = len(kp_c & c)
        print(f"  vs {p}: {len(b):#x} B, {len(c)} sources, overlap={ov} ({100*ov/max(1, len(kp_c)):.1f}% of KP)")


def main(argv: list[str]) -> int:
    if len(argv) < 4:
        print(__doc__.strip())
        return 1
    cmd = argv[1]
    if cmd == "unpack-k3iii":
        secs = unpack_k3iii(pathlib.Path(argv[2]), pathlib.Path(argv[3]))
        for name, f1, f2, slen in secs:
            print(f"{name:10s} f1={f1:#06x} f2={f2:#06x} len={slen:#10x} ({slen} B)")
        return 0
    if cmd == "unpack-m7m":
        stats = unpack_m7m(pathlib.Path(argv[2]), pathlib.Path(argv[3]))
        print(stats)
        return 0
    if cmd == "summary":
        summary(pathlib.Path(argv[2]), [pathlib.Path(a) for a in argv[3:]])
        return 0
    print(f"Unknown command: {cmd}")
    return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
