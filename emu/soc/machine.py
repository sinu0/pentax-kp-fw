"""The level-2 machine: shared RAM, the MMIO bus, a virtual clock and one `Cpu` per core.

    m = Machine(cores=1)
    print(m.run(ms=1000))          # -> stop reason; its first word is the kind (see `run`)
    print("\n".join(m.log))

Time is counted in executed guest instructions: `mips` million of them make one guest second.
The cores take turns in quanta of QUANTUM instructions; a quantum is cut short at the next
scheduled event, so `at()` callbacks run on time. A core in `wfi` is skipped, and when every
core waits the clock jumps to the next event. Nothing reads the host clock: a run is repeatable.
"""
import bisect
import ctypes
import hashlib
import heapq
import mmap
import re
import struct
from pathlib import Path

from emu.core import KNOWN, LOAD_BASE, MMIO, ROOT, load_symbols
from emu.soc import romboot, stubs as stub_files
from emu.soc.cpu import Cpu
from emu.soc.device import Bus, load_devices
from emu.soc.devices import nandc

BOARD = {
    "board_ver": 4,  # (inferred) strap pins PB4 PB3 PA1 PA0; 0..3 select bring-up pin setups, a production KP's value is unknown
    "boot_pins": 1,  # level of the buttons on P0 bit 5 and PD bit 1; 0 = both held: main jumps to the SD Writer
    "mips": 100,     # million guest instructions per guest second
    "boot": "",      # "nand": load main from the NAND model like the boot ROM would (emu/soc/romboot.py); else from main.bin
}
LOW_RAM = (0x01000000, 0x00100000)    # page table, vectors, exception stacks
MAIN_RAM = (LOAD_BASE, 0x40000000)    # 1 GB; main.bin is loaded at its start
RAM_ALIAS = (0xC0000000, 0x10000000)  # (inferred) the first 256 MB of main RAM again
QUANTUM = 20_000                      # instructions a core runs before the next one gets its turn
SYSTEM_TIME = 0x410120C8              # u64, milliseconds: the DC kernel's tick counter
SYM_MAX_OFFSET = 0x1000               # the symbol file is sparse: further than this from a symbol, show plain hex

# Log tap: firmware functions whose text goes to `Machine.log` until the UART model prints it.
# name -> index of the format argument. The asserts need no tap of their own: they print through Log.
LOG_TAPS = {"Log": 2, "Log2": 2, "printf": 0}
FORMAT = re.compile(r"%([-+ #0]*)(\d*)(\.\d+)?(hh|h|ll|l|z)?([diuxXcspfge%])")


class Machine:
    def __init__(self, root="unpacked", cores=1, mips=None, board=None, stubs=None):
        """`root`: directory with main.bin (and res/). `stubs`: names from emu/soc/stubs/ to install; None = all."""
        self.root = Path(root)
        if not (self.root / "main.bin").exists() and not self.root.is_absolute():
            self.root = ROOT / root
        if not (self.root / "main.bin").exists():
            raise SystemExit(f"{self.root / 'main.bin'} is missing: run tools/pfw.py <firmware.bin> unpacked")
        self.board = {**BOARD, **(board or {})}
        if mips:
            self.board["mips"] = mips
        self.ipms = self.board["mips"] * 1000  # instructions per guest millisecond
        self.log: list[str] = []
        self.echo = False   # print log lines as they appear
        self.intc = None    # interrupt controller: the device that implements set_irq (the GIC distributor)
        self._insns = 0     # the clock
        self._events = []   # heap of (due instruction count, sequence number, fn)
        self._seq = 0
        self._stop = None
        self._running = None
        self._pattern = None
        self.symbols, self._names = load_symbols()
        self._addrs = sorted(self._names)

        # private mapping: pages the guest never wrote stay unallocated, also when state_hash reads them
        self._buffers = [mmap.mmap(-1, size, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS) for _, size in (LOW_RAM, MAIN_RAM)]
        low, main = (ctypes.addressof(ctypes.c_char.from_buffer(b)) for b in self._buffers)
        self.ram = [(*LOW_RAM, low), (*MAIN_RAM, main), (*RAM_ALIAS, main)]  # (base, size, host pointer)
        self._mem = [(LOW_RAM, self._buffers[0]), (MAIN_RAM, self._buffers[1]), (RAM_ALIAS, self._buffers[1])]
        self.mmio = MMIO
        self.flash = nandc.flash_from_board(self.board)  # the raw NAND model: the SD Writer fills it, the boot ROM model reads it
        if self.board["boot"] == "nand":  # before any tap: taps read the code
            self.write(LOAD_BASE, romboot.rom_nand_boot(self.flash))
        else:
            self.write(LOAD_BASE, (self.root / "main.bin").read_bytes())

        self.bus = Bus(self)
        self.cpus = [Cpu(self, i) for i in range(cores)]
        self.dev = load_devices(self)  # name -> device
        for name, fmt_arg in LOG_TAPS.items():
            self.cpus[0].tap(KNOWN[name], lambda cpu, name=name, i=fmt_arg: self._tap_log(cpu, name, i))
        self.stubs = stub_files.install(self, stubs)  # names installed

    # --- memory -----------------------------------------------------------------

    def _span(self, addr, n):
        for (base, size), buf in self._mem:
            if base <= addr and addr + n <= base + size:
                return buf, addr - base
        raise ValueError(f"0x{addr:08x}+0x{n:x} is not RAM")

    def read(self, addr, n) -> bytes:
        buf, off = self._span(addr, n)
        return buf[off:off + n]

    def write(self, addr, data):
        """Write RAM. Code a core has already executed keeps running from its translation: patch before `run`."""
        buf, off = self._span(addr, len(data))
        buf[off:off + len(data)] = bytes(data)

    def r32(self, addr) -> int:
        return struct.unpack("<I", self.read(addr, 4))[0]

    def cstr(self, addr) -> str:
        buf, off = self._span(addr, 1)
        return buf[off:buf.find(b"\0", off)].decode("latin-1")

    def state_hash(self) -> str:
        """SHA-1 of the clock, every core's registers and all RAM. Equal after equal sequences of `run` calls."""
        h = hashlib.sha1(struct.pack("<Q", self._insns))
        for cpu in self.cpus:
            names = [f"r{i}" for i in range(13)] + ["sp", "lr", "pc", "cpsr"]
            h.update(struct.pack("<17I", *(cpu.reg(name) for name in names)))
        for buf in self._buffers:
            h.update(buf)
        return h.hexdigest()

    # --- symbols ----------------------------------------------------------------

    def sym(self, addr) -> str:
        """Nearest preceding symbol as "name+0x.. (0xaddr)", or plain hex when none is close."""
        i = bisect.bisect_right(self._addrs, addr) - 1
        if i < 0 or addr - self._addrs[i] >= SYM_MAX_OFFSET:
            return f"0x{addr:08x}"
        off = addr - self._addrs[i]
        return self._names[self._addrs[i]] + (f"+0x{off:x}" if off else "") + f" (0x{addr:08x})"

    # --- time, events, interrupts -----------------------------------------------

    @property
    def now_ms(self) -> float:
        """Guest time. Inside an `at` callback it is the time the callback was scheduled for."""
        return self._insns / self.ipms

    def at(self, ms, fn):
        """Call fn() after `ms` of guest time. From inside a running slice it may fire up to one quantum late."""
        self._seq += 1
        heapq.heappush(self._events, (self._insns + round(ms * self.ipms), self._seq, fn))

    def irq(self, n, level=1, core=None):
        """Drive interrupt line n (GIC id). Ids below 32 are per core and need `core`."""
        self.intc.set_irq(n, level, core)

    def _fire(self):
        while self._events and self._events[0][0] <= self._insns:
            due, _, fn = heapq.heappop(self._events)
            # The callback sees its own due time, so a periodic device that reschedules itself does not drift.
            late, self._insns = self._insns, due
            fn()
            self._insns = late

    # --- running ----------------------------------------------------------------

    @property
    def stopping(self) -> bool:
        return self._stop is not None

    def stop(self, reason):
        """End the current `run` with this reason (the first one wins). For devices, stubs and taps."""
        if self._stop is None:
            self._stop = reason
        if self._running:
            self._running.uc.emu_stop()

    def yield_core(self):
        """End the running core's slice: it waits for something that cannot change before the next quantum."""
        if self._running:
            self._running.uc.emu_stop()

    def park(self, ms):
        """Let the running core sleep `ms` of guest time instead of spinning: a busy-wait whose end is known."""
        cpu = self._running
        if cpu is None or cpu.irq_line:
            return
        cpu.asleep = True
        token = self._seq + 1  # the seq `at` gives this wake-up; an older wake-up must not end a newer park
        cpu._park = token
        self.at(ms, lambda: cpu._park == token and setattr(cpu, "asleep", False))
        cpu.uc.emu_stop()

    def run(self, ms=None, until=None) -> str:
        """Run until a stop condition and return the reason. Its first word is the kind:

        time   `ms` of guest time passed
        idle   until="idle": every core waits in wfi and no interrupt is pending
        log    until=<regex>: a new log line matches
        pc     until=<int>: a core is about to execute that address
        poll   a core keeps reading the same value from one register (see emu/soc/device.py)
        fault  CPU exception or invalid memory access; the report follows on the next lines
        halt   every core waits in wfi and no event is scheduled: nothing can ever happen
        Devices, stubs and taps can add their own through `stop`. A run can be continued with another `run`.
        """
        self._stop = None
        deadline = None if ms is None else self._insns + round(ms * self.ipms)
        hook = None
        if isinstance(until, int):
            def hook(cpu):
                self.stop(f"pc: cpu{cpu.index} reached {self.sym(until)}")
            for cpu in self.cpus:
                cpu.tap(until, hook)
        elif until not in (None, "idle"):
            self._pattern = re.compile(until)
        try:
            while self._stop is None:
                self._fire()
                if self._stop is not None:  # an event callback ended the run
                    break
                busy = [cpu for cpu in self.cpus if not (cpu.halted or cpu.asleep) or cpu.irq_line]
                due = self._events[0][0] if self._events else None
                limit = min((t for t in (due, deadline) if t is not None), default=None)
                if deadline is not None and self._insns >= deadline:
                    self.stop(f"time: {ms} ms passed, guest time {self.now_ms:.3f} ms")
                elif busy:
                    n = QUANTUM if limit is None else min(QUANTUM, limit - self._insns)
                    for cpu in busy:
                        self._running = cpu
                        cpu.run(n)
                        self._running = None
                        if self._stop is not None:
                            break
                    self._insns += n
                elif until == "idle" and not any(cpu.asleep for cpu in self.cpus):
                    self.stop("idle: every core waits in wfi")
                elif limit is None:
                    self.stop("halt: every core waits in wfi and no event is scheduled")
                else:
                    self._insns = limit
        finally:
            self._pattern = None
            if hook:
                for cpu in self.cpus:
                    cpu.untap(until, hook)
        return self._stop

    # --- log tap ----------------------------------------------------------------

    def add_log(self, text):
        """Append a line to `log`; echoes it and ends a `run(until=<regex>)` that it matches."""
        self.log.append(text)
        if self.echo:
            print(f"{self.now_ms:10.3f}  {text}", flush=True)
        if self._pattern and self._pattern.search(text):
            self.stop(f"log: {text}")

    def _tap_log(self, cpu, name, fmt_arg):
        """Log(level, category, fmt, ...) or printf(fmt, ...) was called: record what it would print.
        The firmware's own level filter is not applied, so this shows more than the UART would."""
        fmt = self._text(cpu.arg(fmt_arg))
        try:
            text = self._format(fmt, cpu, fmt_arg + 1)
        except (ValueError, TypeError, struct.error):  # a conversion Python's % does not take
            text = fmt + " | " + " ".join(f"{cpu.arg(fmt_arg + 1 + i):x}" for i in range(4))
        if text := text.rstrip():
            self.add_log(text if name == "printf" else f"{name}({cpu.arg(0)},{cpu.arg(1)}) {text}")

    def _text(self, addr) -> str:
        try:
            return self.cstr(addr)
        except ValueError:  # not a RAM pointer
            return f"<0x{addr:x}>"

    def _format(self, fmt, cpu, i) -> str:
        """C printf formatting on the host; the varargs start at argument i."""
        def word():
            nonlocal i
            i += 1
            return cpu.arg(i - 1)

        def pair():  # 64-bit varargs are aligned to an even argument index (AAPCS)
            nonlocal i
            i += i & 1
            return word() | word() << 32

        def one(m):
            flags, width, prec, length, conv = m.groups()
            if conv == "%":
                return "%"
            if conv in "fge":
                return f"%{flags}{width}{prec or ''}{conv}" % struct.unpack("<d", struct.pack("<Q", pair()))
            if conv == "s":
                return f"%{flags}{width}{prec or ''}s" % self._text(word())
            if conv == "c":
                return chr(word() & 0xFF)
            v = pair() if length == "ll" else word()
            if conv in "di" and v >> (63 if length == "ll" else 31):
                v -= 1 << (64 if length == "ll" else 32)
            conv = {"i": "d", "u": "d", "p": "x"}.get(conv, conv)
            return f"%{flags}{width}{prec or ''}{conv}" % v
        return FORMAT.sub(one, fmt)
