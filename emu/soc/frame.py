"""The picture the display controller shows, composed from its registers and guest RAM.

    width, height, rgba, colours = render(disp, machine.read)    # disp = machine.dev["disp"]
    save(machine, "out.png")                                     # the LCD picture as it is now

Layers of one interface, bottom to top:
- main ("Vram"): YCbCr 4:2:0, a luma plane and an interleaved CbCr plane at half height (IDT = 4), full-range BT.601;
- OSD 0, then OSD 1: RGBA8888, bytes R G B A in memory (IDT = 0, IPO = 0x03020100), straight alpha,
  255 = opaque. The GUI clears its buffers to 00 00 00 01, which is as good as transparent.
  ScreenLcdController uses OSD 0 as "OsdBack" (black mask, debug grid) and OSD 1 as "OsdMain" (the GUI), hence
  the order; the output's BLDCTL (always 0x1320) is not decoded.
The main layer's luminance alarm (registers +0x310..+0x328, set by ScreenLcdController 0x406c531c):
luma above the high threshold, or below the low one, shows that alarm's colour instead, during the
"on" part of the blink period counted in the interface's vsyncs. YWTH holds the thresholds as
Y << 8 (high in bits 15..0 with the low byte filled, low in bits 31..16), so the firmware's "off"
values 0xffff and 0 never match. The compare direction and the blink fields are inferred.
A layer counts when its trigger runs (an OSD also needs area 0 enabled). While the output is stopped
the picture is black; with FDOEN set it is the forced colour FODATA.

The picture is in input coordinates, 720x480 for the LCD. The controller then scales it to the
panel (640x480, HRSZ1 = 0x908); that is not applied, and neither are the colour matrices.
`python -I emu/soc/frame.py` runs a self-check.
"""
import functools
import itertools
import sys
import zlib
from array import array

LCD = 1
MAIN, OUT, OSD0, OSD1 = 0, 0x1000, 0x2000, 0x3000
TRG, RUNNING = 0x100, 3
IDT = 0x200
MAIN_YCC420, OSD_RGBA8888 = 4, 0                 # the only IDT values the firmware programs
M_ISIZE, M_YSA0, M_CSA0, M_YHGA, M_CHGA = 0x204, 0x210, 0x220, 0x240, 0x250
O_TDSTA, O_ISIZE0, O_SA0, O_HGA0, O_DSTA0, O_AREN = 0x208, 0x400, 0x440, 0x4C0, 0x500, 0x540
FDOEN, FODATA = 0x410, 0x414
YWTH, YWHS0, YWHS1, YWLS0, YWLS1, YWBLINK = 0x310, 0x318, 0x31C, 0x320, 0x324, 0x328
DEFAULT_SIZE = (720, 480)                        # the GUI's size, used while no layer is on
BLACK = 0xFF000000                               # pixels are u32 0xAABBGGRR: R G B A in memory order


def _pair(value):
    return value & 0xFFFF, value >> 16


@functools.lru_cache(maxsize=1 << 16)
def _ycc(y, cb, cr):
    cb -= 128
    cr -= 128
    r, g, b = (min(255, max(0, round(v))) for v in (y + 1.402 * cr, y - 0.344136 * cb - 0.714136 * cr, y + 1.772 * cb))
    return BLACK | b << 16 | g << 8 | r


@functools.lru_cache(maxsize=1 << 16)
def _over(src, dst):
    """Straight-alpha blend of an OSD pixel over an opaque one."""
    a = src >> 24
    if a == 255:
        return src
    out = BLACK
    for shift in (0, 8, 16):
        out |= ((src >> shift & 255) * a + (dst >> shift & 255) * (255 - a) + 127) // 255 << shift
    return out


def layers(disp, iface=LCD):
    """What the interface shows: (forced colour or None, [layer...] bottom to top), or None while the output is stopped.

    A layer is ("main", width, height, luma address, luma pitch, chroma address, chroma pitch, alarm)
    or ("osd", x, y, width, height, address, pitch). `alarm` is None, or 256 pixels by luma: the
    alarm colour, or 0 where the picture shows. Layers in a format not decoded are left out.
    """
    base = iface << 14
    if disp.r(base | OUT | TRG) & 3 != RUNNING:
        return None
    if disp.r(base | OUT | FDOEN) & 1:
        y, cb, cr = disp.r(base | OUT | FODATA).to_bytes(4, "little")[:3]   # Y in the low byte; black in every use seen
        return _ycc(y, cb, cr), []
    out = []
    main = base | MAIN
    if disp.r(main | TRG) & 3 == RUNNING and disp.r(main | IDT) == MAIN_YCC420:
        out.append(("main", *_pair(disp.r(main | M_ISIZE)), disp.r(main | M_YSA0), disp.r(main | M_YHGA),
                    disp.r(main | M_CSA0), disp.r(main | M_CHGA), _alarm(disp, iface)))
    for osd in (base | OSD0, base | OSD1):
        if disp.r(osd | TRG) & 3 == RUNNING and disp.r(osd | O_AREN) & 1 and disp.r(osd | IDT) == OSD_RGBA8888:
            x, y = (a + b for a, b in zip(_pair(disp.r(osd | O_TDSTA)), _pair(disp.r(osd | O_DSTA0))))
            out.append(("osd", x, y, *_pair(disp.r(osd | O_ISIZE0)), disp.r(osd | O_SA0), disp.r(osd | O_HGA0)))
    return None, out


def _alarm(disp, iface):
    """The luminance alarm as it shows now: 256 pixels by luma (colour or 0), or None when nothing is replaced."""
    main = iface << 14 | MAIN
    blink = disp.r(main | YWBLINK)
    on, off = (blink & 0x3F) + 1, (blink >> 8 & 0x3F) + 1   # (inferred) frames shown, frames not shown, minus 1
    if disp.vsyncs[iface] % (on + off) >= on:
        return None
    high, low = disp.r(main | YWTH) & 0xFFFF, disp.r(main | YWTH) >> 16
    pick = [0] * 256
    for enable, colour, hit in ((YWHS0, YWHS1, lambda y: y << 8 > high), (YWLS0, YWLS1, lambda y: y << 8 < low)):
        if disp.r(main | enable) & 1:
            ycc = disp.r(main | enable) >> 24, disp.r(main | colour) >> 8 & 0xFF, disp.r(main | colour) >> 24
            pick = [_ycc(*ycc) if hit(y) else p for y, p in enumerate(pick)]
    return tuple(pick) if any(pick) else None


def _rows(read, layer):
    """The layer's pixel bytes row by row: (luma, CbCr) pairs for main, RGBA rows for an OSD."""
    if layer[0] == "main":
        _, width, height, ya, ypitch, ca, cpitch, _ = layer
        return [(read(ya + row * ypitch, width), read(ca + row // 2 * cpitch, width)) for row in range(height)]
    _, _, _, width, height, addr, pitch = layer
    return [read(addr + row * pitch, 4 * width) for row in range(height)]


def signature(disp, read, iface=LCD):
    """A number that changes when the visible picture changes; None while the output is stopped.
    Ignores ring-buffer RAM addresses/pitches so identical double-buffered live-view frames are not re-rendered."""
    shown = layers(disp, iface)
    if shown is None:
        return None
    meta = (shown[0], [(l[0], l[1], l[2], l[7]) if l[0] == "main" else l[:5] for l in shown[1]])
    crc = zlib.crc32(repr(meta).encode())
    for layer in shown[1]:
        try:
            for row in _rows(read, layer):
                crc = zlib.crc32(b"".join(row) if isinstance(row, tuple) else row, crc)
        except ValueError:   # the layer's address is not RAM (yet)
            pass
    return crc


def render(disp, read, iface=LCD):
    """(width, height, RGBA bytes, number of colours) of the composed picture."""
    forced, shown = layers(disp, iface) or (None, [])
    sizes = [layer[1:3] if layer[0] == "main" else (layer[1] + layer[3], layer[2] + layer[4]) for layer in shown]
    width, height = (max(v) for v in zip(*sizes)) if sizes else DEFAULT_SIZE
    canvas = [BLACK if forced is None else forced] * (width * height)
    for layer in shown:
        try:
            rows = _rows(read, layer)
        except ValueError:
            continue
        if layer[0] == "main":
            for row, (luma, chroma) in enumerate(rows):
                twice = (itertools.chain.from_iterable(zip(c, c)) for c in (chroma[0::2], chroma[1::2]))
                canvas[row * width:row * width + layer[1]] = map(_ycc, luma, *twice)
                if alarm := layer[7]:
                    at = row * width
                    canvas[at:at + layer[1]] = map(lambda y, p: alarm[y] or p, luma, canvas[at:at + layer[1]])
        else:
            x, y, w = layer[1], layer[2], layer[3]
            for row, data in enumerate(rows, y):
                at = row * width + x
                canvas[at:at + w] = map(_over, memoryview(data).cast("I"), canvas[at:at + w])
    pixels = array("I", canvas)
    if sys.byteorder == "big":
        pixels.byteswap()
    return width, height, pixels.tobytes(), len(set(canvas))


def save(machine, path, iface=LCD):
    """Write the picture as it is now to a PNG; returns (width, height, number of colours)."""
    from emu import png
    width, height, pixels, colours = render(machine.dev["disp"], machine.read, iface)
    png.write(path, width, height, pixels)
    return width, height, colours


def _selftest():
    """A 4x2 picture: main layer of one grey, an OSD with a transparent, an opaque and a half pixel per row."""
    ram = bytearray(0x100)
    ram[0x00:0x08] = bytes([100] * 8)                        # luma, 2 rows of 4
    ram[0x10:0x14] = bytes([128] * 4)                        # CbCr for both rows: grey
    osd = bytes([0, 0, 0, 1, 255, 0, 0, 255, 0, 0, 255, 128, 0, 0, 0, 0])
    ram[0x20:0x40] = osd * 2
    regs = {OUT | TRG: 3, MAIN | TRG: 3, MAIN | IDT: 4, MAIN | M_ISIZE: 2 << 16 | 4, MAIN | M_YSA0: 0, MAIN | M_YHGA: 4,
            MAIN | M_CSA0: 0x10, MAIN | M_CHGA: 4, OSD0 | TRG: 3, OSD0 | O_AREN: 1, OSD0 | O_ISIZE0: 2 << 16 | 4,
            OSD0 | O_SA0: 0x20, OSD0 | O_HGA0: 16}

    class Regs:
        vsyncs = [0, 0]

        def r(self, off):
            return regs.get(off - (LCD << 14), 0)

    def read(addr, n):
        return bytes(ram[addr:addr + n])
    width, height, pixels, colours = render(Regs(), read)
    row = bytes([100, 100, 100, 255, 255, 0, 0, 255, 50, 50, 178, 255, 100, 100, 100, 255])
    assert (width, height, colours) == (4, 2, 3) and pixels == row * 2, (width, height, colours, pixels.hex())
    white, blend = bytes([255, 255, 255, 255]), bytes([127, 127, 255, 255])   # blend: the half-blue OSD pixel over white
    regs[MAIN | YWTH], regs[MAIN | YWHS0], regs[MAIN | YWHS1] = 99 << 8 | 0xFF, 0xFF00 << 16 | 1, 0x8000 << 16 | 0x8000
    regs[MAIN | YWBLINK] = 1 << 8 | 1                        # 2 frames on, 2 off
    almost = bytes([254, 254, 254, 255])                     # alpha 1 of the "transparent" OSD pixel
    assert render(Regs(), read)[2] == (almost + row[4:8] + blend + white) * 2   # luma 100 > 99: the main layer is white
    Regs.vsyncs[LCD] = 2
    assert render(Regs(), read)[2] == row * 2
    Regs.vsyncs[LCD], regs[MAIN | YWTH] = 0, 100 << 8 | 0xFF
    assert render(Regs(), read)[2] == row * 2                # not above the threshold
    before = signature(Regs(), read)
    ram[0x24] = 254
    assert signature(Regs(), read) != before
    regs[OUT | FDOEN], regs[OUT | FODATA] = 1, 0x808000
    assert render(Regs(), read)[2:] == (bytes([0, 0, 0, 255]) * (720 * 480), 1)
    regs[OUT | TRG] = 2
    assert signature(Regs(), read) is None and render(Regs(), read)[:2] == DEFAULT_SIZE
    print("frame selftest passed")


if __name__ == "__main__":
    _selftest()
