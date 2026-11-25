"""Memory-mapped devices of the level-2 emulator: register tables, the MMIO bus, the poll detector.

A device is one file in emu/soc/devices/ with a `Device` subclass:

    class Rtc(Device):
        name, base = "rtc", 0xD0003000
        REGS = [*reg(0x00, "STATUS", reset=0x80)]

A row without handlers is plain storage in `dev.v` (offset -> value). Handlers replace that:
read(dev, off) -> value and write(dev, off, value). Inside a handler `dev.core` is the index
of the accessing core and `dev.size` the access size in bytes. A register no device claims
reads 0 and ignores writes. Every access is counted for `Bus.report()`.
"""
import importlib
import pkgutil

POLL_LIMIT = 100_000  # one register read this often in a row with the same value = a stuck poll
PAGE = 0x1000         # report granularity
TOP_REGS = 8          # registers listed per page in the report


def reg(off, name, reset=0, read=None, write=None, count=1, step=4):
    """Table rows (offset, name, reset, read, write) for `count` registers `step` bytes apart."""
    return [(off + i * step, f"{name}{i}" if count > 1 else name, reset, read, write) for i in range(count)]


def ignore(dev, off, value):
    """Write handler of a read-only register, or of a command that completes at once."""


class Device:
    """One peripheral as a register table. A subclass is loaded when it sets `base` itself."""
    name = ""
    REGS = []
    fallback = False  # True: rows only fill addresses no other device claims (temporary constants)

    def __init__(self, machine):
        self.machine = machine
        self.v = {off: reset for off, _, reset, _, _ in self.REGS}

    @property
    def core(self) -> int:
        """Index of the core doing the current register access."""
        return self.machine.bus.core

    @property
    def size(self) -> int:
        """Size in bytes of the current register access."""
        return self.machine.bus.size

    def irq(self, n, level=1, core=None):
        """Drive interrupt line n (GIC id). Ids below 32 are per core and need `core`."""
        self.machine.irq(n, level, core)

    def at(self, ms, fn):
        """Call fn() after `ms` of guest time."""
        self.machine.at(ms, fn)


class Stat:
    """Access counters of one register."""
    __slots__ = ("reads", "writes", "value", "written", "streak", "epoch", "pc")

    def __init__(self, pc):
        self.reads = self.writes = self.streak = 0
        self.value = self.written = self.epoch = None
        self.pc = pc  # first access; block-level (Unicorn does not sync pc inside MMIO callbacks)


class Bus:
    """MMIO for all cores: address -> device row, access statistics, stuck-poll detection."""

    def __init__(self, machine):
        self.machine = machine
        self.rows = {}    # address -> (device, offset, read, write)
        self.names = {}   # address -> "device.REGISTER"
        self.stats = {}   # address -> Stat
        self.core = 0     # set during a device handler: who is accessing, and how wide
        self.size = 4
        self.poll_limit = POLL_LIMIT  # 0 turns the poll detector off

    def add(self, dev):
        for off, name, _, read, write in dev.REGS:
            addr = dev.base + off
            if addr in self.rows:
                if dev.fallback:
                    continue
                raise ValueError(f"0x{addr:08x} is claimed by both {self.names[addr]} and {dev.name}.{name}")
            self.rows[addr] = (dev, off, read, write)
            self.names[addr] = f"{dev.name}.{name}"

    def read(self, uc, offset, size, user):
        cpu, base = user
        addr = base + offset
        row = self.rows.get(addr)
        if row is None:
            value = 0
        else:
            self.core, self.size = cpu.index, size
            dev, off, read, _ = row
            value = read(dev, off) if read else dev.v[off]
        st = self.stats.get(addr)
        if st is None:
            st = self.stats[addr] = Stat(cpu.pc)
        st.reads += 1
        # A poll that makes progress changes the value, writes the register or lets the core idle.
        if st.value == value and st.epoch == cpu.epoch:
            st.streak += 1
            if st.streak == self.poll_limit:
                st.streak = 0
                self.machine.stop(f"poll: cpu{cpu.index} read 0x{addr:08x} ({self.names.get(addr, 'unmodelled')}) "
                                  f"= 0x{value:x} {self.poll_limit} times in a row at {self.machine.sym(cpu.pc)}")
        else:
            st.value, st.epoch, st.streak = value, cpu.epoch, 1
        return value

    def write(self, uc, offset, size, value, user):
        cpu, base = user
        addr = base + offset
        st = self.stats.get(addr)
        if st is None:
            st = self.stats[addr] = Stat(cpu.pc)
        st.writes += 1
        st.written, st.streak = value, 0
        row = self.rows.get(addr)
        if row is not None:
            self.core, self.size = cpu.index, size
            dev, off, _, write = row
            if write:
                write(dev, off, value)
            else:
                dev.v[off] = value

    def report(self, all_regs=False) -> str:
        """Per 4 KB page: who models it, access counts, and its busiest registers with their last values."""
        pages = {}
        for addr, st in self.stats.items():
            pages.setdefault(addr & -PAGE, []).append((addr, st))
        owners = {}
        for addr, (dev, *_) in self.rows.items():
            owners.setdefault(addr & -PAGE, set()).add(dev.name)
        lines = ["== MMIO by page: reads/writes, then registers as r=count[last value] w=count[last value] =="]
        for page, regs in sorted(pages.items()):
            who = ", ".join(sorted(owners.get(page, ()))) or "unmodelled"
            lines.append(f"0x{page:08x}  r={sum(st.reads for _, st in regs)} w={sum(st.writes for _, st in regs)}  [{who}]")
            regs.sort(key=lambda r: -(r[1].reads + r[1].writes))
            for addr, st in sorted(regs if all_regs else regs[:TOP_REGS]):
                rv = f"[{st.value:x}]" if st.reads else ""
                wv = f"[{st.written:x}]" if st.writes else ""
                lines.append(f"    0x{addr:08x} {self.names.get(addr, '-'):28} r={st.reads}{rv} w={st.writes}{wv}"
                             f"  first at {self.machine.sym(st.pc)}")
            if not all_regs and len(regs) > TOP_REGS:
                lines.append(f"    ... {len(regs) - TOP_REGS} more registers")
        return "\n".join(lines)


def load_devices(machine) -> dict:
    """Instantiate every Device subclass in emu/soc/devices/ that sets `base`; returns name -> device."""
    from emu.soc import devices
    for mod in sorted(m.name for m in pkgutil.iter_modules(devices.__path__)):
        importlib.import_module(f"{devices.__name__}.{mod}")
    classes, todo = [], Device.__subclasses__()
    while todo:
        cls = todo.pop()
        todo += cls.__subclasses__()
        # `base` set by the class itself (a shared parent is not a device), in a file of the devices package
        if "base" in vars(cls) and cls.__module__.startswith(devices.__name__):
            classes.append(cls)
    out = {}
    for cls in sorted(classes, key=lambda c: (c.fallback, c.base, c.__name__)):  # fallbacks last; stable order
        dev = cls(machine)
        if dev.name in out:
            raise ValueError(f"two devices are named {dev.name!r}")
        machine.bus.add(dev)
        out[dev.name] = dev
    return out
