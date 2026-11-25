"""GPIO ports at 0xD0002000 (Milbeaut PDR/DDR layout, docs/mmio.md).

Per port n (8 bits; port A is n = 10): PDR data +4n, DDR direction +0x100 (1 = output),
EPCR pin function +0x200, PUDER pull enable +0x300, PUDCR pull direction +0x400.
A pin set as output reads back what was written. An input reads its level from `levels`:
unconnected inputs idle high (the buttons are active low), except the pins the boot decides on,
which follow `machine.board`:
- board_ver: PB4 PB3 PA1 PA0 = version bits 3..0 (`get_board_version` 0x408f66dc);
- boot_pins: P0 bit 5 (shutter full press), PD bit 1 (AF/AE-L) and P9 bit 1 (card door switch); all 0 makes `main`
  jump to the SD Writer (P9 is tested only for board versions above 1). tests/test_soc_sdwriter_entry.py sets
  the three pins one by one through `levels`. P9 bit 2 is the card access LED (the SD Writer blinks it twice).
Lines driven by the external chips idle in their "ready" state: P0 bit 6 (SRIC busy) reads 0.
The mirror and shutter mechanics are at rest (`Mechanical Initialize`, 0x4035b528, then moves nothing):
P3 bit 7 (SWMRDN, mirror down) and P6 bit 2 (SWE0CL) read 0, P4 bit 1 (SWMRUP, mirror up) reads 1.
The CC puts the two mirror switches into its switch block (cc_keys.py; ids 0x25 and 0x24).
"""
from emu.soc.device import Device, reg

PORTS = 32
P0, P3, P6, P9, PA, PB, PD = 0x00, 0x0C, 0x18, 0x24, 0x28, 0x2C, 0x34  # PDR offsets


class Gpio(Device):
    name, base = "gpio", 0xD0002000

    def __init__(self, machine):
        super().__init__(machine)
        ver, boot = machine.board["board_ver"], machine.board["boot_pins"] & 1
        self.levels = {off: 0xFF for off in range(0, 4 * PORTS, 4)}  # PDR offset -> input pin levels
        self.levels[PA] = 0xFC | ver & 3
        self.levels[PB] = 0xE7 | (ver >> 2 & 3) << 3
        self.levels[P0] = 0x9F | boot << 5  # bit 6: SRIC busy (inferred), low = ready (0x40365d08 waits for it)
        self.levels[PD] = 0xFD | boot << 1
        self.levels[P9] = 0xFD | boot << 1
        self.levels[P3], self.levels[P6] = 0x7F, 0xFB  # SWMRDN and SWE0CL closed

    def data(self, off):
        ddr = self.v[off + 0x100]
        return self.v[off] & ddr | self.levels[off] & ~ddr & 0xFF

    REGS = [*reg(0x000, "PDR", read=data, count=PORTS), *reg(0x100, "DDR", count=PORTS),
            *reg(0x200, "EPCR", count=PORTS), *reg(0x300, "PUDER", count=PORTS),
            *reg(0x400, "PUDCR", count=PORTS)]
