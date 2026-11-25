"""SD host controller at 0x36000000, SDHCI register layout. No card answers here: stubs/files.py marks
the card initialized at the driver (`SdMemoryDriver`), so with all stubs no SD command reaches this block.

+0x2c is the word of clock control (bits 0..15), timeout control and software reset (bits 24..26):
bit 1 "internal clock stable" follows bit 0 "internal clock enable", and a reset completes at once.
"""
from emu.soc.device import Device, ignore, reg

RESETS = 0x07000000


class SdHost(Device):
    name, base = "sdhci", 0x36000000

    def clock(self, off):
        return self.v[off] & ~2 | (self.v[off] & 1) << 1

    def control(self, off, value):
        self.v[off] = value & ~RESETS

    # PRESENT_STATE: bit 17 card state stable, bit 19 write-protect pin; bit 16 (card inserted) clear
    REGS = [*reg(0x24, "PRESENT_STATE", reset=0x000A0000, write=ignore),
            *reg(0x2C, "CLOCK_CTRL", read=clock, write=control)]
