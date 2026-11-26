#!/usr/bin/env python3
"""Pentax KP firmware (fwdcXXXb.bin) unpacker and packer.

Usage: pfw.py unpack FW OUTDIR | pfw.py pack OUTDIR NEWFW [BASEFW]   (pfw.py FW OUTDIR = unpack)
       pfw.py sdwriter OUTDIR [FW]    SD Writer card files SDRAM.PAR, NAND.PAR, DATA.BIN (PAR values are PLACEHOLDERS)
       pfw.py verify CARD [FW]        check a card's files against its SHA256SUMS.txt (and DATA.BIN against FW)
  BASEFW: the original file; its main LZ blocks are reused where the output did not change

Format (same family as K-S1/K-S2, decoder ported from pfwtool by Tao Wang, GPL-2.0).
The camera's updater rules are in docs/fw-format.md; check() asserts all of them (U below).
- 0x000 header (below); SYSV sum of all LE u32 words of the file == 0                  U
- 0x200 main ARM code: LZ blocks [u16 BE len][copymap u16 BE + tokens]...[u16 0], end u16 0
- 0x7e0200 sub-CPU image ("sub-CPU" in names here; really the Renesas RX113 power/IO MCU,
  "KB581CPU"), same LZ (the camera decodes it with its RELC hardware)
- 0x800200 resources: u32 count, 12 zero bytes, 32-byte entries (name 24B, off, len),
  table area 0x1400; data from 0x1400, each next file at (end + 16) & ~15; zero fill up to
- EOF-16 footer: 0x02450245, 0xa55a5aa5 (U), 0, fix-up word (0x9110447f) that makes the
  SYSV sum 0 (the updater skips the sum if this word is 0xffffffff)

Header, u32 LE (fw 1.31 values; V = verified against the data, U = checked by the updater):
  0x00  "PENTAX KP"           magic                                         V
  0x18  0x245 (581)           project number, == camera's (KB581)           U
  0x1c  0x1322c               Pentax EXIF model ID of the KP (also in sub-CPU)  guess, kept
  0x20  0x1201610             file size; updater wants exactly 0x1201610    V U
  0x24  2                     u16 firmware type: 2 = user update file       U
  0x28  0x11f, 0x2c 0x11f     version 1.31 (u16 0x28 = 0x011f); only shown  kept
  0x30  0x200                 main: file offset                             V
  0x34  0x12fffe8             main: unpacked size                           V
  0x38  0x74e56466            main: unknown. Not read by the updater (its   kept
                              only header reads are U fields, 0x28, 0x48);
                              not a byte/u16/u32 sum, CRC32 (zlib, MSB,
                              ±inverted), CRC32C, adler32, fletcher32 or
                              md5/sha prefix of main/packed/padded main.
                              Kept as is; a rebuilt file still passes
  0x3c  0x7e0200              sub-CPU: file offset                              V
  0x40  0x20000               sub-CPU: unpacked size                            V
  0x44  0x3fffd0              sub-CPU: byte sum of unpacked                     V
  0x48  0x800200              resources: file offset (updater reads it)     V
  0x4c  0x1400                resources: table size = first data offset     V
  0x9c  0x200                 main: file offset (2nd table)                 V
  0xa0  0x639a3e              main: packed size (to end marker incl.)       V
  0xa4  0x22160e41            main: byte sum of packed stream               V
  0xa8  0x200                 main: file offset (loader entry)              V
  0xac  0x100b8               main: loader length (0xff fill follows)       V
  0xb0  0x4dc2dd              main: byte sum of unpacked[:0x100b8]          V
  0x1f0 0x6edd                sub-CPU: packed size                              V
  0x1f4 u16 1, 0x1f6 u16 1    sub-CPU / main "compressed" flags; 0x1f6 != 0     U
  0x1f8 0x02450245, 0x1fc 0xa55a5aa5   project magic, also at sub-CPU +0x70     U
All other header bytes are zero. Unknown fields are copied from the original header.
sub-CPU image (unpacked): u32 +0x80 = project, project magic at +0x70/+0x10000/+0x1ffc0,
sum of BE u32 words == 0 via fix-up word +0x7c (skipped if 0xffffffff)                U
"""
import hashlib
import struct
import sys
from array import array
from pathlib import Path

CODE_START = 0x200
SUBCPU_START = 0x7E0200
RES_START = 0x800200
STORED_BLOCK = 0xE000  # marks a raw (uncompressed) block of model-specific size
STORED_LEN = 0x6000  # same as K-S2; KP sizes then match header fields 0x34/0xa0
FOOTER_LEN = 16  # EOF footer; its last word is the SYSV fix-up (the updater's sum table points at it)
FW_SIZE = 0x1201610  # the updater rejects any other file size
PROJECT = 0x245  # KB581 = KP; the updater compares header 0x18 and the magic words with it
MAGIC_ENDS = 0xA55A5AA5
SUB_FIXUP, SUB_MAGIC = 0x7C, (0x70, 0x10000, 0x1FFC0)  # sub-CPU image: sum fix-up, magic offsets
# header field offsets (see table above)
H_SIZE, H_MAIN_LEN, H_SUBCPU_LEN, H_SUBCPU_SUM, H_RES_TABLE = 0x20, 0x34, 0x40, 0x44, 0x4C
H_MAIN_PACKED, H_MAIN_PSUM, H_LOADER_LEN, H_LOADER_SUM, H_SUBCPU_PACKED = 0xA0, 0xA4, 0xAC, 0xB0, 0x1F0


def checksum(d: bytes, order: str = "<") -> int:
    return sum(struct.unpack(f"{order}{len(d) // 4}I", d)) & 0xFFFFFFFF


def u32(d: bytes, off: int) -> int:
    return struct.unpack_from("<I", d, off)[0]


def decompress(d: bytes, pos: int, stored_len: int = STORED_LEN, marks: list | None = None) -> tuple[bytes, int]:
    """Return (decompressed data, offset just past the end-of-stream marker).

    marks, if given, gets (stream offset, output length) at the start of every block and the end marker."""
    out = bytearray()
    while True:
        if marks is not None:
            marks.append((pos, len(out)))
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


def compress(d: bytes, reuse: dict | None = None) -> bytes:
    """LZ stream that decompress() (and the camera) reads, ending with the u16 0 marker.

    reuse: {(start, end) of output: block bytes} emitted verbatim instead of encoding that chunk."""
    head, prev, out, hashed = {}, array("i", bytes(4 * len(d))), bytearray(), 0
    for s, e in _chunks(len(d)):
        if reuse and (s, e) in reuse:
            out += reuse[(s, e)]
            continue
        _parse(d, max(hashed, s - MAX_OFF), s, head, prev)  # hash the window a reused block skipped
        hashed = e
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
    """Assert every header field we understand; return (main, subcpu) unpacked."""
    assert d.startswith(b"PENTAX KP"), "not a PENTAX KP firmware"
    assert checksum(d) == 0, f"checksum mismatch 0x{checksum(d):x}"
    main, mend = decompress(d, CODE_START)
    subcpu, dend = decompress(d, SUBCPU_START)
    res = list(resources(d))
    want = {
        H_SIZE: len(d), 0x30: CODE_START, 0x3C: SUBCPU_START, 0x48: RES_START, 0x9C: CODE_START,
        0xA8: CODE_START, H_MAIN_LEN: len(main), H_MAIN_PACKED: mend - CODE_START,
        H_MAIN_PSUM: sum(d[CODE_START:mend]), H_LOADER_SUM: sum(main[:u32(d, H_LOADER_LEN)]),
        H_SUBCPU_LEN: len(subcpu), H_SUBCPU_SUM: sum(subcpu), H_SUBCPU_PACKED: dend - SUBCPU_START,
    }
    if res:
        want[H_RES_TABLE] = res[0][1] - RES_START
    for off, v in want.items():
        assert u32(d, off) == v & 0xFFFFFFFF, f"header 0x{off:x} = 0x{u32(d, off):x}, data says 0x{v:x}"
    assert mend <= SUBCPU_START and dend <= RES_START, "LZ stream overruns its partition"
    updater_check(d, subcpu)
    return main, subcpu


def updater_check(d: bytes, subcpu: bytes):
    """The camera's own user-update validation (FirmwareUpdateService 0x405f6ae4, type 2)."""
    magic = struct.pack("<II", PROJECT * 0x10001, MAGIC_ENDS)
    assert len(d) == FW_SIZE, f"file size 0x{len(d):x} != 0x{FW_SIZE:x}"
    assert struct.unpack_from("<H", d, 0x24)[0] == 2, "firmware type (u16 0x24) != 2"
    assert struct.unpack_from("<H", d, 0x1F6)[0], "main not flagged compressed (u16 0x1f6)"
    assert u32(d, 0x18) == PROJECT, f"project number 0x{u32(d, 0x18):x} != 0x{PROJECT:x}"
    assert d[0x1F8:0x200] == magic and d[-FOOTER_LEN:-8] == magic, "project magic at 0x1f8/footer"
    assert u32(d, len(d) - 4) == 0xFFFFFFFF or checksum(d) == 0, "file SYSV sum != 0"
    assert len(subcpu) == 0x20000 and u32(subcpu, 0x80) == PROJECT, "sub-CPU size or project word +0x80"
    assert all(subcpu[o:o + 8] == magic for o in SUB_MAGIC), "sub-CPU project magic"
    assert u32(subcpu, SUB_FIXUP) == 0xFFFFFFFF or checksum(subcpu, ">") == 0, "sub-CPU BE word sum != 0"


def unpack(fw: Path, outdir: Path):
    d = fw.read_bytes()
    main, subcpu = check(d)
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "header.bin").write_bytes(d[:CODE_START])  # pack() keeps the fields it can't derive
    (outdir / "footer.bin").write_bytes(d[-FOOTER_LEN:])
    (outdir / "main.bin").write_bytes(main)
    (outdir / "subcpu.bin").write_bytes(subcpu)
    print(f"main: 0x{CODE_START:x}+0x{u32(d, H_MAIN_PACKED):x} -> {len(main)} bytes")
    print(f"subcpu: 0x{SUBCPU_START:x}+0x{u32(d, H_SUBCPU_PACKED):x} -> {len(subcpu)} bytes")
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


def reusable_blocks(main: bytes, base: bytes) -> dict:
    """Blocks of base's main stream that decode to the same bytes inside main: their output is
    unchanged and so are the MAX_OFF bytes before it, which their back-references can reach."""
    marks = []
    old, _ = decompress(base, CODE_START, marks=marks)
    return {(s, e): base[p:q] for (p, s), (q, e) in zip(marks, marks[1:])
            if main[max(0, s - MAX_OFF):e] == old[max(0, s - MAX_OFF):e]}


def pack(outdir: Path, base: Path | None = None) -> tuple[bytes, int, int]:
    """Rebuild a firmware file from unpack() output (header/footer.bin, main/subcpu.bin, res/).

    With base (the original firmware file) its main LZ blocks are copied wherever they still
    decode to the same bytes (only those are known to work with the camera's decoder) and only
    the rest is encoded; without it the whole main image is encoded.
    Returns (file, main blocks reused, main blocks encoded)."""
    hdr = bytearray((outdir / "header.bin").read_bytes())
    main = (outdir / "main.bin").read_bytes()
    subcpu = bytearray((outdir / "subcpu.bin").read_bytes())
    struct.pack_into(">I", subcpu, SUB_FIXUP, 0)  # re-balance the sub-CPU image's BE word sum to 0
    struct.pack_into(">I", subcpu, SUB_FIXUP, -checksum(subcpu, ">") & 0xFFFFFFFF)
    subcpu = bytes(subcpu)
    names = (outdir / "res.txt").read_text().split()
    fw = bytearray(u32(hdr, H_SIZE))  # fixed size, zero-filled like the original
    reuse = reusable_blocks(main, base.read_bytes()) if base else {}
    zmain, zsubcpu = compress(main, reuse), compress(subcpu)
    _put(fw, CODE_START, zmain, SUBCPU_START, "main")
    _put(fw, SUBCPU_START, zsubcpu, RES_START, "subcpu")
    footer = len(fw) - FOOTER_LEN
    _put(fw, RES_START, res_area(outdir, names, u32(hdr, H_RES_TABLE)), footer, "resources")
    fw[footer:] = (outdir / "footer.bin").read_bytes()
    fields = {
        H_MAIN_LEN: len(main), H_MAIN_PACKED: len(zmain), H_MAIN_PSUM: sum(zmain),
        H_LOADER_SUM: sum(main[:u32(hdr, H_LOADER_LEN)]),
        H_SUBCPU_LEN: len(subcpu), H_SUBCPU_SUM: sum(subcpu), H_SUBCPU_PACKED: len(zsubcpu),
    }
    for off, v in fields.items():
        struct.pack_into("<I", hdr, off, v & 0xFFFFFFFF)
    fw[:CODE_START] = hdr
    struct.pack_into("<I", fw, len(fw) - 4, 0)
    struct.pack_into("<I", fw, len(fw) - 4, -checksum(fw) & 0xFFFFFFFF)
    assert check(bytes(fw)) == (main, subcpu), "packed streams do not decode to main/subcpu.bin"
    blocks = sum(1 for _ in _chunks(len(main)))
    used = sum(1 for c in _chunks(len(main)) if c in reuse)
    return bytes(fw), used, blocks - used


# --- SD Writer card files (docs/sdwriter.md) ---
STREAM_SLOT = 0x1000000  # the boot stream slot of the update file, file+0x200: what the updater writes to NAND
SRAM_CODE_LEN = 0x20000  # placeholder: one block
PLACEHOLDER = "PLACEHOLDER - not the camera's values, do not use on a camera"


def par(values: list, minimum: int) -> bytes:
    """A PAR file: one value per line, CRLF. Numbers as hex, strings as they are; the reader ignores lines
    after the minimum, so the note goes there (SDRAM.PAR must stay under 512 bytes)."""
    assert len(values) == minimum
    lines = [v if isinstance(v, str) else f"0x{v:x}" for v in values]
    assert all(len(line) <= 15 for line in lines), "the reader's line buffer is 16 bytes"
    return "".join(f"{line}\r\n" for line in lines + [PLACEHOLDER]).encode("ascii")


def sdwriter_files(fw: bytes) -> dict:
    """SDRAM.PAR, NAND.PAR and DATA.BIN for the SD Writer. DATA.BIN is the real boot stream of `fw`
    plus a placeholder sram code. Both PAR files are made up: the camera's own exist only in its NAND block 0."""
    check(fw)
    sdram = [0xDEAD0000 + i for i in range(36)]  # meaning unknown
    nand = [0xDEAD0000 + i for i in range(33)]
    nand[2] = nand[5] = 0x400                    # entries per block table: one page each (ceil(2 * v / 2048))
    nand[12] = 0x004410E0                        # clock generator value; main writes the same (hypothesis)
    nand[13:22] = [4] * 9                        # NAND timings: small numbers
    nand[24], nand[25], nand[26] = 1, 8, 0       # ECC enable, ECC correction, unknown
    nand[28], nand[29] = "PZ0", "PZ1"            # pin names the SD Writer maps to a dummy word
    nand[30], nand[31], nand[32] = 0, 1, STREAM_SLOT  # glue mode, read bad-block marks, size of the sdram code
    sram = PLACEHOLDER.encode().ljust(SRAM_CODE_LEN, b"\0")
    return {"SDRAM.PAR": par(sdram, 36), "NAND.PAR": par(nand, 33), "DATA.BIN": fw[CODE_START:CODE_START + STREAM_SLOT] + sram}


CARD_FILES = ("SDRAM.PAR", "NAND.PAR", "DATA.BIN")


def write_card(outdir: Path, files: dict) -> list:
    """Write the card files and SHA256SUMS.txt (`sha256sum -c` format): the SD Writer checks nothing (docs/sdwriter.md)."""
    outdir.mkdir(parents=True, exist_ok=True)
    sums = []
    for name, blob in files.items():
        (outdir / name).write_bytes(blob)
        sums.append(f"{hashlib.sha256(blob).hexdigest()}  {name}")
    (outdir / "SHA256SUMS.txt").write_text("\n".join(sums) + "\n")
    return sums


def verify_card(card: Path, fw: bytes | None = None) -> list:
    """Problems with an SD Writer card (empty list = good): every file against SHA256SUMS.txt and, with `fw`,
    the sdram code of DATA.BIN against that update file's boot stream. Run it on the card itself after copying."""
    sums_file = card / "SHA256SUMS.txt"
    if not sums_file.is_file():
        return ["no SHA256SUMS.txt"]
    want = dict(reversed(line.split(None, 1)) for line in sums_file.read_text().splitlines() if line.strip())
    bad = [f"{n}: not in SHA256SUMS.txt" for n in CARD_FILES if n not in want]
    for name, digest in want.items():
        f = card / name
        if not f.is_file():
            bad.append(f"{name}: missing")
        elif hashlib.sha256(f.read_bytes()).hexdigest() != digest:
            bad.append(f"{name}: sha256 differs")
    if fw is not None and (card / "DATA.BIN").is_file():
        check(fw)
        if (card / "DATA.BIN").read_bytes()[:STREAM_SLOT] != fw[CODE_START:CODE_START + STREAM_SLOT]:
            bad.append("DATA.BIN: sdram code is not the boot stream of the update file")
    return bad


def sdwriter(fw: Path, outdir: Path):
    for line in write_card(outdir, sdwriter_files(fw.read_bytes())):
        print(line)
    print("SDRAM.PAR and NAND.PAR hold placeholder values and DATA.BIN a placeholder sram code: for the emulator only")


if __name__ == "__main__":
    args = sys.argv[1:]
    if args[:1] == ["pack"]:
        fw, used, encoded = pack(Path(args[1]), Path(args[3]) if len(args) > 3 else None)
        Path(args[2]).write_bytes(fw)
        print(f"main blocks: {used} reused from the original, {encoded} encoded")
    elif args[:1] == ["sdwriter"]:
        sdwriter(Path(args[2] if len(args) > 2 else Path(__file__).resolve().parent.parent / "download/fwdc232b.bin"), Path(args[1]))
    elif args[:1] == ["verify"]:
        bad = verify_card(Path(args[1]), Path(args[2]).read_bytes() if len(args) > 2 else None)
        print("\n".join(bad) or "card ok")
        sys.exit(1 if bad else 0)
    else:
        unpack(Path(args[-2]), Path(args[-1]))  # "unpack FW OUTDIR" or legacy "FW OUTDIR"
