#!/usr/bin/env python3
"""Pentax KP icon codec (fw 1.31): Icon.bin <-> indexed PNGs. Pure Python, no emulator.

Format, palette and the full replacement procedure: docs/icons.md.

  icons.py build PNG_DIR --out OUT_DIR [--theme N]

`build` re-encodes every PNG_DIR/NNNN.png (NNNN = icon id, same size as the original icon), keeps
the other icons as they are, and writes OUT_DIR/Icon.bin plus, when a stream length changed,
OUT_DIR/main.bin with the patched index table. Export PNGs with `tools/kpemu.py icon all --out DIR`.

Run it as `.venv/bin/python -I tools/icons.py ...`.
"""
import argparse
import functools
import re
import struct
import sys
from collections import namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu import png  # noqa: E402

MAIN_BIN = ROOT / "unpacked/main.bin"
ICON_BIN = ROOT / "unpacked/res/A/Icon/Icon.bin"

# main.bin file offsets (VA - 0x40000000), fw 1.31
INDEX_TABLE = 0xD90970     # (ICON_COUNT + 1) entries; entry 0 is unused and all zero
PALETTE_RGBA = 0xD97954    # 256 x {u32 index, u8 r, g, b, a}
THEME_RGBA = 0xD98154      # 12 themes x 25 x {u8 index, 3 pad, u8 r, g, b, a}
ICON_COUNT = 1239
THEME_COUNT, THEME_ENTRIES = 12, 25
ENTRY = struct.Struct("<IIIIHH")
Entry = namedtuple("Entry", "offset stream_len decoded_size cache_offset width height")

# Limits set by IconDecoder's buffers (allocated at 0x4099c7f8..0x4099c884)
ICON_BIN_MAX = 0x11F813    # buffer for the whole file: exactly the size of the original Icon.bin
STREAM_MAX = 0x54600       # zero-RLE output buffer

# Huffman code of the difference category (JPEG "SSSS"), tables at 0x40d96a62 / 0x40d96a50
CODE_BITS = [1, 5, 5, 4, 4, 4, 4, 4, 3]
CODE = [0b0, 0b10000, 0b10001, 0b1001, 0b1010, 0b1011, 0b1100, 0b1101, 0b111]
WINDOW = 13                # longest symbol: 5 code bits + 8 value bits
PAD_TO = 32                # the Huffman stream encodes w*h pixels rounded up to this; the last pixel repeats


def _tables():
    """decode: 13-bit window -> (bits used, difference); encode: difference + 255 -> (bits, length)."""
    decode, encode = [None] * (1 << WINDOW), [None] * 511
    for cat in range(9):
        for value in range(1 << cat):
            diff = value if value >= (1 << cat) >> 1 else value - (1 << cat) + 1  # JPEG sign rule
            used = CODE_BITS[cat] + cat
            bits = CODE[cat] << cat | value
            encode[diff + 255] = (bits, used)
            first = bits << (WINDOW - used)
            decode[first:first + (1 << (WINDOW - used))] = [(used, diff)] * (1 << (WINDOW - used))
    return decode, encode


DECODE, ENCODE = _tables()


# --- codec ----------------------------------------------------------------------

def rle_decode(data):
    """Stage 1: `00 nn` is a run of nn zero bytes, every other byte is literal."""
    return re.sub(rb"\0(.)", lambda m: bytes(m[1][0]), data, flags=re.S)


def rle_encode(data):
    def run(m):
        full, rest = divmod(len(m[0]), 255)
        return b"\0\xff" * full + (bytes([0, rest]) if rest else b"")
    return re.sub(rb"\0+", run, data)


def huffman_decode(stream, count):
    """Stage 2: `count` pixels; each is the previous pixel plus a Huffman-coded difference."""
    out = bytearray(count)
    acc = nbits = pos = prev = 0
    for i in range(count):
        while nbits < WINDOW:  # past the end the stream reads as its own padding (1 bits)
            acc = (acc & ((1 << nbits) - 1)) << 8 | (stream[pos] if pos < len(stream) else 0xFF)
            pos += 1
            nbits += 8
        used, diff = DECODE[(acc >> (nbits - WINDOW)) & ((1 << WINDOW) - 1)]
        nbits -= used
        out[i] = prev = (prev + diff) & 0xFF
    if pos * 8 - nbits > len(stream) * 8:
        raise ValueError(f"Huffman stream too short for {count} pixels")
    return bytes(out)


def huffman_encode(pixels):
    out = bytearray()
    acc = nbits = prev = 0
    for p in pixels:
        bits, used = ENCODE[p - prev + 255]  # plain difference -255..255, not wrapped to 8 bits
        acc = acc << used | bits
        nbits += used
        prev = p
        if nbits >= 32:
            nbits -= 32
            out += (acc >> nbits).to_bytes(4, "big")
            acc &= (1 << nbits) - 1
    pad = -nbits % 8  # the last byte is filled with 1 bits
    return bytes(out) + ((acc << pad) | ((1 << pad) - 1)).to_bytes((nbits + pad) // 8, "big")


def decode(data, entry):
    """One icon's bytes from Icon.bin -> width*height palette indices."""
    stream = rle_decode(data)
    if len(stream) != entry.stream_len:
        raise ValueError(f"zero-RLE gives {len(stream)} bytes, the index says {entry.stream_len}")
    return huffman_decode(stream, entry.decoded_size)[:entry.width * entry.height]


def encode(pixels):
    """Palette indices -> (bytes for Icon.bin, stream_len for the index table)."""
    stream = huffman_encode(pixels + pixels[-1:] * (-len(pixels) % PAD_TO))
    return rle_encode(stream), len(stream)


# --- firmware tables --------------------------------------------------------------

@functools.cache  # keyed by the main.bin bytes object
def read_index(main):
    """Entries 0..ICON_COUNT; ids start at 1."""
    return [Entry(*ENTRY.unpack_from(main, INDEX_TABLE + ENTRY.size * i)) for i in range(ICON_COUNT + 1)]


def slot(index, icon_bin, icon_id):
    """The bytes of one icon in Icon.bin: up to the nearest stream that starts after it.

    The firmware needs no end: it stops when zero-RLE has produced stream_len bytes.
    """
    start = index[icon_id].offset
    return icon_bin[start:min((e.offset for e in index if e.offset > start), default=len(icon_bin))]


@functools.cache
def palette(main, theme=0):
    """256 (r, g, b, a) entries as drawn with display colour `theme` (0 = "Display Color 1", the default)."""
    if not 0 <= theme < THEME_COUNT:
        raise ValueError(f"theme must be 0..{THEME_COUNT - 1}")
    pal = [tuple(main[PALETTE_RGBA + 8 * i + 4:PALETTE_RGBA + 8 * i + 8]) for i in range(256)]
    for i in range(THEME_ENTRIES):
        at = THEME_RGBA + 8 * (THEME_ENTRIES * theme + i)
        pal[main[at]] = tuple(main[at + 4:at + 8])
    pal[0] = (0, 0, 0, 0)  # the firmware table says alpha 1, but the icon blitter never draws index 0
    return pal


def build(main, icon_bin, replacements, share=False):
    """Replace icons {id: width*height indices}; returns (new Icon.bin, new index table bytes).

    Streams are laid out in id order, as in the original. If that does not fit the firmware's buffer,
    identical streams are stored once (`share`): IconDecode only reads offset and stream_len of an entry.
    """
    index = read_index(main)
    blob, table, offsets = bytearray(), bytearray(ENTRY.size), {}
    for icon_id in range(1, ICON_COUNT + 1):
        entry = index[icon_id]
        data, stream_len = slot(index, icon_bin, icon_id), entry.stream_len
        if icon_id in replacements:
            pixels = replacements[icon_id]
            if len(pixels) != entry.width * entry.height:
                raise ValueError(f"icon {icon_id}: {len(pixels)} pixels, need {entry.width}x{entry.height}")
            data, stream_len = encode(pixels)
            if stream_len > STREAM_MAX:
                raise ValueError(f"icon {icon_id}: stream of {stream_len} bytes overflows the decoder's "
                                 f"{STREAM_MAX}-byte buffer; simplify the image")
        offset = offsets.setdefault(data, len(blob)) if share else len(blob)
        table += ENTRY.pack(offset, stream_len, *entry[2:])
        if offset == len(blob):
            blob += data
    if len(blob) > ICON_BIN_MAX:
        if not share:
            return build(main, icon_bin, replacements, share=True)
        raise ValueError(f"Icon.bin would be {len(blob)} bytes, {len(blob) - ICON_BIN_MAX} more than the "
                         f"firmware's buffer ({ICON_BIN_MAX}); simplify icons (docs/icons.md, Limits)")
    return bytes(blob), bytes(table)


# --- PNG ---------------------------------------------------------------------------

def png_indices(path, main, theme=0, original=None):
    """Read a PNG as palette indices: (width, height, indices, pixels that had no exact palette colour).

    An indexed PNG that still carries a camera palette (any theme) is taken index for index.
    Anything else is matched by colour against `theme`: exact colour first, else the nearest.
    Some colours occur twice in a palette; with `original` (the indices of the icon being replaced)
    a pixel that still has its old colour keeps its old index.
    """
    width, height, pixels, pal = png.read(path)
    if pal and any(pal == palette(main, t)[:len(pal)] for t in range(THEME_COUNT)):
        return width, height, pixels, 0
    if pal:
        pixels = b"".join(bytes(pal[i]) for i in pixels)
    target = palette(main, theme)
    known = {colour: i for i, colour in reversed(list(enumerate(target)))}  # lowest index wins a duplicate
    exact = set(known)
    out, inexact = bytearray(width * height), 0
    if original is None or len(original) != len(out):
        original = bytes(len(out))
    for i in range(width * height):
        colour = tuple(pixels[4 * i:4 * i + 4])
        if not colour[3]:
            colour = target[0]  # fully transparent, whatever its RGB
        if target[original[i]] == colour:
            out[i] = original[i]
            continue
        if colour not in known:
            known[colour] = min(range(1, 256), key=lambda j: sum((a - b) ** 2 for a, b in zip(colour, target[j])))
        out[i] = known[colour]
        inexact += colour not in exact
    return width, height, bytes(out), inexact


def export(path, main, icon_bin, icon_id, theme=0):
    """Write one icon as an indexed PNG; returns its (width, height, indices)."""
    index = read_index(main)
    entry = index[icon_id]
    pixels = decode(slot(index, icon_bin, icon_id), entry)
    png.write(path, entry.width, entry.height, pixels, palette(main, theme))
    return entry.width, entry.height, pixels


# --- contact sheet -------------------------------------------------------------------

SHEET_WIDTH = 1920
SHEET_BG = (0x60, 0x60, 0x60)   # mid grey: white, black and half-transparent glyphs all stay visible
LABEL = (0xFF, 0xFF, 0x00)
GAP, SCALE = 6, 2
DIGITS = ["111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
          "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111"]  # 3x5
LABEL_H = 5 * SCALE + 2


def contact_sheet(icons, pal):
    """icons: [(id, width, height, indices)] -> (width, height, RGBA) grid in id order, each with its id above."""
    # composite every palette colour over the background once, then map whole rows with translate()
    planes = [bytes((c[k] * c[3] + SHEET_BG[k] * (255 - c[3])) // 255 for c in pal) for k in range(3)]
    cells, x, y, row_h = [], GAP, GAP, 0
    for icon_id, w, h, pixels in icons:
        cell_w = max(w, len(str(icon_id)) * 4 * SCALE)
        if x + cell_w + GAP > SHEET_WIDTH and x > GAP:
            x, y, row_h = GAP, y + row_h + GAP, 0
        cells.append((x, y, icon_id, w, h, pixels))
        x += cell_w + GAP
        row_h = max(row_h, LABEL_H + h)
    width, height = max(SHEET_WIDTH, max(c[0] + c[3] for c in cells) + GAP), y + row_h + GAP
    sheet = bytearray(bytes((*SHEET_BG, 255)) * (width * height))
    for x, y, icon_id, w, h, pixels in cells:
        for n, digit in enumerate(str(icon_id)):
            for bit, on in enumerate(DIGITS[int(digit)]):
                for dy in range(SCALE) if on == "1" else ():
                    at = ((y + bit // 3 * SCALE + dy) * width + x + (n * 4 + bit % 3) * SCALE) * 4
                    sheet[at:at + 4 * SCALE] = bytes((*LABEL, 255)) * SCALE
        for row in range(h):
            line = pixels[row * w:(row + 1) * w]
            at = ((y + LABEL_H + row) * width + x) * 4
            for k in range(3):
                sheet[at + k:at + 4 * w:4] = line.translate(planes[k])
    return width, height, bytes(sheet)


# --- CLI -----------------------------------------------------------------------------

def load():
    for path in (MAIN_BIN, ICON_BIN):
        if not path.exists():
            raise SystemExit(f"{path} is missing: run tools/pfw.py <firmware.bin> unpacked")
    return MAIN_BIN.read_bytes(), ICON_BIN.read_bytes()


def build_dir(png_dir, out, theme):
    """The `build` command; raises ValueError on a PNG that cannot be used."""
    main_bin, icon_bin = load()
    index = read_index(main_bin)
    replacements, changed = {}, []
    for path in sorted(png_dir.glob("[0-9][0-9][0-9][0-9].png")):
        icon_id = int(path.stem)
        if not 1 <= icon_id <= ICON_COUNT:
            raise ValueError(f"{path}: icon ids are 1..{ICON_COUNT}")
        entry = index[icon_id]
        original = decode(slot(index, icon_bin, icon_id), entry)
        w, h, pixels, inexact = png_indices(path, main_bin, theme, original)
        if (w, h) != (entry.width, entry.height):
            raise ValueError(f"{path}: is {w}x{h}, icon {icon_id} must stay {entry.width}x{entry.height}")
        if inexact:
            print(f"{path.name}: {inexact} pixels are not palette colours, used the nearest")
        replacements[icon_id] = pixels
        if pixels != original:
            changed.append(icon_id)
    new_bin, table = build(main_bin, icon_bin, replacements)
    out.mkdir(parents=True, exist_ok=True)
    (out / "Icon.bin").write_bytes(new_bin)
    print(f"{len(replacements)} PNGs read, {len(changed)} differ from the firmware: {changed[:20]}"
          + (" ..." if len(changed) > 20 else ""))
    shared = ICON_COUNT - len({ENTRY.unpack_from(table, at)[0] for at in range(ENTRY.size, len(table), ENTRY.size)})
    print(f"{out / 'Icon.bin'}: {len(new_bin)} bytes (limit {ICON_BIN_MAX})"
          + (", identical to the original" if new_bin == icon_bin else "")
          + (f", {shared} duplicate streams stored once to fit" if shared else ""))
    if table == main_bin[INDEX_TABLE:INDEX_TABLE + len(table)]:
        print("index table unchanged: main.bin needs no patch")
    else:
        (out / "main.bin").write_bytes(main_bin[:INDEX_TABLE] + table + main_bin[INDEX_TABLE + len(table):])
        print(f"{out / 'main.bin'}: index table patched at file offset 0x{INDEX_TABLE:x} ({len(table)} bytes)")


def main(argv):
    ap = argparse.ArgumentParser(prog="icons.py", description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="rebuild Icon.bin from PNGs")
    b.add_argument("png_dir", type=Path, help="directory with NNNN.png files (only the icons to replace are needed)")
    b.add_argument("--out", type=Path, required=True, help="output directory")
    b.add_argument("--theme", type=int, default=0, help="palette for PNGs matched by colour (0..11, default 0)")
    opts = ap.parse_args(argv)
    try:
        build_dir(opts.png_dir, opts.out, opts.theme)
    except ValueError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
