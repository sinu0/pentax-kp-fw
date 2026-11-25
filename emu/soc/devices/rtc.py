"""Real-time clock at 0xD0003000 (0x40315a1c, 0x4031c52c).

+0 control and status: bit 7 ready, bit 6 time valid, bits 4 and 3 busy (always clear here).
The firmware writes 0xd0 to latch the time for reading and 0xc8 to set it, after unlocking with
0x5555 at +0x24 and 0xaaaa at +0x28. +0x10 time: hour bits 16..20, minute 8..13, second 0..5.
+0x14 date: year - 2000 bits 24..30, month - 1 bits 16..19, day - 1 bits 8..12, weekday bits 0..2.
The clock does not run: it reads what was last written, by default 2026-01-01 00:00:00.
"""
from emu.soc.device import Device, reg


class Rtc(Device):
    name, base = "rtc", 0xD0003000

    def status(self, off):
        return self.v[off] & ~0x18 | 0xC0

    REGS = [*reg(0x00, "CTRL", read=status), *reg(0x04, "R4"), *reg(0x10, "TIME"),
            *reg(0x14, "DATE", reset=26 << 24 | 4),  # (inferred) weekday 4 = Thursday with 0 = Sunday
            *reg(0x24, "UNLOCK1"), *reg(0x28, "UNLOCK2")]
