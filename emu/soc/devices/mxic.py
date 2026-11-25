"""MXIC bus arbiter (`im_mxic.c`) at 0x20010000 and its tables at 0x24130000. Plain storage: the
driver read-modify-writes most registers and reads the tables back once (0x4074551e). After a
configuration write it polls +0x24 bit 0 until it is set."""
from emu.soc.device import Device, ignore, reg


class Mxic(Device):
    name, base = "mxic", 0x20010000
    REGS = [*reg(0x24, "READY", reset=1, write=ignore),
            *(row for off in range(0, 0x1000, 4) if off != 0x24 for row in reg(off, f"R{off:03x}"))]


class MxicTables(Device):
    name, base = "mxic_tables", 0x24130000
    REGS = reg(0x00, "T", count=0x1000, step=1)  # written and read bytewise
