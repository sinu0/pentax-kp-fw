"""Display controller: two identical interfaces, HDMI at 0x200C0000 and the LCD at 0x200C4000.

Each interface has four 4 KB blocks: main layer (YCbCr picture), output, OSD 0 and OSD 1. The
register names are those of the firmware's own dump (`GUI_lcdreg`, `GUI_hdmireg`), shortened.
Modelled: every register is storage; a trigger reads back "running" or "stopped"; a running
output raises the vsync interrupt at 60 Hz; the interrupt flags are write-1-to-clear; the main
layer's luminance alarm (YW* registers) is drawn by frame.py, blinking by the vsync count. The
picture itself is composed in emu/soc/frame.py from these registers and guest RAM.

At every LCD vsync the composed picture is compared with the last one. A new one that is not a
single colour is logged as `frame N: ...` (so `--until "^frame "` stops there) and written to
the file named by `machine.board["png"]` (`--set png=out.png`), so that file holds the latest frame.
"""
from emu import png
from emu.soc import frame
from emu.soc.device import Device

HDMI, LCD = 0, 1                                  # interface index; its registers start at index << 14
MAIN, OUT, OSD0, OSD1 = 0, 0x1000, 0x2000, 0x3000   # blocks of one interface
BLOCKS = {MAIN: "MAIN", OUT: "OUT", OSD0: "OSD0", OSD1: "OSD1"}
SIZE = 0x8000
IRQ = {HDMI: 77, LCD: 76}                         # attached by ImageInterruptService::Create (0x406fb388)
VSYNC_MS = 1000 / 60

TRG, INTE, INTF = 0x100, 0x110, 0x114             # TRG in every block, the other two in OUT
TRG_START, TRG_RUNNING, TRG_STOPPED = 1, 3, 2     # written 1 = start, 0 or 2 = stop; "running" is read as 3
INT_VSYNC = 1 << 16                               # ScreenControl's listener (0x4072be44) takes bit 16 as vsync
INT_ALL = 0x13131                                 # bits the firmware uses; 0, 4, 5, 8, 12, 13 are never raised here

# offset -> name, from the dump; the comment gives the dump's own label where the name is not obvious
MAIN_REGS = {
    0x000: "RESET", 0x100: "TRG", 0x110: "RPGCTL",     # RPGCTL: take the new parameters in at the next vsync
    0x200: "IDT", 0x204: "ISIZE",                      # input format; width | height << 16
    0x210: "YSA0", 0x214: "YSA1", 0x218: "YSA2", 0x21C: "YSA3",   # luma start address, four banks
    0x220: "CSA0", 0x224: "CSA1", 0x228: "CSA2", 0x22C: "CSA3",   # chroma start address
    0x240: "YHGA", 0x250: "CHGA", 0x260: "IBCTL", 0x264: "ERCV",  # line pitch in bytes; bank control; error recovery
    0x300: "HRSZ0", 0x304: "HRSZ1", 0x308: "VRSZ",     # resize: HRSZ1 = 0x908 scales 720 to the panel's 640
    0x310: "YWTH", 0x318: "YWHS0", 0x31C: "YWHS1", 0x320: "YWLS0", 0x324: "YWLS1", 0x328: "YWBLINK",  # luminance warning
    0x340: "Y2R0", 0x344: "Y2R1", 0x348: "Y2R2", 0x360: "CC0", 0x364: "CC1", 0x368: "CC2",   # colour matrices
    0x400: "DSTA", 0x404: "REVDISP",                   # display start position; mirrored display
}
OSD_REGS = {
    0x000: "RESET", 0x100: "TRG", 0x110: "RPGCTL",
    0x200: "IDT", 0x204: "TISIZE", 0x208: "TDSTA",     # input format; whole input size; its position on the display
    0x210: "IPO", 0x214: "SCCTL", 0x218: "ERCV",       # byte order of the components; plane switch; error recovery
    0x400: "ISIZE0", 0x440: "SA0", 0x4C0: "HGA0", 0x500: "DSTA0",   # area 0: size, address, line pitch, start position
    0x540: "AREN", 0x600: "BLINK",                     # area enable bits
    0x610: "HRSZ0", 0x614: "HRSZ1", 0x618: "VRSZ",
    0x640: "Y2R0", 0x644: "Y2R1", 0x648: "Y2R2", 0x660: "CC0", 0x664: "CC1", 0x668: "CC2", 0x680: "ALP",
}
OUT_REGS = {
    0x000: "RESET", 0x100: "TRG", 0x104: "TOCTL", 0x108: "INTC", 0x110: "INTE", 0x114: "INTF",
    0x118: "AXISTS", 0x120: "RPGCTL",
    0x200: "POLSEL", 0x204: "TSL", 0x208: "VCYC", 0x20C: "HCYC", 0x210: "OVPW", 0x214: "HPW",   # sync timing
    0x218: "VBLK", 0x21C: "HBLK", 0x220: "VDLY", 0x224: "HDLY",
    0x228: "OVSIZE", 0x22C: "OHSIZE", 0x230: "VRFCTL", 0x238: "HRFCTL",   # output size: 640 x 480 on the LCD
    0x400: "DOMD", 0x410: "FDOEN", 0x414: "FODATA",    # FDOEN bit 0: show the colour FODATA instead of the layers
    0x430: "CLBHSIZE", 0x440: "CLBDT0", 0x444: "CLBDT1",
    0x480: "BLDCTL",                                   # (inferred, not in the dump) layer blending; always 0x1320
    0x488: "RGBCTL", 0x490: "R2Y0", 0x494: "R2Y1", 0x498: "R2Y2",
    0x4A0: "YCAL", 0x4A4: "YCLIP", 0x4A8: "CBCAL", 0x4AC: "CBCLIP", 0x4B0: "CRCAL", 0x4B4: "CRCLIP",
    0x4C0: "DOCTL0", 0x4C4: "DOCTL1", 0x4C8: "DOCTL2", 0x4D0: "TRSCODE0", 0x4D4: "TRSCODE1",
    0x500: "GHDSTA", 0x504: "GVDSTA", 0x508: "GLENGTH", 0x50C: "GWIDTH",   # hardware grid lines
    0x510: "GITVL", 0x514: "GNUM", 0x518: "GDCTL", 0x520: "GDISPEN",
}
NAMES = {MAIN: MAIN_REGS, OUT: OUT_REGS, OSD0: OSD_REGS, OSD1: OSD_REGS}


def _name(off):
    block, reg = off & 0x3000, off & 0xFFC
    name = NAMES[block].get(reg, f"{reg:03x}") + (f"+{off & 3}" if off & 3 else "")
    return f"{'LCD' if off >> 14 else 'HDMI'}_{BLOCKS[block]}_{name}"


class Disp(Device):
    name, base = "disp", 0x200C0000

    def __init__(self, machine):
        super().__init__(machine)
        self.mem = bytearray(SIZE)            # the registers, little-endian
        for off in range(TRG, SIZE, 0x1000):
            self.mem[off] = TRG_STOPPED
        self.ticking = [False, False]         # per interface: the vsync event is scheduled
        self.vsyncs = [0, 0]                  # per interface, for the luminance alarm's blink (frame.py)
        self.frames = 0                       # LCD frames logged so far
        self._shown = None                    # frame.signature of the last frame looked at

    def r(self, off) -> int:
        """Register word at `off` from the base, e.g. r(LCD << 14 | OSD0 | 0x440)."""
        return int.from_bytes(self.mem[off:off + 4], "little")

    def _w(self, off, value):
        self.mem[off:off + 4] = value.to_bytes(4, "little")

    # The firmware reads some registers bytewise, so there is a row for every byte address.
    def read(self, off):
        return int.from_bytes(self.mem[off:off + self.size], "little")

    def write(self, off, value):
        iface, block, reg = off >> 14, off & 0x3000, off & 0xFFF
        if reg == TRG:
            running = value & 3 == TRG_START
            self._w(off, value & ~3 | (TRG_RUNNING if running else TRG_STOPPED))
            if block == OUT and running and not self.ticking[iface]:
                self.ticking[iface] = True
                self.at(VSYNC_MS, lambda: self._vsync(iface))
        elif block == OUT and reg == INTF:
            self._flags(iface, self.r(off) & ~value)
        else:
            self.mem[off:off + self.size] = value.to_bytes(self.size, "little")
            if block == OUT and reg == INTE:
                self._flags(iface, self.r(iface << 14 | OUT | INTF))

    def _flags(self, iface, flags):
        out = iface << 14 | OUT
        self._w(out | INTF, flags)
        self.irq(IRQ[iface], int(bool(flags & self.r(out | INTE) & INT_ALL)))

    def _vsync(self, iface):
        out = iface << 14 | OUT
        if self.r(out | TRG) & 3 != TRG_RUNNING:
            self.ticking[iface] = False
            return
        self.at(VSYNC_MS, lambda: self._vsync(iface))
        self.vsyncs[iface] += 1
        self._flags(iface, self.r(out | INTF) | INT_VSYNC)
        if iface == LCD:
            self._frame()

    def _frame(self):
        m = self.machine
        shown = frame.signature(self, m.read)
        if shown is None or shown == self._shown:
            return
        self._shown = shown
        width, height, pixels, colours = frame.render(self, m.read)
        if colours < 2:   # cleared buffers: nothing to look at yet
            return
        self.frames += 1
        path = m.board.get("png")
        if path:
            png.write(path, width, height, pixels)
        m.add_log(f"frame {self.frames}: {width}x{height}, {colours} colours" + (f" -> {path}" if path else ""))


Disp.REGS = [(off, _name(off), 0, Disp.read, Disp.write) for off in range(SIZE)]
