#!/usr/bin/env python3
"""Pentax KP firmware (fwdcXXXb.bin) unpacker and packer.

Usage: pfw.py unpack FW OUTDIR | pfw.py pack OUTDIR NEWFW   (pfw.py FW OUTDIR = unpack)

Format (same family as K-S1/K-S2, decoder ported from pfwtool by Tao Wang, GPL-2.0):
- 0x000 header (below); SYSV sum of all LE u32 words of the file == 0
- 0x200 main ARM code: LZ blocks [u16 BE len][copymap u16 BE + tokens]...[u16 0], end u16 0
- 0x7e0200 sub-CPU/DSP image (contains "FirmwareLoaderService_UpdateCpuDspFirmware"), same LZ
- 0x800200 resources: u32 count, 12 zero bytes, 32-byte entries (name 24B, off, len),
  table area 0x1400; data from 0x1400, each next file at (end + 16) & ~15; zero fill up to
- EOF-16 footer: 0x02450245, 0xa55a5aa5, 0, fix-up word (0x9110447f) that makes the SYSV sum 0

Header, u32 LE (fw 1.31 values; V = verified against the data, ? = meaning unknown):
  0x00  "PENTAX KP"           magic                                         V
  0x18  0x245 (581)           body code, cf. resource A:\\KB581s.bin         guess, kept
  0x1c  0x1322c               Pentax EXIF model ID of the KP (also in DSP)  guess, kept
  0x20  0x1201610             file size                                     V
  0x24  2                     ? (2 LZ parts?)                               ?, kept
  0x28  0x11f, 0x2c 0x11f     version 1.31 (0x01, 0x1f=31), twice           guess, kept
  0x30  0x200                 main: file offset                             V
  0x34  0x12fffe8             main: unpacked size                           V
  0x38  0x74e56466            main: checksum of unknown algorithm? NOT      ? kept
                              byte/u16/u32 sum (LE/BE), CRC32 (zlib, MSB-first,
                              ±inverted), CRC32C, adler32 of unpacked/packed/
                              0xff-padded main, main+dsp, file. Kept as is:
                              valid only while main.bin is unchanged
  0x3c  0x7e0200              DSP: file offset                              V
  0x40  0x20000               DSP: unpacked size                            V
  0x44  0x3fffd0              DSP: byte sum of unpacked                     V
  0x48  0x800200              resources: file offset                        V
  0x4c  0x1400                resources: table size = first data offset     V
  0x9c  0x200                 main: file offset (2nd table)                 V
  0xa0  0x639a3e              main: packed size (to end marker incl.)       V
  0xa4  0x22160e41            main: byte sum of packed stream               V
  0xa8  0x200                 main: file offset (loader entry)              V
  0xac  0x100b8               main: loader length (0xff fill follows)       V
  0xb0  0x4dc2dd              main: byte sum of unpacked[:0x100b8]          V
  0x1f0 0x6edd                DSP: packed size                              V
  0x1f4 0x00010001            u16 1, 1: "compressed" flags? (pfwtool       ?, kept
                              checks u16 BE @0x1f6 != 0)
  0x1f8 0x02450245, 0x1fc 0xa55a5aa5   magic, same bytes at DSP image +0x70  kept
All other header bytes are zero. Unknown fields are copied from the original header.
"""
import struct
import sys
from array import array
from pathlib import Path

CODE_START = 0x200
DSP_START = 0x7E0200
RES_START = 0x800200
STORED_BLOCK = 0xE000  # marks a raw (uncompressed) block of model-specific size
STORED_LEN = 0x6000  # same as K-S2; KP sizes then match header fields 0x34/0xa0
FOOTER_LEN = 16  # EOF footer; its last word is taken as the SYSV fix-up (no other unexplained word
# but 0x38 is left, and 0x38 sits in a checksum slot; not provable since any word could balance)
# header field offsets (see table above)
H_SIZE, H_MAIN_LEN, H_DSP_LEN, H_DSP_SUM, H_RES_TABLE = 0x20, 0x34, 0x40, 0x44, 0x4C
H_MAIN_PACKED, H_MAIN_PSUM, H_LOADER_LEN, H_LOADER_SUM, H_DSP_PACKED = 0xA0, 0xA4, 0xAC, 0xB0, 0x1F0


def checksum(d: bytes) -> int:
    return sum(struct.unpack(f"<{len(d) // 4}I", d)) & 0xFFFFFFFF


def u32(d: bytes, off: int) -> int:
    return struct.unpack_from("<I", d, off)[0]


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


# --- compressor: mimics Pentax's encoder (reproduces fw 1.31 streams byte for byte) ---
MAX_OFF = 0x1FFF  # 13-bit offset
MAX_BLOCK = 0x8000  # decoder limit on the block length field
FIRST_CHUNK = 0x8000  # original encoder: first block holds 32 KiB of output, later ones 24 KiB


def _chunks(n: int):
    """Output ranges of the original encoder's blocks; matches never cross them."""
    s, e = 0, min(n, FIRST_CHUNK)
    while s < n:
        yield s, e
        s, e = e, min(n, e + STORED_LEN)


def _match_len(d: bytes, a: int, b: int, limit: int) -> int:
    """Common prefix of d[a:] and d[b:] up to limit; galloping slice compares keep it C-speed."""
    n, step = 0, 8
    while n < limit:
        k = min(step, limit - n)
        if d[a + n:a + n + k] == d[b + n:b + n + k]:
            n += k
            step <<= 1
        elif k == 1:
            break
        else:
            step = k >> 1
    return n


def _parse(d: bytes, s: int, e: int, head: dict, prev: array) -> list:
    """Tokens (pos, off, length) for d[s:e]; off == 0 is a literal.

    Original encoder's rules, found by diffing against fw 1.31: longest match, nearest wins
    ties (full hash chain), every position hashed, one-step lazy matching but never twice in
    a row, and a length of 10 is cut to 9 (10 would need an extension byte)."""
    def insert(i):
        k = d[i:i + 3]
        prev[i] = head.get(k, -1)
        head[k] = i

    def find(i):
        limit, best, boff = e - i, 2, 0
        c = head.get(d[i:i + 3], -1) if limit >= 3 else -1
        while c >= 0 and i - c <= MAX_OFF:
            if best < limit and d[c + best] == d[i + best]:  # cheap reject before full compare
                n = _match_len(d, c, i, limit)
                if n > best:
                    best, boff = n, i - c
                    if n == limit:
                        break
            c = prev[c]
        return (best, boff) if boff else (0, 0)

    toks, i, nxt = [], s, None
    while i < e:
        n, off = nxt or find(i)  # nxt: lookahead result, hash state unchanged since
        insert(i)
        nxt = None
        if n and i + 1 < e and not (toks and toks[-1][2] == -1):
            nxt = find(i + 1)
            if nxt[0] > n:
                toks.append((i, 0, -1))  # deferred literal (marked so we don't defer twice)
                i += 1
                continue
            nxt = None
        if not n:
            toks.append((i, 0, 1))
            i += 1
            continue
        n = 9 if n == 10 else n
        toks.append((i, off, n))
        for j in range(i + 1, i + n):
            insert(j)
        i += n
    return toks


def _block(d: bytes, toks: list) -> bytes:
    """One LZ block: [u16 BE len][u16 BE copymap + up to 16 tokens]...[u16 0].

    The trailer is written as a copy token with offset 0, so it owns a copymap bit (and may
    open a new copymap word); the original encoder does this, the decoder never reads that bit."""
    body = bytearray()
    toks = toks + [(0, 0, 3)]  # trailer: offset 0 encodes as 00 00
    for g in range(0, len(toks), 16):
        cmap, part = 0, bytearray()
        for k, (pos, off, n) in enumerate(toks[g:g + 16]):
            if n <= 1:  # literal (-1 marks a deferred one)
                part.append(d[pos])
                continue
            cmap |= 0x8000 >> k
            part += bytes(((off >> 5) & 0xF8 | min(n - 3, 7), off & 0xFF))
            if n >= 10:  # extension: 0xFF bytes then a final byte < 0xFF
                part += b"\xff" * ((n - 10) // 255) + bytes(((n - 10) % 255,))
        body += struct.pack(">H", cmap) + part
    return struct.pack(">H", len(body)) + body


def _blocks(d: bytes, toks: list) -> bytes:
    blk = _block(d, toks)
    if len(blk) - 2 <= MAX_BLOCK:
        return blk
    half = len(toks) // 2  # a block is just a token run, so splitting anywhere is valid
    return _blocks(d, toks[:half]) + _blocks(d, toks[half:])


def compress(d: bytes) -> bytes:
    """LZ stream that decompress() (and the camera) reads, ending with the u16 0 marker."""
    head, prev, out = {}, array("i", bytes(4 * len(d))), bytearray()
    for s, e in _chunks(len(d)):
        blk = _blocks(d, _parse(d, s, e, head, prev))
        if e - s == STORED_LEN and len(blk) - 2 >= STORED_LEN:
            out += struct.pack(">H", STORED_BLOCK) + d[s:e]
        else:
            out += blk
    return bytes(out + b"\0\0")


def resources(d: bytes):
    count = struct.unpack_from("<I", d, RES_START)[0]
    for i in range(count):
        p = RES_START + 32 * i + 16
        name = d[p:p + 24].split(b"\0")[0].decode("ascii", "replace")
        off, length = struct.unpack_from("<II", d, p + 24)
        yield name, RES_START + off, length


def _res_path(outdir: Path, name: str) -> Path:
    return outdir / "res" / name.replace(":", "").replace("\\", "/").lstrip("/")


def check(d: bytes) -> tuple[bytes, bytes]:
    """Assert every header field we understand; return (main, dsp) unpacked."""
    assert d.startswith(b"PENTAX KP"), "not a PENTAX KP firmware"
    assert checksum(d) == 0, f"checksum mismatch 0x{checksum(d):x}"
    main, mend = decompress(d, CODE_START)
    dsp, dend = decompress(d, DSP_START)
    res = list(resources(d))
    want = {
        H_SIZE: len(d), 0x30: CODE_START, 0x3C: DSP_START, 0x48: RES_START, 0x9C: CODE_START,
        0xA8: CODE_START, H_MAIN_LEN: len(main), H_MAIN_PACKED: mend - CODE_START,
        H_MAIN_PSUM: sum(d[CODE_START:mend]), H_LOADER_SUM: sum(main[:u32(d, H_LOADER_LEN)]),
        H_DSP_LEN: len(dsp), H_DSP_SUM: sum(dsp), H_DSP_PACKED: dend - DSP_START,
    }
    if res:
        want[H_RES_TABLE] = res[0][1] - RES_START
    for off, v in want.items():
        assert u32(d, off) == v & 0xFFFFFFFF, f"header 0x{off:x} = 0x{u32(d, off):x}, data says 0x{v:x}"
    assert mend <= DSP_START and dend <= RES_START, "LZ stream overruns its partition"
    assert d[-FOOTER_LEN:-8] == d[0x1F8:0x200], "footer magic != header 0x1f8"
    return main, dsp


def unpack(fw: Path, outdir: Path):
    d = fw.read_bytes()
    main, dsp = check(d)
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "header.bin").write_bytes(d[:CODE_START])  # pack() keeps the fields it can't derive
    (outdir / "footer.bin").write_bytes(d[-FOOTER_LEN:])
    (outdir / "main.bin").write_bytes(main)
    (outdir / "dsp.bin").write_bytes(dsp)
    print(f"main: 0x{CODE_START:x}+0x{u32(d, H_MAIN_PACKED):x} -> {len(main)} bytes")
    print(f"dsp: 0x{DSP_START:x}+0x{u32(d, H_DSP_PACKED):x} -> {len(dsp)} bytes")
    names = []
    for name, off, length in resources(d):
        dst = _res_path(outdir, name)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(d[off:off + length])
        names.append(name)
        print(f"res: {name} 0x{off:x} {length}")
    (outdir / "res.txt").write_text("\n".join(names) + "\n")  # table order for pack()


def res_area(outdir: Path, names: list, table_size: int) -> bytes:
    """Resource table + data. Files may change size: offsets are re-laid out with the
    original's rule (data at table_size, next file at (end + 16) & ~15)."""
    assert 16 + 32 * len(names) <= table_size, "too many resources for the table area"
    table, data = bytearray(table_size), bytearray()
    struct.pack_into("<I", table, 0, len(names))
    for i, name in enumerate(names):
        blob = _res_path(outdir, name).read_bytes()
        raw = name.encode("ascii")
        assert len(raw) < 24, f"resource name too long: {name}"
        off = table_size + len(data)
        struct.pack_into("<24sII", table, 16 + 32 * i, raw, off, len(blob))
        data += blob + bytes(16 - len(blob) % 16)  # always >= 1 zero byte, as the original
    return bytes(table + data)


def _put(fw: bytearray, start: int, blob: bytes, limit: int, what: str):
    assert start + len(blob) <= limit, f"{what}: 0x{len(blob):x} bytes overrun 0x{limit:x}"
    fw[start:start + len(blob)] = blob


def pack(outdir: Path) -> bytes:
    """Rebuild a firmware file from unpack() output (header/footer.bin, main/dsp.bin, res/)."""
    hdr = bytearray((outdir / "header.bin").read_bytes())
    main = (outdir / "main.bin").read_bytes()
    dsp = (outdir / "dsp.bin").read_bytes()
    names = (outdir / "res.txt").read_text().split()
    fw = bytearray(u32(hdr, H_SIZE))  # fixed size, zero-filled like the original
    zmain, zdsp = compress(main), compress(dsp)
    _put(fw, CODE_START, zmain, DSP_START, "main")
    _put(fw, DSP_START, zdsp, RES_START, "dsp")
    footer = len(fw) - FOOTER_LEN
    _put(fw, RES_START, res_area(outdir, names, u32(hdr, H_RES_TABLE)), footer, "resources")
    fw[footer:] = (outdir / "footer.bin").read_bytes()
    fields = {
        H_MAIN_LEN: len(main), H_MAIN_PACKED: len(zmain), H_MAIN_PSUM: sum(zmain),
        H_LOADER_SUM: sum(main[:u32(hdr, H_LOADER_LEN)]),
        H_DSP_LEN: len(dsp), H_DSP_SUM: sum(dsp), H_DSP_PACKED: len(zdsp),
    }
    for off, v in fields.items():
        struct.pack_into("<I", hdr, off, v & 0xFFFFFFFF)
    fw[:CODE_START] = hdr
    struct.pack_into("<I", fw, len(fw) - 4, 0)
    struct.pack_into("<I", fw, len(fw) - 4, -checksum(fw) & 0xFFFFFFFF)
    check(bytes(fw))
    return bytes(fw)


if __name__ == "__main__":
    args = sys.argv[1:]
    if args[:1] == ["pack"]:
        Path(args[2]).write_bytes(pack(Path(args[1])))
    else:
        unpack(Path(args[-2]), Path(args[-1]))  # "unpack FW OUTDIR" or legacy "FW OUTDIR"
