"""Peripherals the CC core (CPU1) waits on that no other package models (package D).
See docs/soc.md, "CC core (package D)".

Both are fallback devices: a device that claims the same addresses replaces the rows without
a conflict. No chip is modelled behind the I2C bus: a transfer completes at once and reads 0.
"""
from emu.soc.device import Device, reg
from emu.soc.devices.a9 import PERIPHCLK_HZ, per_core

I2C_INT, I2C_BER = 1, 0x80  # F_I2C BCR: transfer step finished; bus error (the driver writes 1 = "keep")


class CcI2c(Device):
    """I2C master 0x2C013000 (F_I2C layout: BCR +0, BSR +4): the electronic level sensor, address 0x1c.

    ElectronicLevelService spins at 0x400b62ec until BCR.INT after every byte and treats
    BSR bit 4 (no acknowledge) and bit 5 (arbitration lost) as errors, bit 7 as bus busy.
    """
    name, base, fallback = "cc_i2c", 0x2C013000, True

    def control(self, off):
        return self.v[off] & ~I2C_BER | I2C_INT if self.core else 0

    REGS = [*reg(0x00, "BCR", read=control), *reg(0x04, "BSR")]


class GlobalTimer(Device):
    """Cortex-A9 global timer at 0xF8100200 (it belongs in a9.py; it is here because only the CC waits on it).

    The CC's GPTimerDriver uses it two ways: a busy-wait (0x4003bfa4: comparator = count, then
    spin until INTSTATUS) and a periodic interrupt (GIC id 27, comparator + auto-increment) that
    clocks the hot-shoe flash exchange. 100 counts are one microsecond (0x4003c050).
    (inferred) Each core gets its own counter here; on the chip the counter is shared and only the
    comparator is per core. Both cores zero COUNTER, so a shared one would break the other's wait.
    """
    name, base, fallback, IRQ = "a9_global_timer", 0xF8100200, True, 27
    ENABLE, COMPARE, IRQ_ENABLE, AUTO_INC = 1, 2, 4, 8  # CONTROL bits; bits 8..15 are the prescaler

    def __init__(self, machine):
        super().__init__(machine)
        # per core: the count at guest time `t0` (ms); `serial` voids events scheduled before a reprogram
        self.bank = [{"ctrl": 0, "count": 0, "t0": 0.0, "cmp": 0, "inc": 0, "status": 0, "serial": 0} for _ in machine.cpus]

    def _rate(self, t) -> float:
        """Counts per guest millisecond."""
        return PERIPHCLK_HZ / 1000 / ((t["ctrl"] >> 8 & 0xFF) + 1)

    def _count(self, t) -> int:
        if not t["ctrl"] & self.ENABLE:
            return t["count"]
        return t["count"] + int((self.machine.now_ms - t["t0"]) * self._rate(t))

    def _restart(self, core, count):
        """Continue from `count` as of now, and schedule the moment the counter reaches the comparator."""
        t = self.bank[core]
        t["count"], t["t0"] = count, self.machine.now_ms
        t["serial"] += 1
        if t["ctrl"] & self.ENABLE and t["ctrl"] & self.COMPARE:
            self.at(max(t["cmp"] - count, 0) / self._rate(t), lambda serial=t["serial"]: self._match(core, serial))

    def _match(self, core, serial):
        t = self.bank[core]
        if serial != t["serial"]:
            return  # reprogrammed since
        t["status"] = 1
        if t["ctrl"] & self.IRQ_ENABLE:
            self.irq(self.IRQ, core=core)  # a pulse: the handler clears INTSTATUS
        if t["ctrl"] & self.AUTO_INC and t["inc"]:
            t["cmp"] += t["inc"]
            self._restart(core, self._count(t))

    def read_counter(self, off):
        return self._count(self.bank[self.core]) >> (32 if off else 0) & 0xFFFFFFFF

    def counter(self, off, value):
        old = self._count(self.bank[self.core])
        self._restart(self.core, old & 0xFFFFFFFF | value << 32 if off else old & ~0xFFFFFFFF | value)

    def control(self, off, value):
        t = self.bank[self.core]
        count = self._count(t)  # at the old settings
        t["ctrl"] = value
        self._restart(self.core, count)

    def read_compare(self, off):
        return self.bank[self.core]["cmp"] >> (32 if off == 0x14 else 0) & 0xFFFFFFFF

    def compare(self, off, value):
        t = self.bank[self.core]
        t["cmp"] = t["cmp"] & 0xFFFFFFFF | value << 32 if off == 0x14 else t["cmp"] & ~0xFFFFFFFF | value
        self._restart(self.core, self._count(t))

    def increment(self, off, value):
        self.bank[self.core]["inc"] = value

    def ack(self, off, value):
        self.bank[self.core]["status"] &= ~value

    REGS = [*reg(0x00, "COUNTER_LO", read=read_counter, write=counter), *reg(0x04, "COUNTER_HI", read=read_counter, write=counter),
            *reg(0x08, "CONTROL", read=per_core("ctrl"), write=control), *reg(0x0C, "INTSTATUS", read=per_core("status"), write=ack),
            *reg(0x10, "COMPARE_LO", read=read_compare, write=compare), *reg(0x14, "COMPARE_HI", read=read_compare, write=compare),
            *reg(0x18, "AUTO_INC", read=per_core("inc"), write=increment)]
