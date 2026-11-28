"""Ten 32-bit reload timers at 0x2C011000 + 0x10·n (`32bitReloadTimerDriver`; IRQs 128..135, 200, 201).

Per timer: +0 TMCSR control and status, +4 TMR count (read only), +8 TMRLR reload value.
TMCSR: bit 0 TRG (load and start, reads 0), bit 1 CNTE (count enable), bit 2 UF (underflow,
write 0 to clear), bit 3 INTE (interrupt on underflow), bit 4 RELD (reload: periodic),
bits 10..12 CSL clock select. The counter runs down from TMRLR at 27 MHz >> (2·CSL) (inferred:
the CC's elapsed-time driver counts timer 6 at 27 per µs, 0x4003ea38; timer 7 reloads 168750 at
CSL 2 = 100 ms) on the machine clock, so a busy-wait on it ends at the next quantum.
SPIN_LIMIT status reads in a row without UF park the reading core until the next underflow
(`Machine.park`): the CC busy-waits on one-shots (`FUN_4003c908`, 100 ms on timer 7), and spinning
there cost most of a 2-core run. The wait keeps its real length; an interrupt wakes the core early, and
its next reads poll again (spins restart) so the loop sees what the interrupt changed (the CC's ack wait FUN_400af08c).
Within one quantum the machine clock stands still, so a core that reads one counter (TMR) SPIN_READS
times in a quantum spins until the next one: its slice ends there (the CC's WaitFlashCom polls TMR6).
shortcut: a loop bounded by its iteration count rather than by the time would run fewer iterations per
quantum; status (UF) polls are left out for that reason (the DC's mechanics loop at 0x40447048 is one).
"""
from emu.soc.device import Device, reg

TIMERS = 10
TRG, CNTE, UF, INTE, RELD = 0x01, 0x02, 0x04, 0x08, 0x10
IRQS = [*range(128, 136), 200, 201]
TICKS_PER_MS = 27_000
SPIN_LIMIT = 16
SPIN_READS = 64


class Timer32(Device):
    name, base = "timer32", 0x2C011000

    def __init__(self, machine):
        super().__init__(machine)
        self.t0 = [None] * TIMERS    # guest ms when the timer was triggered; None = stopped
        self.acked = [0] * TIMERS    # underflows acknowledged by clearing UF
        self.count = [0] * TIMERS    # TMR while stopped
        self.seq = [0] * TIMERS      # invalidates scheduled interrupts after a reprogram
        self.spins = [0] * TIMERS    # status reads without UF since the last control write or an early wake
        self.wake = [0.0] * TIMERS   # guest ms the last park on this timer was to end
        self.polled, self.reads = None, 0  # (core, timer, guest time) of the last read, and its count
        self.last = [-1] * TIMERS    # ticks at the last TMR read

    def _ticks(self, n):
        rate = TICKS_PER_MS >> 2 * (self.v[0x10 * n] >> 10 & 7)
        return int((self.machine.now_ms - self.t0[n]) * rate), rate

    def _underflows(self, n):
        if self.t0[n] is None:
            return self.acked[n]
        period = self.v[0x10 * n + 8] + 1
        under = self._ticks(n)[0] // period
        return under if self.v[0x10 * n] & RELD else min(under, 1)

    def control(self, off, value):
        n = off >> 4
        if value & CNTE and value & TRG:
            self.t0[n], self.acked[n] = self.machine.now_ms, 0
        elif not value & CNTE and self.t0[n] is not None:
            self.count[n], self.acked[n], self.t0[n] = self.counter(off + 4), self._underflows(n), None
        if not value & UF:
            self.acked[n] = self._underflows(n)
        self.v[off] = value & ~(TRG | UF)
        self.spins[n], self.wake[n] = 0, 0.0
        self.polled = None
        if value & TRG:
            self.last[n] = -1
        self.irq(IRQS[n], 0)
        self.seq[n] += 1
        self._schedule(n)

    def _schedule(self, n):
        """With INTE on, raise the line at the next underflow; clearing UF lowers it (control)."""
        csr = self.v[0x10 * n]
        if self.t0[n] is None or not csr & INTE or not csr & RELD and self.acked[n]:  # a one-shot fires once
            return
        if self._underflows(n) > self.acked[n]:
            self.irq(IRQS[n])
            return
        ticks, rate = self._ticks(n)
        period = self.v[0x10 * n + 8] + 1
        wait = (period * (self.acked[n] + 1) - ticks) / rate
        seq = self.seq[n]
        self.at(max(wait, 1 / rate), lambda: seq == self.seq[n] and self._schedule(n))

    def _poll(self, n):
        key = (self.core, n, self.machine.now_ms)
        if key != self.polled:
            self.polled, self.reads = key, 0
        self.reads += 1
        if self.reads == SPIN_READS:
            self.machine.yield_core()

    def status(self, off):
        n = off >> 4
        if self._underflows(n) <= self.acked[n] and self.t0[n] is not None:
            if self.machine.now_ms < self.wake[n]:  # an interrupt ended the park early: let the loop re-check its exit
                self.spins[n], self.wake[n] = 0, 0.0
            self.spins[n] += 1
            if self.spins[n] >= SPIN_LIMIT:  # sleep until the next underflow
                ticks, rate = self._ticks(n)
                ms = max((self.acked[n] + 1) * (self.v[off + 8] + 1) - ticks, 1) / rate
                self.wake[n] = self.machine.now_ms + ms
                self.machine.park(ms)
        return self.v[off] | (UF if self._underflows(n) > self.acked[n] else 0)

    def counter(self, off):
        n = off >> 4
        self._poll(n)
        if self.t0[n] is None:
            return self.count[n]
        period = self.v[off + 4] + 1
        # two reads never return the same count: the CC's elapsed time (0x40048e6c) takes equal counts as a full wrap
        ticks = self.last[n] = max(self._ticks(n)[0], self.last[n] + 1)
        if not self.v[off - 4] & RELD and ticks >= period:
            return 0
        return period - 1 - ticks % period

    REGS = []
    for n in range(TIMERS):  # a plain loop: a comprehension in a class body cannot see the handlers
        REGS += [*reg(0x10 * n, f"TMCSR{n}", read=status, write=control), *reg(0x10 * n + 4, f"TMR{n}", read=counter),
                 *reg(0x10 * n + 8, f"TMRLR{n}")]
    del n
