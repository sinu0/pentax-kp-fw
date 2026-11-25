r"""Level-1 function emulator for the Pentax KP DC firmware (fw 1.31).

Runs single firmware functions under Unicorn: no MMU, no reset code, no RTOS.
Design: docs/emu-plan.md. Hardware notes: docs/mmio.md.

    emu = Emu()
    emu.call("printf", "x=%d\n", 5)     # str/bytes args are copied to the guest heap
    print("".join(emu.out))

Stubs replace a firmware function with Python: `emu.stub(target, fn)` where
`fn(emu)` reads its arguments with `emu.arg(i)` and returns r0 (None keeps r0).
A stub may call back into the firmware with `emu.call`; such nested calls share
the budget and timeout of the outermost call. MMIO callbacks must not call.

Additions to the API frozen in the plan:
- `patch(addr, data)`: overwrite loaded code, to test firmware modifications.
- `argv_call(..., budget=, timeout_s=)`: passed through to `call`.
- `symbols`: name -> address dict (Thumb entries keep bit 0).
- `Emu(main_bin=path)`: load another main.bin of the same version (a modded build).

Units: `budget` is approximate instructions (executed block bytes / 4).
`events` holds (kind, pc, addr, value). For "stub" pc is the return address;
for "svc" addr is the SVC number and value is r0; for "mmio_r"/"mmio_w" pc is
the start of the executing basic block (Unicorn does not sync pc inside MMIO
callbacks). SVC 6/7 (IRQ restore/lock) are handled silently.
"""
import bisect
import collections
import re
import struct
import sys
import time
from pathlib import Path

from unicorn import (UC_ARCH_ARM, UC_HOOK_BLOCK, UC_HOOK_INTR, UC_HOOK_MEM_READ_UNMAPPED,
                     UC_HOOK_MEM_WRITE_UNMAPPED, UC_MODE_ARM, Uc, UcError)
from unicorn.arm_const import (UC_ARM_REG_C1_C0_2, UC_ARM_REG_CPSR, UC_ARM_REG_FPEXC,
                               UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
                               UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A9)

ROOT = Path(__file__).resolve().parent.parent
MAIN_BIN = ROOT / "unpacked/main.bin"
# In priority order; unpacked/symbols.txt is optional (written by tools/kpsyms.py).
SYMBOL_FILES = ("unpacked/res/A/cmd_dc.txt", "unpacked/res/A/cmd_cc.txt", "unpacked/symbols.txt")

# --- platform tables (flat, VA = PA) -----------------------------------------

LOAD_BASE = 0x40000000  # main.bin: SD Writer +0, CC image +0x20000, DC image +0x300000
STOP = 0x00FFF000       # return address of call(); execution below it is a fault

RAM = [  # (base, size, use)
    (STOP, 0x1000, "stop page"),
    (0x01000000, 0x00100000, "low RAM: page table, vectors, exception stacks"),
    (0x40000000, 0x10000000, "main RAM (first 256 MB of 1 GB): images, data, emulator heap and stack"),
]
MMIO = [  # (base, size); reads return 0 unless overridden with Emu.mmio
    (0x20000000, 0x08000000),
    (0x2C000000, 0x04000000),
    (0x31000000, 0x00100000),
    (0x32000000, 0x02000000),
    (0x36000000, 0x03000000),
    (0x3A000000, 0x02000000),
    (0x3F000000, 0x01000000),
    (0xD0000000, 0x00100000),
    (0xF8000000, 0x00200000),
    (0xFFE00000, 0x00200000),
]
HEAP_BASE = 0x44000000  # alloc() bump heap, grows up
HEAP_END = 0x4F000000
STACK_TOP = 0x4FFF0000  # call() stack, grows down; the gap above keeps reads of caller stack words mapped

# --- boot init: what the reset code would do, minus MMU and hardware ---------

RESET_CPSR = 0x3F       # SYS mode
RESET_SP = 0x010065B0
BOOT_STEPS = [  # (start, until)
    (0x40312125, 0x4031228E),  # __scatterload: copy .data, zero .bss
    (0x4031228F, 0x40312298),  # __rt_entry up to the call of main: libc init, C++ static constructors
]
BOOT_TIMEOUT_US = 10_000_000

# --- firmware functions the core itself uses (same names as tools/kpsyms.py) --

KNOWN = {
    "printf": 0x407425A4,
    "uart_write": 0x4050F304,   # (buf, len)
    "vsprintf": 0x4030B511,
    "Log": 0x40741954,          # (level, cat, fmt, ...)
    "Log2": 0x407426B8,         # same signature
    "assert": 0x40742290,
    "sns_ctx": 0x40331C84,
    "get_tid": 0x40316954,
    "Mutex::Lock": 0x407345B8,
    "Mutex::Unlock": 0x407346C0,
    "operator_new": 0x40743C98,
    "operator_new_arr": 0x40743D5C,
    "operator_delete": 0x40743D38,
    "operator_delete_arr": 0x40743DBC,
}
PRINTF_STATE = 0x41026540   # +0x10 format buffer pointer, +0x2a UART-enable byte
FORMAT_BUF = 0x1000
VA_WORDS = 16               # caller stack words a log stub forwards as varargs

SVC_IRQ_LOCK, SVC_IRQ_RESTORE = 7, 6
EXCP_SWI = 2                # QEMU exception number of SVC
DEFAULT_BUDGET = 50_000_000
SYM_MAX_OFFSET = 0x4000     # beyond this the nearest symbol is most likely a different function

ARG_REGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
SYMBOL_LINE = re.compile(r"(.+?)\s*,\s*(0x[0-9a-fA-F]+)\s*$")


class EmuError(Exception):
    """Budget, timeout or fault; the message carries the pc symbol and the last 32 blocks."""


def load_symbols() -> tuple[dict[str, int], dict[int, str]]:
    """Return (name -> address, address -> name).

    The first definition wins: a command name that exists in both images means the DC one.
    """
    pairs = list(KNOWN.items())
    for rel in SYMBOL_FILES:
        path = ROOT / rel
        if path.exists():
            lines = path.read_text(errors="replace").splitlines()
            pairs += [(m[1], int(m[2], 16)) for m in map(SYMBOL_LINE.match, lines) if m]
    by_name, by_addr = {}, {}
    for name, addr in pairs:
        by_name.setdefault(name, addr)
        by_addr.setdefault(addr & ~1, name)
    return by_name, by_addr


class Emu:
    def __init__(self, trace=False, main_bin=MAIN_BIN):
        """`main_bin`: another unpacked main.bin of the same firmware version, e.g. a modded one (tools/kpmod.py)."""
        if not main_bin.exists():
            raise SystemExit(f"{main_bin} is missing: run tools/pfw.py <firmware.bin> unpacked")
        self.trace = trace
        self.out: list[str] = []
        self.events: list[tuple] = []
        self.symbols, self._names = load_symbols()
        self._addrs = sorted(self._names)
        self._stubs = {}
        self._mmio_read, self._mmio_write = {}, {}
        self._blocks = collections.deque(maxlen=32)
        self._heap = HEAP_BASE
        self._depth = 0  # emu_start nesting level
        self._budget = self._deadline = 0

        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        for base, size, _ in RAM:
            uc.mem_map(base, size)
        uc.mem_write(LOAD_BASE, main_bin.read_bytes())
        for base, size in MMIO:
            uc.mmio_map(base, size, self._on_mmio_read, base, self._on_mmio_write, base)
        uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED, self._on_unmapped)
        uc.hook_add(UC_HOOK_INTR, self._on_intr)
        self._boot_init()
        # The block hook is added after boot init: __scatterload alone runs 1.5M blocks and needs no stubs.
        uc.hook_add(UC_HOOK_BLOCK, self._on_block)
        uc.ctl_flush_tb()  # blocks translated before the hook existed would never call it
        self.events.clear()  # keep only what the caller's own code does (boot MMIO is in docs/mmio.md)
        self._baseline_stubs()

    # --- memory ---------------------------------------------------------------

    def alloc(self, size, data=b"") -> int:
        """Zeroed block on a bump heap that is never freed."""
        addr = self._heap
        self._heap += (max(size, len(data)) + 15) & ~15
        if self._heap > HEAP_END:
            raise EmuError(f"emulator heap exhausted allocating {size} bytes")
        if data:
            self.write(addr, data)
        return addr

    def read(self, addr, n) -> bytes:
        return bytes(self.uc.mem_read(addr, n))

    def write(self, addr, data):
        self.uc.mem_write(addr, bytes(data))

    def r32(self, addr) -> int:
        return struct.unpack("<I", self.read(addr, 4))[0]

    def w32(self, addr, v):
        self.write(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def cstr(self, addr) -> str:
        s = b""
        while b"\0" not in s:
            s += self.read(addr + len(s), 64)
        return s.split(b"\0")[0].decode("latin-1")

    def patch(self, addr, data):
        """Overwrite loaded code or data; code already translated is dropped."""
        self.write(addr, data)
        self.uc.ctl_remove_cache(addr, addr + len(data))

    # --- symbols --------------------------------------------------------------

    def resolve(self, name_or_addr) -> int:
        if isinstance(name_or_addr, int):
            return name_or_addr
        if name_or_addr in self.symbols:
            return self.symbols[name_or_addr]
        try:
            return int(name_or_addr, 0)
        except ValueError:
            raise EmuError(f"unknown symbol {name_or_addr!r}") from None

    def sym(self, addr) -> str:
        """Nearest preceding symbol as "name+0x..", or plain hex when none is close."""
        i = bisect.bisect_right(self._addrs, addr) - 1
        if i < 0 or addr - self._addrs[i] >= SYM_MAX_OFFSET:
            return f"0x{addr:08x}"
        off = addr - self._addrs[i]
        return self._names[self._addrs[i]] + (f"+0x{off:x}" if off else "")

    # --- calling firmware code ------------------------------------------------

    def call(self, target, *args, budget=DEFAULT_BUDGET, timeout_s=10) -> int:
        """Call a firmware function (AAPCS: r0-r3, then stack) and return r0.

        A Thumb target needs bit 0 set. Registers are restored afterwards; memory is not.
        """
        uc = self.uc
        words = [self._word(a) for a in args]
        saved = uc.context_save()
        try:
            sp = uc.reg_read(UC_ARM_REG_SP) if self._depth else STACK_TOP
            sp = (sp - 4 * len(words[4:])) & ~7
            self.write(sp, struct.pack(f"<{len(words[4:])}I", *words[4:]))
            for reg, word in zip(ARG_REGS, words):
                uc.reg_write(reg, word)
            uc.reg_write(UC_ARM_REG_SP, sp)
            uc.reg_write(UC_ARM_REG_LR, STOP)
            self._run(self.resolve(target), STOP, budget, timeout_s)
            return uc.reg_read(UC_ARM_REG_R0)
        finally:
            uc.context_restore(saved)

    def argv_call(self, target, *words, **limits) -> int:
        """Call a debug command `int cmd(int argc, char **argv)`; words[0] is argv[0]."""
        argv = struct.pack(f"<{len(words)}I", *map(self._word, words))
        return self.call(target, len(words), self.alloc(len(argv) + 4, argv), **limits)

    def stub(self, target, fn=None, ret=0):
        """Replace a function with fn(emu) -> r0 (None keeps r0), or with a constant return."""
        self._stubs[self.resolve(target) & ~1] = fn or (lambda emu: ret)

    def arg(self, i) -> int:
        """i-th argument of the stubbed function; valid only at its entry."""
        if i < 4:
            return self.uc.reg_read(ARG_REGS[i])
        return self.r32(self.uc.reg_read(UC_ARM_REG_SP) + 4 * (i - 4))

    def mmio(self, addr, read=None, write=None):
        """Override one MMIO register: read(emu) -> value, write(emu, value)."""
        if read:
            self._mmio_read[addr] = read
        if write:
            self._mmio_write[addr] = write

    # --- internals ------------------------------------------------------------

    def _word(self, a) -> int:
        if isinstance(a, str):
            a = a.encode("latin-1") + b"\0"
        if isinstance(a, bytes):
            return self.alloc(len(a), a)
        return a & 0xFFFFFFFF

    def _run(self, start, until, budget, timeout_s):
        if self._depth == 0:  # nested runs share the limits of the outermost one
            self._budget, self._deadline = budget, time.monotonic() + timeout_s
            self._blocks.clear()
        self._depth += 1
        try:
            self.uc.emu_start(start, until)
        except UcError as e:
            raise self._error(f"fault ({e})") from None
        finally:
            self._depth -= 1

    def _error(self, what) -> EmuError:
        pc = self.uc.reg_read(UC_ARM_REG_PC)
        trail = " ".join(self.sym(a) for a in self._blocks)
        return EmuError(f"{what} at 0x{pc:08x} ({self.sym(pc)})\nlast blocks: {trail}")

    def _boot_init(self):
        uc = self.uc
        uc.reg_write(UC_ARM_REG_CPSR, RESET_CPSR)  # before SP: SP is banked per mode
        uc.reg_write(UC_ARM_REG_SP, RESET_SP)
        uc.reg_write(UC_ARM_REG_C1_C0_2, 0xF << 20)  # CPACR: full access to VFP,
        uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)   # then enable it (printf %f needs it)
        for start, until in BOOT_STEPS:
            try:
                uc.emu_start(start, until, timeout=BOOT_TIMEOUT_US)
            except UcError as e:
                raise self._error(f"boot init fault ({e})") from None
            if uc.reg_read(UC_ARM_REG_PC) != until:
                raise self._error(f"boot init timed out before 0x{until:08x}")

    def _baseline_stubs(self):
        self.stub("sns_ctx")  # "not in interrupt context": printf refuses to print otherwise
        self.stub("get_tid", _get_tid)
        self.stub("Mutex::Lock")
        self.stub("Mutex::Unlock")
        self.stub("operator_new", _new)
        self.stub("operator_new_arr", _new)
        self.stub("operator_delete")
        self.stub("operator_delete_arr")
        self.stub("uart_write", _uart_write)
        self.stub("Log", _log)
        self.stub("Log2", _log)
        self._format_buf = self.alloc(FORMAT_BUF)
        self._va_buf = self.alloc(8 + 4 * VA_WORDS)
        # what Log_Prepare would set up, so the real printf formats and reaches uart_write
        self.w32(PRINTF_STATE + 0x10, self.alloc(FORMAT_BUF))
        self.write(PRINTF_STATE + 0x2A, b"\x01")

    def _on_block(self, uc, addr, size, _):
        self._blocks.append(addr)
        self._budget -= size >> 2 or 1
        if self._budget < 0:
            raise self._error("budget exhausted")
        if time.monotonic() > self._deadline:
            raise self._error("timeout")
        if addr < STOP:
            raise self._error("execution in low memory (NULL call?)")
        if self.trace and addr in self._names:
            args = ", ".join(f"{uc.reg_read(r):#x}" for r in ARG_REGS)
            print(f"  {self._names[addr]}({args})", file=sys.stderr)
        if fn := self._stubs.get(addr):
            lr = uc.reg_read(UC_ARM_REG_LR)
            ret = fn(self)
            if ret is not None:
                uc.reg_write(UC_ARM_REG_R0, ret & 0xFFFFFFFF)
            self.events.append(("stub", lr, addr, uc.reg_read(UC_ARM_REG_R0)))
            uc.reg_write(UC_ARM_REG_PC, lr)

    def _on_unmapped(self, uc, access, addr, size, value, _):
        self.events.append(("unmapped", uc.reg_read(UC_ARM_REG_PC), addr, value))
        uc.mem_map(addr & ~0xFFF, 0x1000)
        return True  # retry the access on the new zero page

    def _on_intr(self, uc, intno, _):
        if intno != EXCP_SWI:
            raise self._error(f"CPU exception {intno}")
        pc = uc.reg_read(UC_ARM_REG_PC)  # already past the SVC instruction
        thumb = uc.reg_read(UC_ARM_REG_CPSR) & 0x20
        num = self.read(pc - 2, 1)[0] if thumb else self.r32(pc - 4) & 0xFFFFFF
        if num == SVC_IRQ_LOCK:
            uc.reg_write(UC_ARM_REG_R0, 0)  # previous IRQ state: enabled
        elif num != SVC_IRQ_RESTORE:
            self.events.append(("svc", pc, num, uc.reg_read(UC_ARM_REG_R0)))

    def _on_mmio_read(self, uc, offset, size, base):
        fn = self._mmio_read.get(base + offset)
        value = fn(self) if fn else 0
        self.events.append(("mmio_r", uc.reg_read(UC_ARM_REG_PC), base + offset, value))
        return value

    def _on_mmio_write(self, uc, offset, size, value, base):
        self.events.append(("mmio_w", uc.reg_read(UC_ARM_REG_PC), base + offset, value))
        if fn := self._mmio_write.get(base + offset):
            fn(self, value)


# --- baseline stubs ------------------------------------------------------------

def _get_tid(emu):
    emu.write(emu.arg(0), struct.pack("<H", 1))  # every caller is "task 1"
    return 0


def _new(emu):
    return emu.alloc(emu.arg(0))


def _uart_write(emu):
    emu.out.append(emu.read(emu.arg(0), emu.arg(1)).decode("latin-1"))
    return 0


def _log(emu):
    """Log(level, cat, fmt, ...): format with the firmware's own vsprintf into `out`."""
    stack = emu.read(emu.uc.reg_read(UC_ARM_REG_SP), 4 * VA_WORDS)
    # va_list = r3 then the caller's stack words; r3 at +4 keeps doubles 8-byte aligned as on the real stack
    va = emu._va_buf + 4
    emu.write(va, struct.pack("<I", emu.arg(3)) + stack)
    n = emu.call("vsprintf", emu._format_buf, emu.arg(2), va)
    emu.out.append(emu.read(emu._format_buf, n).decode("latin-1"))
    return 0
