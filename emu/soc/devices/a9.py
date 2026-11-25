"""Cortex-A9 MPCore private peripherals at 0xF8100000: SCU, GIC, private timer, watchdog, PL310.

The GIC distributor holds the interrupt state of both GIC devices and is the machine's
interrupt controller: `machine.irq(n)` ends in `GicDist.set_irq` (read it for how lines
behave). It drives `cpu.irq_line`; the core takes the IRQ exception when its CPSR.I allows
(emu/soc/cpu.py).

The timers run on the machine clock. Guest time does not advance inside a slice, so a
busy-wait on COUNTER sees it change only from one quantum to the next.
"""
from emu.soc.device import Device, ignore, reg

LINES = 256      # the firmware hardcodes 8 enable words
SPURIOUS = 1023
# (inferred) timer clock: makes the tick reload of 100499 (+1) exactly 1 ms and the board-version delay 100 us
PERIPHCLK_HZ = 100_500_000


def per_core(key):
    """Read handler of a register kept once per core in `dev.bank`."""
    return lambda dev, off: dev.bank[dev.core][key]


class Scu(Device):
    """Snoop control unit."""
    name, base = "scu", 0xF8100000
    REGS = [*reg(0x00, "CONTROL"), *reg(0x0C, "INVALIDATE", write=ignore)]


class GicDist(Device):
    """GIC distributor. Ids below 32 (SGIs, PPIs) exist once per core; SPIs go to the cores in ICDIPTR."""
    name, base = "gic_dist", 0xF8101000

    def __init__(self, machine):
        super().__init__(machine)
        machine.intc = self
        cores = range(len(machine.cpus))
        self.enabled = [set() for _ in cores]   # per core; an SPI is in every set
        self.pending = [set() for _ in cores]   # per core; an SPI is in the set of each target
        self.active = [[] for _ in cores]       # per core: stack of (id, priority) being handled
        self.prio = [bytearray(LINES) for _ in cores]
        self.target = bytearray(LINES)          # SPI -> bit mask of cores
        self.sgi_from = [{} for _ in cores]     # per core: SGI id -> sending core
        self.raised = set()                     # SPI lines their device holds high
        self.bank = [{"on": 0, "pmr": 0, "bpr": 0} for _ in cores]  # the CPU interface registers (GicCpu)

    # --- interrupt state --------------------------------------------------------

    def set_irq(self, n, level=1, core=None):
        """A device drives line n. Ids below 32 need `core`.

        Raising latches the interrupt and lowering does not take that back, so raise-then-lower
        is a pulse that is delivered once. A level-sensitive SPI (the firmware leaves them all
        level-sensitive) still high at end-of-interrupt is taken again: lower it when the guest
        acknowledges the device.
        """
        if not level:
            self.raised.discard(n)
            return
        if n >= 32:
            self.raised.add(n)
        self._pend(n, core)
        self.update()

    def _pend(self, n, core=None):
        for c, pending in enumerate(self.pending):
            if self.target[n] >> c & 1 if n >= 32 else c == (core or 0):
                pending.add(n)

    def _edge(self, n) -> bool:
        return bool(self.v[0xC00 + n // 16 * 4] >> (n % 16 * 2 + 1) & 1)

    def _best(self, c):
        """The interrupt core c should take now: the most urgent pending one above the mask and what is running."""
        cpu = self.bank[c]
        if not self.v[0x000] & cpu["on"] & 1:
            return None
        prio, limit = self.prio[c], cpu["pmr"]
        if self.active[c]:  # preemption needs a higher group priority; ICCBPR sets where the group ends
            limit = min(limit, self.active[c][-1][1] & 0xFF << (cpu["bpr"] & 7) + 1)
        ready = [n for n in self.pending[c] & self.enabled[c] if prio[n] < limit]
        return min(ready, key=lambda n: (prio[n], n), default=None)

    def update(self):
        for c, cpu in enumerate(self.machine.cpus):
            cpu.irq_line = self._best(c) is not None

    def acknowledge(self, c) -> int:
        n = self._best(c)
        if n is None:
            return SPURIOUS
        for pending in self.pending if n >= 32 else [self.pending[c]]:
            pending.discard(n)
        self.active[c].append((n, self.prio[c][n]))
        self.update()
        return n | self.sgi_from[c].get(n, 0) << 10 if n < 16 else n

    def end(self, c, value):
        n = value & 0x3FF
        for i in reversed(range(len(self.active[c]))):
            if self.active[c][i][0] == n:
                del self.active[c][i]
                break
        if n in self.raised and not self._edge(n):  # still high: pending again
            self._pend(n)
        self.update()

    # --- register handlers ------------------------------------------------------
    # Enable and pending registers: one bit per id, 32 ids per word, set and clear variants 0x80 apart.

    def _ids(self, off, value):
        first = (off & 0x7F) * 8
        return [first + i for i in range(32) if value >> i & 1]

    def _change(self, sets, off, value, add):
        for n in self._ids(off, value):
            for s in sets if n >= 32 else [sets[self.core]]:
                (s.add if add else s.discard)(n)
        self.update()

    def read_enable(self, off):
        return sum(1 << n % 32 for n in self._ids(off, 0xFFFFFFFF) if n in self.enabled[self.core])

    def set_enable(self, off, value):
        self._change(self.enabled, off, value, True)

    def clear_enable(self, off, value):
        self._change(self.enabled, off, value, False)

    def read_pending(self, off):
        return sum(1 << n % 32 for n in self._ids(off, 0xFFFFFFFF) if n in self.pending[self.core])

    def set_pending(self, off, value):
        for n in self._ids(off, value):
            self._pend(n, self.core)
        self.update()

    def clear_pending(self, off, value):
        self._change(self.pending, off, value, False)

    def read_bytes(self, off):  # priorities and targets: one byte per id, read 1 or 4 at a time
        n = off & 0x3FF
        if off < 0x800:
            data = self.prio[self.core][n:n + self.size]
        else:  # the target of an id below 32 is the reading core
            data = bytes(1 << self.core if i < 32 else self.target[i] for i in range(n, min(n + self.size, LINES)))
        return int.from_bytes(data, "little")

    def write_bytes(self, off, value):
        n = off & 0x3FF
        for i, byte in enumerate(value.to_bytes(4, "little")[:min(self.size, LINES - n)], n):
            if off >= 0x800:
                self.target[i] = byte
            else:
                for c in range(len(self.prio)) if i >= 32 else [self.core]:
                    self.prio[c][i] = byte
        self.update()

    def sgi(self, off, value):
        me, mode = self.core, value >> 24 & 3  # mode 0 = the target list, 1 = all other cores, 2 = this core
        for c in range(len(self.pending)):
            if (value >> 16 + c & 1, c != me, c == me, False)[mode]:
                self.sgi_from[c][value & 0xF] = me
                self.pending[c].add(value & 0xF)
        self.update()

    def control(self, off, value):
        self.v[off] = value
        self.update()

    REGS = [
        *reg(0x000, "ICDDCR", write=control),
        *reg(0x004, "ICDICTR", read=lambda dev, off: len(dev.pending) - 1 << 5 | LINES // 32 - 1, write=ignore),
        *reg(0x100, "ICDISER", read=read_enable, write=set_enable, count=LINES // 32),
        *reg(0x180, "ICDICER", read=read_enable, write=clear_enable, count=LINES // 32),
        *reg(0x200, "ICDISPR", read=read_pending, write=set_pending, count=LINES // 32),
        *reg(0x280, "ICDICPR", read=read_pending, write=clear_pending, count=LINES // 32),
        *reg(0x400, "ICDIPR", read=read_bytes, write=write_bytes, count=LINES, step=1),
        *reg(0x800, "ICDIPTR", read=read_bytes, write=write_bytes, count=LINES, step=1),
        *reg(0xC00, "ICDICFR", count=LINES // 16),
        *reg(0xF00, "ICDSGIR", write=sgi),
    ]


class GicCpu(Device):
    """GIC CPU interface, one per core; its state is in the distributor. ICCIAR reads 1023 when
    nothing can be taken (the firmware's GIC init drains it until then)."""
    name, base = "gic_cpu", 0xF8100100

    def _rw(key):
        def read(self, off):
            return self.machine.intc.bank[self.core][key]

        def write(self, off, value):
            self.machine.intc.bank[self.core][key] = value
            self.machine.intc.update()
        return {"read": read, "write": write}

    REGS = [
        *reg(0x00, "ICCICR", **_rw("on")), *reg(0x04, "ICCPMR", **_rw("pmr")), *reg(0x08, "ICCBPR", **_rw("bpr")),
        *reg(0x0C, "ICCIAR", read=lambda dev, off: dev.machine.intc.acknowledge(dev.core), write=ignore),
        *reg(0x10, "ICCEOIR", write=lambda dev, off, value: dev.machine.intc.end(dev.core, value)),
    ]


class PrivateTimer(Device):
    """Private timer, one per core: the firmware's busy-wait delays (0x403152ac starts it, 0x403152e0 polls COUNTER)."""
    name, base, IRQ = "a9_timer", 0xF8100600, 29
    ENABLE, RELOAD, IRQ_ENABLE = 1, 2, 4  # CONTROL bits; bits 8..15 are the prescaler

    def __init__(self, machine):
        super().__init__(machine)
        # per core: LOAD, CONTROL, INTSTATUS, the count at guest time `t0` (ms), and a serial that voids older events
        self.bank = [{"load": 0, "ctrl": 0, "status": 0, "count": 0, "t0": 0.0, "serial": 0} for _ in machine.cpus]

    def _rate(self, t) -> float:
        """Counts per guest millisecond."""
        return PERIPHCLK_HZ / 1000 / ((t["ctrl"] >> 8 & 0xFF) + 1)

    def _count(self, t) -> int:
        if not t["ctrl"] & self.ENABLE:
            return t["count"]
        gone = int((self.machine.now_ms - t["t0"]) * self._rate(t))
        if gone <= t["count"]:
            return t["count"] - gone
        return t["load"] - (gone - t["count"] - 1) % (t["load"] + 1) if t["ctrl"] & self.RELOAD else 0

    def _start(self, core, count):
        """Count down from `count` as of now, and schedule the moment it passes zero."""
        t = self.bank[core]
        t["count"], t["t0"] = count, self.machine.now_ms
        t["serial"] += 1
        if t["ctrl"] & self.ENABLE:
            self.at((count + 1) / self._rate(t), lambda serial=t["serial"]: self._expire(core, serial))

    def _expire(self, core, serial):
        t = self.bank[core]
        if serial != t["serial"]:
            return  # reprogrammed since
        t["status"] = 1
        if t["ctrl"] & self.IRQ_ENABLE:
            self.irq(self.IRQ, core=core)  # edge-triggered: nothing to lower
        if t["ctrl"] & self.RELOAD:
            self._start(core, t["load"])
        else:
            t["count"] = 0

    def load(self, off, value):
        self.bank[self.core]["load"] = value
        self._start(self.core, value)

    def read_counter(self, off):
        return self._count(self.bank[self.core])

    def counter(self, off, value):
        self._start(self.core, value)

    def control(self, off, value):
        t = self.bank[self.core]
        count = self._count(t)  # at the old settings
        t["ctrl"] = value
        self._start(self.core, count)

    def ack(self, off, value):
        self.bank[self.core]["status"] &= ~value

    REGS = [*reg(0x00, "LOAD", read=per_core("load"), write=load), *reg(0x04, "COUNTER", read=read_counter, write=counter),
            *reg(0x08, "CONTROL", read=per_core("ctrl"), write=control),
            *reg(0x0C, "INTSTATUS", read=per_core("status"), write=ack)]


class Watchdog(PrivateTimer):
    """Private watchdog in timer mode: the kernel tick of each core (GIC id 30, 1 ms)."""
    name, base, IRQ = "a9_watchdog", 0xF8100620, 30


class Pl310(Device):
    """PL310 L2 cache controller. Maintenance operations complete at once (the register reads 0)."""
    name, base = "pl310", 0xF8102000
    REGS = [*reg(0x100, "CONTROL"), *reg(0x104, "AUX_CONTROL"), *reg(0x730, "CACHE_SYNC", write=ignore),
            *reg(0x77C, "INV_WAY", write=ignore), *reg(0x7B0, "CLEAN_LINE_PA", write=ignore),
            *reg(0x7BC, "CLEAN_INV_WAY", write=ignore), *reg(0x7FC, "CLEAN_WAY", write=ignore),
            *reg(0xC00, "FILTER_START"), *reg(0xC04, "FILTER_END")]
