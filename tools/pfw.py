#!/usr/bin/env python3
"""Pentax KP firmware (fwdcXXXb.bin) unpacker.

Format (same family as K-S1/K-S2, ported from pfwtool by Tao Wang, GPL-2.0):
- 0x000 header "PENTAX KP", partition table; SYSV sum of all LE u32 words == 0
- 0x200 main ARM code: LZ blocks [u16 BE len][copymap u16 BE + tokens][u16 0]
- 0x800200 resource table: u32 count, then 32-byte entries (name 24B, off, len)
"""
import struct
import sys
from pathlib import Path

CODE_START = 0x200
RES_START = 0x800200
STORED_BLOCK = 0xE000  # marks a raw (uncompressed) block of model-specific size
STORED_LEN = 0x6000  # same as K-S2; KP sizes then match header fields 0x34/0xa0


def checksum(d: bytes) -> int:
    return sum(struct.unpack(f"<{len(d) // 4}I", d)) & 0xFFFFFFFF


def decompress(d: bytes, pos: int, stored_len: int = STORED_LEN) -> tuple[bytes, int]:
    """Return (decompressed data, offset just past the end-of-stream marker)."""
    out = bytearray()
    while True:
        blen = struct.unpack_from(">H", d, pos)[0]
        pos += 2
        if blen == 0:
            return bytes(out), pos
        if blen == STORED_BLOCK:
            out += d[pos:pos + stored_len]
            pos += stored_len
            continue
        if blen > 0x8000:
            raise ValueError(f"unsupported block length 0x{blen:x} at 0x{pos - 2:x}")
        end = pos + blen - 2
        mask = 0
        while pos < end:
            if mask == 0:
                cmap = struct.unpack_from(">H", d, pos)[0]
                pos += 2
                mask = 0x8000
                continue
            if cmap & mask:
                s0, s1 = d[pos], d[pos + 1]
                pos += 2
                length = (s0 & 0x07) + 3
                if length == 10:  # extended length: add bytes until one != 0xFF
                    while True:
                        b = d[pos]
                        pos += 1
                        length += b
                        if b != 0xFF:
                            break
                off = ((s0 & 0xF8) << 5) | s1
                if off == 0 or off > len(out):
                    raise ValueError(f"bad back-reference 0x{off:x} at 0x{pos:x}")
                for _ in range(length):  # byte-wise: overlapping copies are intended
                    out.append(out[-off])
            else:
                out.append(d[pos])
                pos += 1
            mask >>= 1
        if struct.unpack_from(">H", d, pos)[0] != 0:
            raise ValueError(f"missing block trailer at 0x{pos:x}")
        pos += 2


def resources(d: bytes):
    count = struct.unpack_from("<I", d, RES_START)[0]
    for i in range(count):
        p = RES_START + 32 * i + 16
        name = d[p:p + 24].split(b"\0")[0].decode("ascii", "replace")
        off, length = struct.unpack_from("<II", d, p + 24)
        yield name, RES_START + off, length


def main(fw: Path, outdir: Path):
    d = fw.read_bytes()
    assert d.startswith(b"PENTAX KP"), "not a PENTAX KP firmware"
    assert checksum(d) == 0, f"checksum mismatch 0x{checksum(d):x}"
    outdir.mkdir(parents=True, exist_ok=True)
    code, end = decompress(d, CODE_START)
    # header self-check: unpacked size @0x34, packed size @0xa0
    assert len(code) == struct.unpack_from("<I", d, 0x34)[0], "unpacked size != header"
    assert end - CODE_START == struct.unpack_from("<I", d, 0xA0)[0], "packed size != header"
    (outdir / "main.bin").write_bytes(code)
    print(f"main: 0x{CODE_START:x}..0x{end:x} -> {len(code)} bytes")
    resdir = outdir / "res"
    for name, off, length in resources(d):
        dst = resdir / name.replace(":", "").replace("\\", "/").lstrip("/")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(d[off:off + length])
        print(f"res: {name} 0x{off:x} {length}")


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
