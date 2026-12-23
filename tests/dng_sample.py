"""Small DNG files in the KP's layout for tests (with its gap between the raw strip and the preview): IFD0 with a thumbnail, SubIFDs raw (lossless JPEG, 14 bits) and preview."""
import struct

# The KP's own Huffman table: number of codes per length 1..16, then the difference classes
COUNTS = bytes((0, 2, 3, 1, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0))
CLASSES = bytes((8, 9, 7, 5, 6, 4, 3, 2, 1, 0, 10, 11, 12, 13, 14))


def _codes(counts=COUNTS, classes=CLASSES):
    code, n, out = 0, 0, {}
    for length, count in enumerate(counts, 1):
        for _ in range(count):
            out[classes[n]] = (code, length)
            code, n = code + 1, n + 1
        code <<= 1
    return out


def pack_ljpeg(rows, bits=14) -> bytes:
    h, w, codes = len(rows), len(rows[0]), _codes()
    out, acc, cnt, up = bytearray(), 0, 0, [1 << (bits - 1)] * 2
    for row in rows:
        pred = list(up)
        for x, v in enumerate(row):
            diff, pred[x & 1] = v - pred[x & 1], v
            s = abs(diff).bit_length()
            code, length = codes[s]
            acc = (acc << length | code) << s | ((diff - (diff < 0)) & ((1 << s) - 1))
            cnt += length + s
            while cnt >= 8:
                cnt -= 8
                b = acc >> cnt & 0xFF
                out += b"\xff\0" if b == 0xFF else bytes((b,))
            acc &= (1 << cnt) - 1
        up = list(row[:2])
    if cnt:
        b = (acc << (8 - cnt) | (1 << (8 - cnt)) - 1) & 0xFF
        out += b"\xff\0" if b == 0xFF else bytes((b,))
    data = (b"\xff\xd8\xff\xc3" + struct.pack(">HBHHB", 14, bits, h, w // 2, 2) + bytes((0, 0x11, 0, 1, 0x11, 0))
            + b"\xff\xc4" + struct.pack(">HB", 34, 0) + COUNTS + CLASSES + b"\xff\xe0\0\x04\0\0"
            + b"\xff\xda\0\x0a\x02\0\0\x01\0\x01\0\0" + out + b"\xff\xd9")
    return data + bytes(-len(data) % 4)


def make_kp_dng(rows, preview=b"\xff\xd8PREVIEW!\xff\xd9", black=128, white=16254) -> bytes:
    raw, h, w = pack_ljpeg(rows), len(rows), len(rows[0])

    def ifd(tags):
        return struct.pack("<H", len(tags)) + b"".join(
            struct.pack("<HHI", t, ty, n) + (struct.pack("<HH", v, 0) if ty == 3 else struct.pack("<I", v))
            for t, ty, n, v in tags) + bytes(4)
    size = lambda n: 2 + 12 * n + 4  # noqa: E731
    sub1 = 8 + size(8) + 8
    sub2 = sub1 + size(11)
    thumb = sub2 + size(8)
    at = thumb + 12 + 16
    return (b"II*\0" + struct.pack("<I", 8)
            + ifd([(254, 4, 1, 1), (256, 4, 1, 2), (257, 4, 1, 2), (259, 3, 1, 1), (273, 4, 1, thumb), (277, 3, 1, 3),
                   (279, 4, 1, 12), (330, 4, 2, 8 + size(8))])
            + struct.pack("<II", sub1, sub2)
            + ifd([(254, 4, 1, 0), (256, 4, 1, w), (257, 4, 1, h), (258, 3, 1, 14), (259, 3, 1, 7), (262, 3, 1, 32803),
                   (273, 4, 1, at), (277, 3, 1, 1), (279, 4, 1, len(raw)), (50714, 4, 4, thumb + 12), (50717, 4, 1, white)])
            + ifd([(254, 4, 1, 1), (256, 4, 1, w), (257, 4, 1, h), (259, 3, 1, 7), (262, 3, 1, 6), (273, 4, 1, at + len(raw) + 12),
                   (277, 3, 1, 3), (279, 4, 1, len(preview))])
            + bytes(12) + struct.pack("<4I", *[black] * 4) + raw + bytes(12) + preview)


def read_kp_dng(data: bytes, preview=b"\xff\xd8PREVIEW!"):
    """Rows of the raw picture of a file in this layout (the first SubIFD)."""
    sub1 = struct.unpack_from("<I", data, 8 + 2 + 12 * 8 + 4)[0]
    tags = {t: v for t, _ty, _n, v in (struct.unpack_from("<HHII", data, sub1 + 2 + 12 * i)
                                       for i in range(struct.unpack_from("<H", data, sub1)[0]))}
    w, h, off = tags[256], tags[257], tags[273]
    strip = data[off:off + tags[279]]
    scan = strip[strip.index(b"\xff\xda") + 12:strip.rindex(b"\xff\xd9")].replace(b"\xff\0", b"\xff")
    bits, left = int.from_bytes(scan, "big"), 8 * len(scan)
    dht = strip.index(b"\xff\xc4") + 5
    symbols = {(length, code): s for s, (code, length) in _codes(strip[dht:dht + 16], strip[dht + 16:]).items()}
    half = 1 << (strip[strip.index(b"\xff\xc3") + 4] - 1)
    text, at, up, rows = bin(1 << left | bits)[3:], 0, [half, half], []
    for _ in range(h):
        pred, row = list(up), []
        for x in range(w):
            n = 2
            while (n, int(text[at:at + n], 2)) not in symbols:
                n += 1
            s = symbols[n, int(text[at:at + n], 2)]
            at += n
            v = 32768 if s == 16 else int(text[at:at + s] or "0", 2)   # class 16 stands for one value
            at += s & 15
            pred[x & 1] = (pred[x & 1] + (v if not s or v >> (s - 1) else v - (1 << s) + 1)) & 0xFFFF
            row.append(pred[x & 1])
        up = row[:2]
        rows.append(row)
    sub2 = struct.unpack_from("<I", data, struct.unpack_from("<I", data, 8 + 2 + 12 * 7 + 8)[0] + 4)[0]
    assert left - at < 8 and data[struct.unpack_from("<I", data, sub2 + 2 + 12 * 5 + 8)[0]:].startswith(preview), (left, at)
    return rows
