"""Minimal 8-bit PNG writer and reader (zlib + struct only: the venv has no PIL).

    write(path, w, h, pixels)                 # RGBA, 4 bytes per pixel
    write(path, w, h, pixels, palette)        # indexed: 1 byte per pixel, palette = [(r, g, b, a), ...]
    w, h, pixels, palette = read(path)        # palette is None for a truecolour file (pixels are RGBA then)

The reader takes what image editors write: grey and indexed (1/2/4/8 bit), grey+alpha, RGB and RGBA (8 bit),
any row filter, tRNS transparency; no interlacing, no 16-bit samples.
"""
import struct
import zlib

SIGNATURE = b"\x89PNG\r\n\x1a\n"
GREY, RGB, INDEXED, GREY_ALPHA, RGBA = 0, 2, 3, 4, 6


def _chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def write(path, width, height, pixels, palette=None):
    bpp = 1 if palette else 4
    if len(pixels) != width * height * bpp:
        raise ValueError(f"{path}: {len(pixels)} bytes of pixels for {width}x{height}x{bpp}")
    stride = width * bpp
    rows = b"".join(b"\0" + pixels[y:y + stride] for y in range(0, len(pixels), stride))  # filter 0: none
    out = SIGNATURE + _chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, INDEXED if palette else RGBA, 0, 0, 0))
    if palette:
        out += _chunk(b"PLTE", bytes(c for entry in palette for c in entry[:3]))
        out += _chunk(b"tRNS", bytes(entry[3] for entry in palette))
    with open(path, "wb") as f:
        f.write(out + _chunk(b"IDAT", zlib.compress(rows, 9)) + _chunk(b"IEND", b""))


def _unfilter(raw, height, stride, bpp):
    """Undo the PNG row filters; returns height * stride bytes."""
    out = bytearray()
    prev = bytes(stride)
    for y in range(height):
        kind, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if kind == 1:    # sub
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif kind == 2:  # up
            row = bytearray((a + b) & 0xFF for a, b in zip(row, prev))
        elif kind == 3:  # average
            for i in range(stride):
                row[i] = (row[i] + ((row[i - bpp] if i >= bpp else 0) + prev[i]) // 2) & 0xFF
        elif kind == 4:  # Paeth
            for i in range(stride):
                a, b, c = (row[i - bpp], prev[i], prev[i - bpp]) if i >= bpp else (0, prev[i], 0)
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xFF
        elif kind:
            raise ValueError(f"unknown PNG row filter {kind}")
        out += row
        prev = row
    return bytes(out)


def read(path):
    """Return (width, height, pixels, palette); see the module docstring."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != SIGNATURE:
        raise ValueError(f"{path}: not a PNG file")
    chunks, pos = {}, 8
    while pos < len(data):
        size, kind = struct.unpack_from(">I4s", data, pos)
        chunks[kind] = chunks.get(kind, b"") + data[pos + 8:pos + 8 + size]  # IDAT chunks concatenate
        pos += 12 + size
    width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", chunks[b"IHDR"])
    channels = {GREY: 1, RGB: 3, INDEXED: 1, GREY_ALPHA: 2, RGBA: 4}.get(colour)
    if interlace or not channels or depth > 8 or (depth < 8 and colour not in (GREY, INDEXED)):
        raise ValueError(f"{path}: unsupported PNG (colour type {colour}, {depth} bit, interlace {interlace}); "
                         "save it as 8-bit grey, RGB, RGBA or indexed, not interlaced")
    stride = (width * channels * depth + 7) // 8
    pixels = _unfilter(zlib.decompress(chunks[b"IDAT"]), height, stride, max(1, channels * depth // 8))
    if depth < 8:  # packed grey or index samples, each row padded to a byte
        per_byte, mask = 8 // depth, (1 << depth) - 1
        pixels = bytes((pixels[y * stride + x // per_byte] >> (8 - depth - x % per_byte * depth)) & mask
                       for y in range(height) for x in range(width))
    trns = chunks.get(b"tRNS", b"")
    if colour == INDEXED:
        plte, alpha = chunks[b"PLTE"], trns + b"\xff" * 256
        return width, height, pixels, [(*plte[3 * i:3 * i + 3], alpha[i]) for i in range(len(plte) // 3)]
    rgba = bytearray(b"\xff" * (width * height * 4))
    grey, scale = colour in (GREY, GREY_ALPHA), 255 // ((1 << depth) - 1)
    for k in range(3):
        rgba[k::4] = bytes(v * scale for v in pixels[0 if grey else k::channels])
    if colour in (GREY_ALPHA, RGBA):
        rgba[3::4] = pixels[channels - 1::channels]
    elif trns:  # one fully transparent colour, stored as 16-bit samples
        key = bytes(v * scale for v in trns[1::2]) * (3 if grey else 1)
        for i in range(0, len(rgba), 4):
            if rgba[i:i + 3] == key:
                rgba[i + 3] = 0
    return width, height, bytes(rgba), None
