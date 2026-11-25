"""Zebra-like highlight alert in live view and movie: luma above HIGH blinks (docs/features.md, item 1).

The display block's luminance alarm replaces every main-layer pixel with luma > HIGH by a solid
colour that blinks every 0.5 s. The firmware turns it on in LiveViewMode when the menu's Highlight
Alert is on (setting 0x8e in still live view, 0x1c7 in movie), with HIGH = 254 (only clipped pixels).
This mod replaces the two `ldrb r2` that load 254 with `movw r2, #HIGH`. The shared byte at
0x40d97950 stays, so playback and instant review keep 254. Turn the alert on in the menu as before.
"""
from emu.armenc import movw

HIGH = 235  # 8-bit luma; pixels above it blink (235 = 100 % video level, about 92 % of full scale)

SITES = {0x4052255C: bytes.fromhex("0020d0e5"),   # ldrb r2, [r0]  LiveViewMode display state 1 (0x40522228)
         0x40527260: bytes.fromhex("0020d1e5")}   # ldrb r2, [r1]  LiveViewMode event 7 (0x405270bc)
DISP, HDMI, LCD = 0x200C0000, 0, 1
YWTH, YWHS0, YWBLINK = 0x310, 0x318, 0x328


def apply(fw):
    for addr, old in SITES.items():
        fw.patch(addr, old, movw(2, HIGH))


def verify(emu):
    regs = {}  # the alarm registers of both interfaces; reads return what was written
    for iface in (HDMI, LCD):
        for off in (0x200, *range(YWTH, YWBLINK + 4, 4)):
            addr = DISP + iface * 0x4000 + off
            emu.mmio(addr, read=lambda e, a=addr: regs.get(a, 0), write=lambda e, v, a=addr: regs.__setitem__(a, v))

    def driver(iface):
        drv = emu.alloc(0x40)
        emu.write(drv + 0x14, bytes([iface]))
        return drv
    lcd, hdmi = emu.alloc(0x100), emu.alloc(0x200)
    emu.w32(lcd + 0xA4, driver(LCD))
    emu.w32(hdmi + 0x110, driver(HDMI))
    emu.write(hdmi + 1, bytes([4]))                       # HDMI output mode with a 0.5 s blink at 60 Hz
    screen = emu.alloc(0xA00)                             # ScreenControl; alarm cache +0x80 is empty
    emu.w32(screen + 0x9C4, lcd)
    emu.w32(screen + 0x9C8, hdmi)
    emu.stub(0x4072B028, ret=screen)                      # ScreenControl singleton
    mode = emu.alloc(0x200)                               # LiveViewMode: state 1 (+0x43), shown (+0x58), alert on (+0x104)
    for off in (0x43, 0x58, 0x104):
        emu.write(mode + off, b"\x01")
    emu.call(0x405270BC, mode, 7)                         # -> ScreenControl 0x4072e87c -> both controllers
    for iface in (HDMI, LCD):
        base = DISP + iface * 0x4000
        got = regs.get(base + YWTH), regs.get(base + YWHS0, 0) & 1, regs.get(base + YWBLINK)
        assert got == (HIGH << 8 | 0xFF, 1, 29 << 8 | 29), (iface, [hex(v or 0) for v in got])

    # The other site, in the long display-state function: run its loads alone, returning r2.
    emu.patch(0x40522560, bytes.fromhex("0200a0e1 1eff2fe1"))  # mov r0, r2; bx lr
    assert emu.call(0x40522554) == HIGH
    print(f"    LiveViewMode alarm threshold 254 -> {HIGH}: YWTH = 0x{HIGH << 8 | 0xFF:04x} on HDMI and LCD")
