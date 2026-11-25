"""One ARM core of the level-2 emulator: a Unicorn instance plus what Unicorn leaves out.

Unicorn 2.1.4 executes instructions but never takes a guest exception, so this module does
exception entry itself (SVC from the interrupt hook, IRQ between slices) and turns `wfi` and
`wfe` into "idle" and "yield". Every Unicorn quirk the emulator depends on is handled here,
each with a comment that starts with "quirk:".

Hooks run before the instruction at their address:
    cpu.stub(addr, fn)   replace a function: fn(cpu) -> r0 (None keeps r0), then return to lr
    cpu.tap(addr, fn)    observe: fn(cpu), execution continues
"""
import ctypes
import struct

from unicorn import (UC_ARCH_ARM, UC_ERR_INSN_INVALID, UC_HOOK_BLOCK, UC_HOOK_CODE, UC_HOOK_INTR, UC_HOOK_MEM_INVALID,
                     UC_MODE_ARM, UC_PROT_ALL, Uc, UcError)
from unicorn import arm_const
from unicorn.unicorn_py3.unicorn import uclib
from unicorn.unicorn_py3.arch.arm import UcRegCP
from unicorn.arm_const import (UC_ARM_REG_CP_REG, UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,
                               UC_ARM_REG_SP, UC_ARM_REG_SPSR, UC_CPU_ARM_CORTEX_A9)

RESET_PC = 0x40300000   # both cores enter the DC image here and branch on MPIDR
RUN_END = 0xFFFFFFF0    # emu_start wants an end address; nothing executes here
MASKED_STEP = 16        # slice length while an interrupt waits for CPSR.I to clear
WAKE_STEPS = 64         # single steps tried after a wfi before falling back to MASKED_STEP (the idle loop needs 2)

MODE_SVC, MODE_IRQ = 0x13, 0x12
VEC_SVC, VEC_IRQ = 0x08, 0x18
CPSR_T, CPSR_I, CPSR_A = 0x20, 0x80, 0x100
# QEMU exception numbers seen by the interrupt hook
EXCP_SWI, EXCP_PREFETCH_ABORT, EXCP_DATA_ABORT = 2, 3, 4
EXCP_NAMES = {1: "undefined instruction", 3: "prefetch abort", 4: "data abort", 7: "breakpoint"}
ARG_REGS = tuple(UC_ARM_REG_R0 + i for i in range(4))

CP_SCR = (15, 0, 0, 1, 1, 0, 0)    # coprocessor register ids: (cp, is64, secure, crn, crm, opc1, opc2)
CP_VBAR = (15, 0, 0, 12, 0, 0, 0)
CP_VBAR_S = (15, 0, 1, 12, 0, 0, 0)
# Addresses of `mrc p15, 0, rX, c0, c0, 5` (read MPIDR) that decide which core this is:
# the reset code twice, and the CC kernel's "CPU id" SVC in low RAM (copied there at run time).
MPIDR_READS = (0x40300028, 0x40300180, 0x010074BC)
MPIDR_MRC = 0xEE100FB0             # the instruction with rX = 0
WFI = {4: b"\x03\xf0\x20\xe3", 2: b"\x30\xbf"}  # by instruction size: ARM, Thumb
WFE = {4: b"\x02\xf0\x20\xe3", 2: b"\x20\xbf"}
CODE = ((0x40000000, 0x41000000), (0x01004000, 0x0100A000))  # where a stack word is taken for a return address
STACK_WORDS = 96
HEAD_SCAN = 256    # words searched back from a hooked address for the start of its straight run of code


class Cpu:
    def __init__(self, machine, index):
        self.machine, self.index = machine, index
        self.halted = False      # in wfi: skipped by the scheduler until irq_line rises
        self.asleep = False      # parked in a busy-wait (Machine.park): skipped until its wake event or irq_line
        self.irq_line = False    # driven by the interrupt controller model
        self.idles = 0           # wfi count
        self.epoch = (index, 0)  # changes at every wfi; the poll detector restarts its streaks on it
        self._stubs, self._taps = {}, {}
        self._refire = None      # address of a tap that stopped the run before its instruction executed
        self._blocks = set()     # hooked addresses served by a block hook (see _hook)
        self._fired = None       # block-hooked tap that fired in this slice
        self._skip = None        # that tap, when the slice ended right before its instruction
        self._split = None       # (block start, hooked address inside that block) to step up to
        self._stepping = False
        self._masked = 1         # next slice length while an interrupt is pending but masked
        self._woken = 0          # single steps left after leaving a wfi with the interrupt still masked
        self._bad = None         # address of the last access outside every mapping
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        # quirk: the binding's reg_read and reg_write cost 3x the C call; _get and _set call it directly
        self._val = ctypes.c_uint32()
        self._ref, self._uch = ctypes.byref(self._val), uc._uch
        self._vbar = [(c, ctypes.byref(c)) for c in (UcRegCP(*cp, 0) for cp in (CP_VBAR_S, CP_VBAR))]  # exception() reads them often
        for base, size, ptr in machine.ram:
            uc.mem_map_ptr(base, size, UC_PROT_ALL, ptr)  # quirk: regions may share a host buffer (alias, other core)
        for base, size in machine.mmio:
            uc.mmio_map(base, size, machine.bus.read, (self, base), machine.bus.write, (self, base))
        uc.hook_add(UC_HOOK_INTR, self._on_intr)
        uc.hook_add(UC_HOOK_MEM_INVALID, self._on_invalid)
        # quirk: the A9 model resets non-secure (SCR = 1); the guest then cannot clear CPSR.F
        uc.reg_write(UC_ARM_REG_CP_REG, (*CP_SCR, 0))
        uc.reg_write(UC_ARM_REG_PC, RESET_PC)
        if index:  # quirk: MPIDR always reads 0x80000000 and cannot be written
            for site in MPIDR_READS:  # each one starts a translation block (after bl, isb, movs pc)
                uc.hook_add(UC_HOOK_BLOCK, self._fix_mpidr, begin=site, end=site)

    # --- registers and arguments ------------------------------------------------

    def reg(self, name, value=None) -> int:
        """Read a register by name ("r0".."r12", "sp", "lr", "pc", "cpsr", ...); with `value`, write it."""
        ident = getattr(arm_const, "UC_ARM_REG_" + name.upper())
        if value is not None:
            self.uc.reg_write(ident, value & 0xFFFFFFFF)
        return self.uc.reg_read(ident)

    def _get(self, ident) -> int:
        uclib.uc_reg_read(self._uch, ident, self._ref)
        return self._val.value

    def _set(self, ident, value):
        self._val.value = value
        uclib.uc_reg_write(self._uch, ident, self._ref)

    def _cp(self, reg, ref) -> int:
        uclib.uc_reg_read(self._uch, UC_ARM_REG_CP_REG, ref)
        return reg.val

    @property
    def pc(self) -> int:
        return self._get(UC_ARM_REG_PC)

    def arg(self, i) -> int:
        """i-th argument of the function being entered (AAPCS); valid in a stub or tap at its entry."""
        if i < 4:
            return self._get(ARG_REGS[i])
        return self.machine.r32(self._get(UC_ARM_REG_SP) + 4 * (i - 4))

    # --- hooks ------------------------------------------------------------------

    def stub(self, addr, fn=None, ret=0):
        """Replace the function at addr with fn(cpu) -> r0 (None keeps r0), or with a constant return."""
        self._hook(addr)
        self._stubs[addr & ~1] = fn or (lambda cpu: ret)

    def tap(self, addr, fn):
        """Call fn(cpu) each time execution reaches addr; the instruction there still runs."""
        self._hook(addr)
        self._taps.setdefault(addr & ~1, []).append(fn)

    def untap(self, addr, fn):
        self._taps[addr & ~1].remove(fn)

    def _hook(self, addr):
        thumb, addr = addr & 1, addr & ~1
        if addr in self._stubs or addr in self._taps:
            return
        # quirk: with emu_start(count=) even one code hook makes every instruction call into the hook list
        # (1 hook: 2x slower, 56: 20x), so ARM sites get a block hook on the blocks that can contain them
        head = None if thumb else self._block_head(addr)
        if head is None:
            self.uc.hook_add(UC_HOOK_CODE, self._on_code, begin=addr, end=addr)
        else:
            self._blocks.add(addr)
            self.uc.hook_add(UC_HOOK_BLOCK, self._on_block, addr, head, addr)
        # quirk: a hook is compiled into the translation; code translated before it was added ignores it,
        # and ctl_remove_cache of the range was not enough (a split block then ran past its count)
        self.uc.ctl_flush_tb()

    def _block_head(self, addr):
        """First address of the straight run of ARM code that ends at addr: just past the nearest
        instruction before it that writes pc. A translation block that contains addr starts in
        [head, addr]. None when there is none within HEAD_SCAN words, capstone is missing or it is not RAM.
        shortcut: decodes as ARM; Thumb code must be hooked with bit 0 set (it then gets a code hook)."""
        try:
            import capstone
            from capstone.arm import ARM_REG_PC
            code = self.machine.read(addr - 4 * HEAD_SCAN, 4 * HEAD_SCAN)
        except (ImportError, ValueError):
            return None
        md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
        md.detail = True
        for i in range(1, HEAD_SCAN + 1):
            word = addr - 4 * i
            insn = next(md.disasm(code[-4 * i:len(code) - 4 * (i - 1)], word), None)
            if insn is not None and ARM_REG_PC in insn.regs_access()[1]:  # data words are scanned over
                return word + 4
        return None

    def _on_block(self, uc, start, size, addr):
        """Block hook of the site addr: a block that starts there runs the hooks; one that runs
        through it is stopped before it starts and stepped up to addr by _slice."""
        if self._stepping:
            return
        if start == addr:
            self._on_code(uc, addr, size, None)
        elif addr < start + size:
            uc.emu_stop()
            if self._split is None or addr < self._split[1]:
                self._split = (start, addr)

    def _on_code(self, uc, addr, size, _):
        if self._refire == addr:  # quirk: a hook that stops the run fires again when the run resumes
            self._refire = None
            return
        if self._skip == addr:  # this block tap already ran just before the last slice ended
            self._skip = None
            return
        for fn in self._taps.get(addr, ()):
            fn(self)
        if fn := self._stubs.get(addr):
            ret = fn(self)
            if ret is not None:
                self._set(UC_ARM_REG_R0, ret & 0xFFFFFFFF)
            self._set(UC_ARM_REG_PC, self._get(UC_ARM_REG_LR))  # bit 0 of lr selects Thumb
            # quirk: a PC written in a code hook was sometimes ignored (single steps after an IRQ),
            # so the stubbed body ran on; ending the slice makes the next one start at lr
            uc.emu_stop()
        elif self.machine.stopping:
            self._refire = addr
        elif addr in self._blocks:
            self._fired = addr

    def _fix_mpidr(self, uc, addr, size, _):
        """Execute the mrc at addr with this core's MPIDR."""
        word = self.machine.r32(addr)
        if word & ~0xF000 == MPIDR_MRC:  # the low-RAM site holds other data until the CC copies its vectors
            self._set(UC_ARM_REG_R0 + (word >> 12 & 0xF), 0x80000000 | self.index)
            self._set(UC_ARM_REG_PC, addr + 4)
            uc.emu_stop()  # as after a stub: the next slice starts past the mrc

    # --- exceptions -------------------------------------------------------------

    def exception(self, mode, vector, lr):
        """ARM exception entry: bank lr and spsr, mask IRQs, continue at the vector in ARM state."""
        cpsr = self._get(UC_ARM_REG_CPSR)
        # clear the IT bits, T and the mode; set I, and A for everything but SVC
        self._set(UC_ARM_REG_CPSR, cpsr & ~0x0600FC3F | mode | CPSR_I | (CPSR_A if mode != MODE_SVC else 0))
        self._set(UC_ARM_REG_SPSR, cpsr)
        self._set(UC_ARM_REG_LR, lr)
        # quirk: with SCR = 0 the guest writes the secure VBAR, and the non-secure id reads 0
        vbar = self._cp(*self._vbar[0]) or self._cp(*self._vbar[1])
        self._set(UC_ARM_REG_PC, vbar + vector)

    def _on_intr(self, uc, intno, _):
        # quirk: Unicorn reports a guest exception here instead of taking it
        if intno == EXCP_SWI:
            self.exception(MODE_SVC, VEC_SVC, self._get(UC_ARM_REG_PC))  # pc is already past the svc
            return
        what, addr = EXCP_NAMES.get(intno, f"CPU exception {intno}"), None
        if intno == EXCP_PREFETCH_ABORT:
            addr = self._get(UC_ARM_REG_PC)
        elif intno == EXCP_DATA_ABORT:
            text, addr = self._access()
            what += f" in `{text}`"
        self.machine.stop(self.report(f"fault: cpu{self.index} {what}", addr))

    def _on_invalid(self, uc, access, addr, size, value, _):
        self._bad = addr  # an access outside every mapping (MMU off, or mapped by the guest but not by us)
        return False

    def _access(self):
        """The instruction at pc as text, and the address of its memory operand (None when it has no plain one).

        quirk: when the guest MMU rejects an access, the fault address is neither in DFAR nor
        shown to a memory hook, so it is worked out from the instruction.
        """
        try:
            import capstone  # optional: only this report and _block_head need it
            from capstone.arm import ARM_OP_MEM, ARM_REG_PC
        except ImportError:
            return "?", None
        pc, thumb = self.pc, self.uc.reg_read(UC_ARM_REG_CPSR) & CPSR_T
        md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB if thumb else capstone.CS_MODE_ARM)
        md.detail = True
        insn = next(md.disasm(self.machine.read(pc, 4), pc), None)
        if insn is None:
            return "?", None
        text = f"{insn.mnemonic} {insn.op_str}"
        for op in insn.operands:
            if op.type == ARM_OP_MEM:
                mem = op.mem
                addr = (pc + 4 & ~3 if thumb else pc + 8) if mem.base == ARM_REG_PC else self.reg(insn.reg_name(mem.base))
                if not insn.post_index:
                    addr += mem.disp
                    if mem.index:
                        addr += mem.scale * (self.reg(insn.reg_name(mem.index)) << op.shift.value)
                return text, addr & 0xFFFFFFFF
        return text, None

    # --- execution --------------------------------------------------------------

    def run(self, n):
        """Run up to n instructions. Returns early when the core idles in wfi, yields in wfe or the run stops."""
        uc, machine = self.uc, self.machine
        if self._refire is not None:  # finish the instruction whose tap ended the last run before an IRQ can cut in
            self._slice(1)
            n -= 1
        while n > 0 and not machine.stopping:
            if self.irq_line:
                self.asleep = False
                if self.halted:
                    self.halted, self._woken = False, WAKE_STEPS
                if self._get(UC_ARM_REG_CPSR) & CPSR_I:
                    # Masked. A full slice could run past the few instructions where I is clear and
                    # starve the interrupt (the idle loop unmasks for two instructions per turn).
                    # So step: single instructions after a wfi, else 1 and then MASKED_STEP at a time.
                    if self._woken:
                        self._woken -= 1
                        step = 1
                    else:
                        step = min(self._masked, n)
                        self._masked = MASKED_STEP
                    n -= step
                    self._slice(step)
                    continue
                self.exception(MODE_IRQ, VEC_IRQ, self._get(UC_ARM_REG_PC) + 4)  # handler returns with subs pc, lr, #4
            elif self.halted:
                return
            self._masked, self._woken = 1, 0
            self._slice(n)
            return

    def _slice(self, n):
        """Execute n instructions, fewer when the core idles (wfi), yields (wfe), faults or the run is stopped."""
        uc = self.uc
        pc = self._get(UC_ARM_REG_PC)
        thumb = self._get(UC_ARM_REG_CPSR) >> 5 & 1
        if self._refire != pc:
            self._refire = None
        self._bad = self._fired = None
        try:
            uc.emu_start(pc | thumb, RUN_END, count=n)  # quirk: timeout= slices corrupt execution; count= only
        except UcError as e:
            # quirk: wfe raises "invalid instruction" with pc already past it; treat it as a yield
            if not (e.errno == UC_ERR_INSN_INVALID and self._last_insn(WFE)) and not self.machine.stopping:
                self.machine.stop(self.report(f"fault: cpu{self.index} {e}", self._bad))
            return
        if self._split is not None:
            (start, addr), self._split = self._split, None
            if start == self._get(UC_ARM_REG_PC) and not self.machine.stopping:  # not redirected by a stub
                self._stepping = True
                try:  # the rest of this slice is dropped, as after a stub
                    self._slice((addr - start) // 4)
                finally:
                    self._stepping = False
            return
        # quirk: a block hook runs before the count check of its first instruction, so a slice can end
        # right after a tap fired; the next slice starts there and must not fire it again
        if self._fired is not None and self._fired == self._get(UC_ARM_REG_PC):
            self._skip = self._fired
        # quirk: wfi ends emu_start without an error, pc past the instruction
        if self._last_insn(WFI) and not self.machine.stopping:
            self.idles += 1
            self.epoch = (self.index, self.idles)
            self.halted = not self.irq_line
            self._woken = 0 if self.halted else WAKE_STEPS  # an interrupt is already pending: wfi falls through

    def _last_insn(self, encodings) -> bool:
        size = 2 if self._get(UC_ARM_REG_CPSR) & CPSR_T else 4
        try:
            data = self.machine.read(self.pc - size, size)
        except ValueError:  # pc is outside RAM
            return False
        if size == 4:  # any condition: the DC's IPCU lock loop uses wfene
            return data[:3] == encodings[4][:3] and data[3] & 0xF == encodings[4][3] & 0xF
        return data == encodings[2]

    # --- fault report -----------------------------------------------------------

    def report(self, what, addr=None) -> str:
        """`what` plus pc symbol, the address involved, all registers and the code pointers on the stack."""
        uc, m = self.uc, self.machine
        regs = [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(13)]
        sp, lr, pc, cpsr = (uc.reg_read(r) for r in (UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR))
        lines = [f"{what} at {m.sym(pc)}" + (f", address 0x{addr:08x}" if addr is not None else "")]
        for i in range(0, 12, 4):
            lines.append("  " + "  ".join(f"r{j:<2} {regs[j]:08x}" for j in range(i, i + 4)))
        lines.append(f"  r12 {regs[12]:08x}  sp  {sp:08x}  lr  {lr:08x}  cpsr {cpsr:08x}")
        lines.append(f"  lr: {m.sym(lr)}")
        try:
            words = struct.unpack(f"<{STACK_WORDS}I", m.read(sp, 4 * STACK_WORDS))
        except ValueError:
            words = ()
        code = [m.sym(w) for w in words if any(lo <= w < hi for lo, hi in CODE)]
        lines.append("  stack code pointers: " + (" < ".join(code) or "none"))
        return "\n".join(lines)
