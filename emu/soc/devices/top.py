"""System control blocks: chip top, clock generator, interconnect remap, and the NAND glue block.

All plain storage except the glue block's handshake. Offsets the firmware is known to use:
- chip top 0xD0000000: +0 bits 28..31 are read as a chip version (0x408f6814);
- clock generator 0xD0001000: +0x34 bit 5 gates the MXIC clock, +0x28 bit 1 the glue block;
- interconnect remap (GPV, `dd_gpv.c`) 0x31000000: `main` writes 0xdb to +0.
"""
from emu.soc.device import Device, reg


class ChipTop(Device):
    name, base = "chip_top", 0xD0000000
    REGS = [*reg(0x00, "R", count=0x40)]


class Clock(Device):
    name, base = "clock", 0xD0001000
    REGS = [*reg(0x00, "R", count=0x40)]


class Gpv(Device):
    name, base = "gpv", 0x31000000
    REGS = [*reg(0x00, "REMAP")]


class NandGlue(Device):
    """Block the NAND driver powers up first (0x40332184): bits 16 and 8 of +0 follow enable bit 0.
    `main` sets +0x40 bit 7. A write to +0x0c (reset) completes the controller's reset at once."""
    name, base = "nand_glue", 0x3F000000

    def ctrl(self, off):
        return self.v[off] | 0x10100 if self.v[off] & 1 else self.v[off] & ~0x10100

    def reset(self, off, value):
        self.v[off] = value
        self.machine.dev["nand"].reset_done()  # the controller's "reset done" status (nandc.py)

    REGS = [*reg(0x00, "CTRL", read=ctrl), *reg(0x08, "CTRL8"), *reg(0x0C, "RESET", write=reset), *reg(0x40, "CTRL40")]
