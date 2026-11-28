"""Reload timers: periodic IRQs, one-shot underflow and the busy-wait skip."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))  # -I keeps the repo root off sys.path
from emu.soc.machine import Machine
m = Machine(stubs=[])
t = m.dev["timer32"]
fired = []
m.intc.set_irq = lambda n, level=1, core=None: fired.append((round(m.now_ms, 3), n, level))
B = 0x60
t.v[B + 8] = 27000 - 1                       # 1 ms period at CSL 0
t.control(B, 0x1B)                           # TRG|CNTE|INTE|RELD
assert t.status(B) & 4 == 0 and t.counter(B + 4) == 26999
m.at(0.5, lambda: fired.append(("mid", t.counter(B + 4))))
m.run(ms=1.2)
assert ("mid", 13499) in fired, fired
assert (1.0, 134, 1) in fired, fired
assert t.status(B) & 4
t.control(B, 0x1B & ~1)                      # clear UF, keep running
assert not t.status(B) & 4
m.run(ms=1.0)
assert (2.0, 134, 1) in fired, fired
# one-shot, no interrupt: UF once, counter stays 0
t.v[0x88] = 269
t.control(0x80, 0x3)
m.run(ms=0.1)
assert t.status(0x80) & 4 and t.counter(0x84) == 0
print("timer32 ok", fired)
# busy-wait on a 100 ms one-shot: after SPIN_LIMIT status reads the reading core sleeps until the underflow
from emu.soc.devices.timer32 import SPIN_LIMIT
cpu = m.cpus[0]
t.v[0x78] = 168749
t.control(0x70, 0x803)
start = m.now_ms
m._running = cpu
reads = [t.status(0x70) & 4 for _ in range(SPIN_LIMIT)]
m._running = None
assert not any(reads) and cpu.asleep, reads[-3:]
m.run(ms=99.0)
assert cpu.asleep and not t.status(0x70) & 4
m.run(ms=1.5)
assert not cpu.asleep and t.status(0x70) & 4, (m.now_ms - start)
print("spin ok")
# an interrupt ends the park early: the next reads poll again (the loop re-checks its exit) before parking again
t.control(0x70, 0x803)
m._running = cpu
[t.status(0x70) for _ in range(SPIN_LIMIT)]
m._running = None
m.run(ms=10.0)
assert cpu.asleep
cpu.asleep = False                           # what cpu.run does on irq_line
m._running = cpu
reads = [t.status(0x70) & 4 for _ in range(SPIN_LIMIT - 1)]
assert not any(reads) and not cpu.asleep
t.status(0x70)
m._running = None
assert cpu.asleep
print("early wake ok")
