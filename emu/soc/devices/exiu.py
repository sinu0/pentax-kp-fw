"""External interrupt unit at 0xFFF6F000 (`ExternalInterruptDriver`; GIC 172..191, 208..219).
+0x10 request clear, +0x14 level, +0x18 edge (offsets match the Socionext EXIU). Plain storage."""
from emu.soc.device import Device, ignore, reg


class Exiu(Device):
    name, base = "exiu", 0xFFF6F000
    REGS = [*reg(0x00, "MASK"), *reg(0x04, "SRCSEL"), *reg(0x08, "REQSTA"), *reg(0x0C, "RAWREQSTA"),
            *reg(0x10, "REQCLR", write=ignore), *reg(0x14, "LEVEL"), *reg(0x18, "EDGE"), *reg(0x1C, "SIR")]
