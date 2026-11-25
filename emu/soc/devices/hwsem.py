"""Inter-CPU unit at 0xFFF50000: the hardware locks the two cores share.

16 locks at +0x100 + 0x80·i. A core writes its id (DC 0x4000, CC 0x8000) and reads the
register back: it holds the lock when its id is there (0x40342190). It releases with a
write of 0 followed by `sev`. The firmware does not even try while +0x900 bit 2 is set.
"""
from emu.soc.device import Device, reg

LOCKS = 16


class CpuComm(Device):
    name, base = "cpucomm", 0xFFF50000

    def claim(self, off, value):  # (inferred) a claim sticks only while the lock is free; anyone can release
        if not value or not self.v[off]:
            self.v[off] = value

    REGS = [*reg(0x100, "LOCK", write=claim, count=LOCKS, step=0x80), *reg(0x900, "STATUS")]
