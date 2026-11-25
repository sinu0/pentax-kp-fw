"""Ten 32-bit reload timers at 0x2C011000 + 0x10·n (`32bitReloadTimerDriver`; IRQs 128..135, 200, 201).

Per timer: +0 TMCSR control and status, +4 TMR count (read only), +8 TMRLR reload value.
TMCSR: bit 0 TRG (load and start, reads 0), bit 1 CNTE (count enable), bit 2 UF (underflow,
write 0 to clear), bit 3 INTE (interrupt on underflow), bit 4 RELD (reload: periodic),
bits 10..12 CSL clock select. The counter runs down from TMRLR at 27 MHz >> (2·CSL) (inferred:
the CC's elapsed-time driver counts timer 6 at 27 per µs, 0x4003ea38; timer 7 reloads 168750 at
CSL 2 = 100 ms) on the machine clock, so a busy-wait on it ends at the next quantum.
shortcut: SPIN_LIMIT status reads in a row without UF skip the timer ahead to its underflow, because
the CC busy-waits 100 ms on timer 7 (0x40100634) and the poll detector would report it as stuck;
the wait then ends early. Advance the machine clock instead if a driver needs the real delay.
"""
from emu.soc.device import Device, reg

TIMERS = 10
TRG, CNTE, UF, INTE, RELD = 0x01, 0x02, 0x04, 0x08, 0x10
IRQS = [*range(128, 136), 200, 201]
TICKS_PER_MS = 27_000
SPIN_LIMIT = 1000


class Timer32(Device):
    name, base = "timer32", 0x2C011000

    def __init__(self, machine):
        super().__init__(machine)
        self.t0 = [None] * TIMERS    # guest ms when the timer was triggered; None = stopped
        self.acked = [0] * TIMERS    # underflows acknowledged by clearing UF
        self.count = [0] * TIMERS    # TMR while stopped
        self.seq = [0] * TIMERS      # invalidates scheduled interrupts after a reprogram
        self.spins = [0] * TIMERS    # status reads without UF since the last control write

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
        self.spins[n] = 0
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

    def status(self, off):
        n = off >> 4
        if self._underflows(n) <= self.acked[n] and self.t0[n] is not None:
            self.spins[n] += 1
            if self.spins[n] >= SPIN_LIMIT:  # skip ahead to the next underflow
                ticks, rate = self._ticks(n)
                self.t0[n] -= (self.acked[n] + 1) * (self.v[off + 8] + 1) / rate - ticks / rate
                self.spins[n] = 0
                self.seq[n] += 1
                self._schedule(n)
        return self.v[off] | (UF if self._underflows(n) > self.acked[n] else 0)

    def counter(self, off):
        n = off >> 4
        if self.t0[n] is None:
            return self.count[n]
        period = self.v[off + 4] + 1
        ticks = self._ticks(n)[0]
        if not self.v[off - 4] & RELD and ticks >= period:
            return 0
        return period - 1 - ticks % period

    REGS = []
    for n in range(TIMERS):  # a plain loop: a comprehension in a class body cannot see the handlers
        REGS += [*reg(0x10 * n, f"TMCSR{n}", read=status, write=control), *reg(0x10 * n + 4, f"TMR{n}", read=counter),
                 *reg(0x10 * n + 8, f"TMRLR{n}")]
    del n
