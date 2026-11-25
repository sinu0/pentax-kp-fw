"""Boot probe: run the DC image's main() and report what it does to the hardware.

    kpemu.py bootprobe [--budget N] [--ticks N] [--depth N] [--out] [--regs] [--raw]

Runs main (0x40313a3c) on the level-1 core with the register models below, then prints
the stop reason, the ordered init calls, iTRON objects and tasks created, the GIC and
timer setup, and one line per 64 KB MMIO block. Findings are kept in docs/mmio.md.

main never returns: it starts the REALOS kernel. SVCs are vectored into the firmware's own
handler, so the real dispatcher runs the tasks until all of them wait (the idle loop's wfi).
That is where a run without interrupts ends. `--ticks N` goes on by delivering the timer
tick (IRQ 30) through the firmware's IRQ entry; no other interrupt source is modelled.

The register models are the part meant to outlive this tool: each peripheral is one small
class holding a register table, so it can be ported to a QEMU or full-system model.
`--raw` runs without them (every register reads 0).

Uses core internals that have no public API: `Emu._stubs` (to remove baseline stubs that
would falsify a run of the real kernel), `Emu._depth` (no interrupt inside a stub's nested
call) and hooks on `Emu.uc`.
"""
import argparse
import bisect
import struct
from collections import Counter

from unicorn import UC_HOOK_BLOCK, UC_HOOK_INTR
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP, UC_ARM_REG_SPSR

from emu.core import ARG_REGS, EXCP_SWI, Emu, EmuError

MAIN = 0x40313A3C
# Banked stack pointers the reset code (0x40300198) sets and the core's boot init skips: (CPSR, sp).
# The kernel start switches to IRQ mode, so it needs them.
MODE_STACKS = [(0xDB, 0x41083168), (0xD7, 0x41083168), (0xD3, 0x010047B0), (0xD1, 0x01004BF0), (0xD2, 0x01004BB0)]
SVC_VECTOR = 0x01004008  # VBAR 0x01004000 + 8; the handler is in low RAM at 0x01004210
IRQ_VECTOR = 0x01004018  # the IRQ entry is at 0x01004040
IDLE_WFI = 0x40413348    # `wfi; bx lr`, called by the idle loop (0x4036a4fc) through svc 5
TICK_IRQ = 30            # Cortex-A9 watchdog timer in timer mode: the REALOS tick
# shortcut: virtual time, a tick per idle and per TICK_INSNS busy instructions; a real clock belongs to level 2
TICK_INSNS = 20_000
BLOCK = 0x10000        # MMIO summary granularity
FOLD_EVERY = 4096      # fold core events into the summary this often (bounds memory)
POLL_MIN = 4           # consecutive reads of one register from one block = a polling loop
STALL_READS = 10_000   # the same poll returning the same value this long = stuck on that register
WHERE_MAX = 0x1000     # a pc further than this from a known function entry is shown as plain hex
TOP_REGS = 6           # registers shown per block without --regs
WRITE_LOG_MAX = 20_000


class Stop(Exception):
    """The probe ends the run: budget used up, a stuck poll, or the idle loop."""


# --- register models -----------------------------------------------------------

def reg(off, name, reset=0, read=None, write=None, count=1, step=4):
    """Table rows (offset, name, reset, read, write) for `count` registers `step` bytes apart."""
    return [(off + i * step, f"{name}{i}" if count > 1 else name, reset, read, write) for i in range(count)]


def ignore(dev, off, value):
    """Write handler of a read-only register, or of a command that completes at once."""


class Device:
    """One memory-mapped peripheral as a register table.

    A row without handlers is plain storage in `v` (offset -> value). Handlers replace
    that: read(dev, off) -> value, write(dev, off, value).
    """
    name = ""
    base = 0
    REGS = []
    log_writes = False  # keep every write (with its pc) for the report

    def __init__(self):
        self.v = {off: reset for off, _, reset, _, _ in self.REGS}
        self.names = {self.base + off: name for off, name, *_ in self.REGS}

    def install(self, emu):
        for off, _, _, read, write in self.REGS:
            emu.mmio(self.base + off,
                     read=lambda _e, off=off, read=read: read(self, off) if read else self.v[off],
                     write=lambda _e, value, off=off, write=write:
                         write(self, off, value) if write else self.v.__setitem__(off, value))


class CpuComm(Device):
    """Inter-CPU unit. +0x200 is a lock: write your id, read it back, and you hold it if it matches."""
    name, base = "cpucomm", 0xFFF50000
    REGS = [*reg(0x200, "LOCK"), *reg(0x900, "STATUS")]


class Scu(Device):
    """Cortex-A9 MPCore snoop control unit."""
    name, base = "scu", 0xF8100000
    REGS = [*reg(0x00, "CONTROL"), *reg(0x0C, "INVALIDATE", write=ignore)]


class GicCpu(Device):
    """GIC CPU interface. ICCIAR hands out the ids queued in `pending`, then 1023 (spurious)."""
    name, base = "gic_cpu", 0xF8100100
    log_writes = True

    def __init__(self):
        super().__init__()
        self.pending = []

    def acknowledge(self, off):
        return self.pending.pop(0) if self.pending else 1023

    REGS = [*reg(0x00, "ICCICR"), *reg(0x04, "ICCPMR"), *reg(0x08, "ICCBPR"),
            *reg(0x0C, "ICCIAR", read=acknowledge, write=ignore), *reg(0x10, "ICCEOIR", write=ignore)]


class PrivateTimer(Device):
    """Cortex-A9 private timer, used for busy-wait delays."""
    name, base = "a9_private_timer", 0xF8100600
    log_writes = True
    TICK = 0x400  # shortcut: time passes only when the firmware looks, one COUNTER read = TICK counts

    def load(self, off, value):
        self.v[0x00] = self.v[0x04] = value

    def count(self, off):
        if self.v[0x08] & 1 and self.v[off]:
            self.v[off] = max(0, self.v[off] - self.TICK)
            if not self.v[off]:
                self.v[0x0C] = 1
                if self.v[0x08] & 2:  # auto-reload
                    self.v[off] = self.v[0x00]
        return self.v[off]

    def ack(self, off, value):
        self.v[off] &= ~value

    REGS = [*reg(0x00, "LOAD", write=load), *reg(0x04, "COUNTER", read=count, write=load),
            *reg(0x08, "CONTROL"), *reg(0x0C, "INTSTATUS", write=ack)]


class Watchdog(PrivateTimer):
    """Cortex-A9 private watchdog, used as a plain timer: the REALOS tick (IRQ 30)."""
    name, base = "a9_watchdog", 0xF8100620


class GicDist(Device):
    """GIC distributor, 256 interrupt lines (the firmware hardcodes 8 enable words)."""
    name, base = "gic_dist", 0xF8101000
    log_writes = True
    LINES = 256

    def set_bits(self, off, value):
        self.v[off] |= value

    def clear_bits(self, off, value):  # a clear register is 0x80 above its set register and shares its state
        self.v[off - 0x80] &= ~value

    def read_set(self, off):
        return self.v[off - 0x80]

    def write_bytes(self, off, value):
        # shortcut: the core does not pass the access size, so a value above 0xff at an aligned
        # offset is taken as a word write; exact once the access size is available
        for i in range(4 if off % 4 == 0 and value > 0xFF else 1):
            self.v[off + i] = value >> 8 * i & 0xFF

    def read_bytes(self, off):  # the bus truncates this to the access size
        return sum(self.v.get(off + i, 0) << 8 * i for i in range(4 - off % 4))

    REGS = [
        *reg(0x000, "ICDDCR"),
        *reg(0x100, "ICDISER", write=set_bits, count=8),
        *reg(0x180, "ICDICER", read=read_set, write=clear_bits, count=8),
        *reg(0x200, "ICDISPR", write=set_bits, count=8),
        *reg(0x280, "ICDICPR", read=read_set, write=clear_bits, count=8),
        *reg(0x400, "ICDIPR", read=read_bytes, write=write_bytes, count=LINES, step=1),
        *reg(0x800, "ICDIPTR", read=read_bytes, write=write_bytes, count=LINES, step=1),
        *reg(0xC00, "ICDICFR", count=LINES // 16),
        *reg(0xF00, "ICDSGIR"),
    ]

    def irqs(self):
        """Enabled lines as (id, priority, target CPU mask, edge-triggered)."""
        v = self.v
        return [(n, v[0x400 + n], v[0x800 + n], bool(v[0xC00 + n // 16 * 4] >> (n % 16 * 2 + 1) & 1))
                for n in range(self.LINES) if v[0x100 + n // 32 * 4] >> n % 32 & 1]


class Pl310(Device):
    """PL310 L2 cache controller. Maintenance operations complete at once (the register reads 0)."""
    name, base = "pl310", 0xF8102000
    REGS = [*reg(0x100, "CONTROL"), *reg(0x104, "AUX_CONTROL"), *reg(0x730, "CACHE_SYNC", write=ignore),
            *reg(0x77C, "INV_WAY", write=ignore), *reg(0x7B0, "CLEAN_LINE_PA", write=ignore),
            *reg(0x7BC, "CLEAN_INV_WAY", write=ignore), *reg(0x7FC, "CLEAN_WAY", write=ignore),
            *reg(0xC00, "FILTER_START"), *reg(0xC04, "FILTER_END")]


class Gpio(Device):
    """GPIO ports. Per port n: PDR (data) +4n, DDR (direction, 1 = out) +0x100, EPCR (pin function) +0x200,
    PUDER (pull enable) +0x300, PUDCR (pull direction) +0x400. Inputs idle high (buttons are active low)."""
    name, base = "gpio", 0xD0002000
    PORTS = 32
    inputs = {}  # PDR offset -> pin levels, for ports that must not read 0xff

    def data(self, off):
        ddr = self.v[off + 0x100]
        return self.v[off] & ddr | self.inputs.get(off, 0xFF) & ~ddr

    REGS = [*reg(0x000, "PDR", read=data, count=PORTS), *reg(0x100, "DDR", count=PORTS),
            *reg(0x200, "EPCR", count=PORTS), *reg(0x300, "PUDER", count=PORTS),
            *reg(0x400, "PUDCR", count=PORTS)]


class Mxic(Device):
    """MXIC bus arbiter (im_mxic.c). +0x24 bit 0 is polled until set after a configuration write."""
    name, base = "mxic", 0x20010000
    REGS = [*reg(0x00, "CTRL0"), *reg(0x08, "CTRL8"), *reg(0x0C, "CTRLC"), *reg(0x24, "READY", reset=1, write=ignore)]


class NandGlue(Device):
    """Block the NAND driver powers up before it resets the controller: bits 8 and 16 of +0 follow enable bit 0."""
    name, base = "nand_glue", 0x3F000000

    def status(self, off):
        return self.v[off] | 0x10100 if self.v[off] & 1 else self.v[off] & ~0x10100

    REGS = [*reg(0x00, "CTRL", read=status), *reg(0x08, "CTRL8"), *reg(0x0C, "RESET"), *reg(0x40, "CTRL40")]


class Nand(Device):
    """NAND flash controller with Denali-style interrupt status (bit 13 reset complete, bit 3 timeout).
    Only "the reset after power-up is complete" is modelled; there is no flash content."""
    name, base = "nand", 0x32800000

    def clear(self, off, value):
        self.v[off] &= ~value

    REGS = [*reg(0x410, "INTR_STATUS", reset=0x2000, write=clear)]


class SdHost(Device):
    """SD host controller, SDHCI register layout. Only the clock answers; no card is present."""
    name, base = "sdhci", 0x36000000

    def clock(self, off):  # bit 1 "internal clock stable" follows bit 0 "internal clock enable"
        return self.v[off] | (self.v[off] & 1) << 1

    REGS = [*reg(0x24, "PRESENT_STATE", reset=1 << 17, write=ignore),  # card state stable, nothing inserted
            *reg(0x2C, "CLOCK_CTRL", read=clock)]


DEVICES = [Gpio, Mxic, SdHost, NandGlue, Nand, CpuComm, Scu, GicCpu, PrivateTimer, Watchdog, GicDist, Pl310]

# --- firmware facts the tracer relies on (all found by disassembly, fw 1.31) ----

# Functions without a symbol on the boot path. The names are ours (docs/mmio.md says why).
TASK_ENTRY = 0x40740A1C  # entry of every C++ Task: r0 = Task object, calls vtable[2] (its Run), then ext_tsk
TASK_NAME = 0x18         # Task object: pointer to its name
NAMES = {
    0x4031232C: "dcache_clean_all", 0x40982A24: "pl310_clean_inv_all", 0x40748EB8: "intercpu_lock",
    0x40748EBC: "intercpu_unlock", 0x406B1B6C: "pl310_set_addr_filter", 0x408F66DC: "get_board_version",
    0x403152AC: "ptimer_start", 0x403152E0: "ptimer_wait", 0x4031255C: "shared_mem_init",
    0x40313884: "early_hw_init", 0x403132D0: "gic_setup", 0x40306776: "Dd_GIC_Init", 0x4031387C: "gic_irq_config",
    0x40313C00: "port_init_production", 0x403141A8: "port_init_board0", 0x40314750: "port_init_board1",
    0x40314CF8: "port_init_board2_3", 0x40313998: "led_blink", 0x406B1B64: "jump_to_sd_writer",
    0x4030F0EE: "gpv_remap", 0x40313A14: "mxic_init", 0x407450DC: "mxic_configure",
    0x40313BB8: "set_section_entry", 0x403124D8: "kernel_config_init", 0x40300204: "kernel_start",
    0x403158AC: "cre_tsk", 0x4034A340: "cre_sem", 0x403156DC: "cre_flg", 0x4034BC48: "cre_mbx",
    0x403154A8: "cre_mtx", 0x40A5C2A4: "cre_mbf", 0x40A5C3D0: "cre_mpf", 0x40A5C504: "cre_mpl",
    0x403570CC: "cre_cyc", 0x4041343C: "tick_timer_start", 0x404133A0: "tick_timer_setup", 0x404133EC: "tick_irq",
    0x40413348: "idle_wfi", 0x40342190: "cpucomm_lock_acquire", 0x403421BC: "cpucomm_lock_release",
    0x4036A4F8: "idle_loop", 0x4073FD9C: "task_startup", 0x40A4EFC4: "init_task", TASK_ENTRY: "Task::Entry",
    0x40A4F904: "RootFactory_build_phase", 0x40A504A0: "RootFactory_initialize_phase",
    # static tasks and cyclic handlers whose code is copied to RAM with .data: the Marvell WLAN driver
    **{a: "wlan_drv_task" for a in (0x41204778, 0x412088A4, 0x41207FC0, 0x41208820, 0x412035F4, 0x41203550,
                                    0x41203580, 0x412086F0)},
    0x412041F4: "wlan_drv_cyc", 0x412040D0: "wlan_drv_cyc_60s",
    0x404347B0: "httpd_task", 0x40422B90: "httpd_task", 0x40A592F4: "httpd_handler_task",
    0x40A59260: "httpd_handler_task",
}

# Every REALOS service calls an empty hook on entry, hook(class, fncd, args...), one hook per
# argument count, and leaves through an exit hook(class, fncd, ercd).
ITRON_ENTRY = range(0x4073FD14, 0x4073FD2C, 4)
ITRON_EXIT = 0x4073FD2C
# µITRON 4.0 function codes: name of -(first code of the row) and the ones that follow it.
_TFN = {
    0x05: "cre_tsk del_tsk act_tsk can_act sta_tsk ext_tsk exd_tsk ter_tsk chg_pri get_pri ref_tsk ref_tst "
          "slp_tsk tslp_tsk wup_tsk can_wup rel_wai sus_tsk rsm_tsk frsm_tsk dly_tsk",
    0x1B: "def_tex ras_tex dis_tex ena_tex sns_tex ref_tex cre_sem del_sem sig_sem - wai_sem pol_sem twai_sem ref_sem "
          "cre_flg del_flg set_flg clr_flg wai_flg pol_flg twai_flg ref_flg cre_dtq del_dtq - - snd_dtq psnd_dtq "
          "tsnd_dtq fsnd_dtq rcv_dtq prcv_dtq trcv_dtq ref_dtq cre_mbx del_mbx snd_mbx - rcv_mbx prcv_mbx trcv_mbx "
          "ref_mbx cre_mpf del_mpf rel_mpf - get_mpf pget_mpf tget_mpf ref_mpf set_tim get_tim cre_cyc del_cyc "
          "sta_cyc stp_cyc ref_cyc - rot_rdq get_tid - - loc_cpu unl_cpu dis_dsp ena_dsp sns_ctx sns_loc sns_dsp "
          "sns_dpn ref_sys",
    0x65: "def_inh cre_isr del_isr ref_isr dis_int ena_int chg_ixx get_ixx def_svc def_exc ref_cfg ref_ver iact_tsk "
          "iwup_tsk irel_wai iras_tex isig_sem iset_flg ipsnd_dtq ifsnd_dtq irot_rdq iget_tid iloc_cpu iunl_cpu "
          "isig_tim",
    0x81: "cre_mtx del_mtx unl_mtx - loc_mtx ploc_mtx tloc_mtx ref_mtx cre_mbf del_mbf - - snd_mbf psnd_mbf tsnd_mbf - "
          "rcv_mbf prcv_mbf trcv_mbf ref_mbf cre_por del_por cal_por tcal_por acp_por pacp_por tacp_por fwd_por "
          "rpl_rdv ref_por ref_rdv - cre_mpl del_mpl rel_mpl - get_mpl pget_mpl tget_mpl ref_mpl cre_alm del_alm "
          "sta_alm stp_alm ref_alm",
    0xC1: "acre_tsk acre_sem acre_flg acre_dtq acre_mbx acre_mtx acre_mbf acre_por acre_mpf acre_mpl acre_cyc "
          "acre_alm acre_isr",
}
TFN = {first + i: name for first, row in _TFN.items() for i, name in enumerate(row.split()) if name != "-"}
# Creation packets worth decoding: kind -> field names (u32 each).
PACKETS = {"tsk": ("atr", "exinf", "entry", "pri", "stksz", "stk"), "cyc": ("atr", "exinf", "entry", "period", "phase"),
           "alm": ("atr", "exinf", "entry"), "isr": ("atr", "exinf", "intno", "entry"), "inh": ("atr", "entry")}

IRQ_LINES = 224
IRQ_TABLE = 0x41011B88     # u32[224]: first-level handlers, indexed by the IRQ entry at 0x01004040
IRQ_SERVER = 0x41026130    # u32[224]: objects attached with InterruptServer::AttachInterrupt
IRQ_SERVER_STUB = 0x4073EEEC  # InterruptServer::IntHandler(irq), the tail of most first-level handlers
ARM_BX_LR = 0xE12FFF1E
ARM_LDR_PC_VENEER = 0xE51FF004
# Core baseline stubs that would falsify a run of the real kernel ("every caller is task 1", mutexes never block).
UNSTUB = ("get_tid", "Mutex::Lock", "Mutex::Unlock")
IRQ_NESTING = 0x410E3882   # u8: depth of interrupt handlers, kept by the IRQ entry


def s32(v):
    return v - (1 << 32) if v >> 31 else v


def arm_branch_target(emu, addr):
    """Target of an unconditional ARM `b` or a `ldr pc, [pc, #-4]` veneer at addr, else None."""
    word = emu.r32(addr)
    if word == ARM_LDR_PC_VENEER:
        return emu.r32(addr + 4)
    return (addr + 8 + (s32(word << 8 & 0xFFFFFFFF) >> 6)) & 0xFFFFFFFF if word >> 24 == 0xEA else None


# --- tracing -------------------------------------------------------------------

class Probe:
    def __init__(self, emu, devices, budget, depth, ticks):
        self.emu, self.budget, self.max_depth, self.ticks_left = emu, budget, depth, ticks
        self.symbols = {addr & ~1: name for name, addr in reversed(emu.symbols.items())}
        self.gic_cpu = next((d for d in devices if type(d) is GicCpu), None)
        self.insns = 0           # executed so far (block bytes / 4, like the core's budget)
        self.next_tick = TICK_INSNS
        self.irq_due = False     # a tick waits for the CPU to unmask IRQs
        self.ticks = 0
        self.calls = []          # (depth, addr) on the boot stack, depth <= max_depth
        self.named = []          # (task, addr): first entry of every function that has a symbol
        # every function entered through a call, plus the ones we named and the iTRON service symbols
        # (those sit a few instructions into their function; tail-called services are not seen as calls)
        self.entries = {MAIN, *NAMES, *(a for a, name in self.symbols.items() if name in TFN.values())}
        self.task = 0            # task whose stack is in use; 0 = boot and kernel stacks
        self.stacks = {0: []}    # task -> shadow stack of (return address, sp at entry)
        self.frames = self.stacks[0]
        self.bounds = (0, 0)     # stack range of self.task
        self.tasks = {}          # tskid -> packet dict
        self.task_entry = {}     # entry address -> {exinf: tskid}, until the task first runs
        self.started = []        # tskid in order of first run
        self.objects = []        # (kind, id, packet dict or None, return addresses into the service's callers)
        self.services = Counter()
        self.pending = {}        # service name -> (arg0, arg1, callers) between entry and exit hook
        self.prev_end = 0
        self.blocks = {}         # MMIO block -> stats
        self.polls = Counter()   # (pc, addr) -> reads spent polling
        self.other = []          # core events that are not MMIO, stubs or SVCs
        self.svcs = Counter()    # SVC number -> count (6 and 7 are not reported by the core)
        self.writes = []         # (pc, addr, value) for devices with log_writes
        self._logged = [(d.base, d.base + 0x1000) for d in devices if d.log_writes]
        self._run = (None, 0, 0)  # reads of one register from one block: ((pc, addr), reads, same value in a row)
        self._value = 0
        self._sorted = []
        emu.uc.hook_add(UC_HOOK_BLOCK, self._on_block)
        emu.uc.hook_add(UC_HOOK_INTR, self._on_intr)  # after the core's own hook, which only logs

    def _exception(self, uc, mode, lr, vector):
        """ARM exception entry: bank lr and spsr, mask IRQs, enter the vector in ARM state."""
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        uc.reg_write(UC_ARM_REG_CPSR, cpsr & ~0x0600FC3F | 0x80 | mode)
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_LR, lr)
        uc.reg_write(UC_ARM_REG_PC, vector)
        self.prev_end = 0  # or the vector would look like the target of a call

    def _on_intr(self, uc, intno, _):
        """Take the SVC exception for real, so the firmware's handler and dispatcher run."""
        if intno == EXCP_SWI:
            self._exception(uc, 0x13, uc.reg_read(UC_ARM_REG_PC), SVC_VECTOR)

    def _on_block(self, uc, addr, size, _):
        self.insns += size >> 2
        if self.insns >= self.budget:
            self._stop(uc, f"budget exhausted at {self.where(addr)}")
        if addr == IDLE_WFI:
            if not self.ticks_left:
                self._stop(uc, f"idle: every task waits, wfi at 0x{addr:08x}; only an interrupt can continue")
            self.irq_due = True
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))  # wfi returns: the tick is pending
            return
        if self.ticks_left and (self.irq_due or self.insns >= self.next_tick):
            self.irq_due = True
            # not inside a stub's nested call (the Log stub runs vsprintf), not on a block a stub just replaced
            if (not uc.reg_read(UC_ARM_REG_CPSR) & 0x80 and self.emu._depth == 1
                    and uc.reg_read(UC_ARM_REG_PC) == addr):
                self.irq_due = False
                self.ticks_left -= 1
                self.ticks += 1
                self.next_tick = self.insns + TICK_INSNS
                self.gic_cpu.pending.append(TICK_IRQ)
                self._exception(uc, 0x12, addr + 4, IRQ_VECTOR)  # the handler returns with subs pc, lr, #4
                return
        frames = self.frames
        if frames and frames[-1][0] == addr:
            frames.pop()
        if addr in self.task_entry:
            waiting = self.task_entry[addr]  # r0 is exinf, or the sta_tsk start code: then a lone candidate is it
            tskid = waiting.pop(uc.reg_read(ARG_REGS[0]), None) or (waiting.popitem()[1] if len(waiting) == 1 else 0)
            if tskid:
                self.started.append(tskid)
            if not waiting:
                del self.task_entry[addr]
        lr = uc.reg_read(UC_ARM_REG_LR) & ~1
        # a call: the previous block ended in bl/blx, so lr points just past it
        if lr == self.prev_end and addr != lr:
            sp = uc.reg_read(UC_ARM_REG_SP)
            if not self.bounds[0] <= sp < self.bounds[1]:
                frames = self._switch_stack(sp)
            while frames and frames[-1][1] <= sp:  # returned unseen (tail call, longjmp)
                frames.pop()
            frames.append((lr, sp))
            if addr not in self.entries:
                self.entries.add(addr)
                if addr in self.symbols:
                    self.named.append((self.task, addr))
            if not self.task and len(frames) <= self.max_depth:
                self.calls.append((len(frames), addr))
            if addr in ITRON_ENTRY:
                self._on_service(uc, addr)
        if addr == ITRON_EXIT:  # usually reached by a tail branch, so not a call
            self._on_service(uc, addr)
        self.prev_end = addr + size
        if len(self.emu.events) >= FOLD_EVERY and (stuck := self.fold()):
            self._stop(uc, stuck)

    def _stop(self, uc, why):
        """End the run, with the shadow stack of whoever runs now selected for the backtrace."""
        before = self.task, self.bounds, self.frames
        self._switch_stack(uc.reg_read(UC_ARM_REG_SP))
        if not self.task:  # an exception handler's stack: the task it interrupted is the last one seen
            self.task, self.bounds, self.frames = before
        raise Stop(why)

    def _switch_stack(self, sp):
        """Shadow stacks are kept per task stack, so a backtrace survives a dispatch."""
        self.task, self.bounds = 0, (0, 0)
        for tskid, t in self.tasks.items():
            if t["stk"] <= sp <= t["stk"] + t["stksz"]:
                self.task, self.bounds = tskid, (t["stk"], t["stk"] + t["stksz"] + 1)
        self.frames = self.stacks.setdefault(self.task, [])
        return self.frames

    def _on_service(self, uc, hook):
        _, fncd, a0, a1 = (uc.reg_read(r) for r in ARG_REGS)
        name = TFN.get(-s32(fncd), f"fn_{fncd:x}")
        if hook != ITRON_EXIT:
            self.services[name] += 1
            if name.startswith(("cre_", "acre_", "def_inh")):
                # frames: [..., callers of the service, the service, this hook]
                self.pending[name] = (a0, a1, [ret for ret, _ in self.frames[-4:-1]][::-1])
            return
        if name not in self.pending:
            return
        arg0, arg1, callers = self.pending.pop(name)
        # cre_xxx(id, packet) returns an error code, acre_xxx(packet) returns the new id
        ident, packet = (s32(a0), arg0) if name.startswith("acre_") else (arg0, arg1)
        if ident <= 0 and name.startswith("acre_"):
            return
        kind = name[-3:]
        fields = PACKETS.get(kind)
        obj = dict(zip(fields, struct.unpack(f"<{len(fields)}I", self.emu.read(packet, 4 * len(fields))))) if fields else None
        self.objects.append((kind, ident, obj, callers))
        if kind == "tsk":
            self.tasks[ident] = obj
            self.task_entry.setdefault(obj["entry"] & ~1, {})[obj["exinf"]] = ident

    def fold(self):
        """Move the core's events into the per-block MMIO summary. Returns a message when a poll is stuck."""
        events, self.emu.events = self.emu.events, []
        for kind, pc, addr, value in events:
            if kind not in ("mmio_r", "mmio_w"):
                if kind == "svc":
                    self.svcs[addr] += 1
                elif kind != "stub":
                    self.other.append((kind, pc, addr, value))
                continue
            rw = kind[-1]
            st = self.blocks.setdefault(addr & -BLOCK, {"pc": pc, "r": 0, "w": 0, "regs": {}})
            st[rw] += 1
            r = st["regs"].setdefault(addr, {"r": 0, "w": 0, "rv": [], "wv": [], "pc": pc})
            r[rw] += 1
            if value not in r[rw + "v"] and len(r[rw + "v"]) < 4:
                r[rw + "v"].append(value)
            if rw == "w":
                if len(self.writes) < WRITE_LOG_MAX and any(lo <= addr < hi for lo, hi in self._logged):
                    self.writes.append((pc, addr, value))
                # a write to the polled register means read-modify-write, not a poll; a write
                # elsewhere does not end one ("read status, write ack" loops are polls too)
                if self._run[0] == (pc, addr):
                    self._run = (None, 0, 0)
                continue
            key, n, same = self._run
            if key == (pc, addr):
                same = same + 1 if value == self._value else 1
                self._run = (key, n + 1, same)
                if same == STALL_READS:
                    self.polls[key] += n + 1
                    self._run = (None, 0, 0)
                    return f"stuck polling 0x{addr:08x} (reads 0x{value:x}) at {self.where(pc)}"
            else:
                if n >= POLL_MIN:
                    self.polls[key] += n
                self._run = ((pc, addr), 1, 1)
            self._value = value

    def finish(self):
        self.fold()
        key, n, _ = self._run
        if n >= POLL_MIN:
            self.polls[key] += n

    def name(self, addr):
        """Name of a function entry: our table, an exact symbol, or sub_<addr>."""
        addr &= ~1
        return NAMES.get(addr) or self.symbols.get(addr) or f"sub_{addr:08x}"

    def where(self, pc):
        """pc as function+offset, using the entries seen in this run (the symbol file is sparse)."""
        if len(self._sorted) != len(self.entries):
            self._sorted = sorted(self.entries)
        i = bisect.bisect_right(self._sorted, pc) - 1
        entry = self._sorted[i] if i >= 0 else 0
        if pc - entry >= WHERE_MAX:
            return f"0x{pc:08x}"
        return self.name(entry) + (f"+0x{pc - entry:x}" if pc != entry else "")


# --- report --------------------------------------------------------------------

def hexes(values):
    return ",".join(f"{v:x}" for v in values)


def chain(probe, rets):
    return " < ".join(probe.where(ret) for ret in rets)


def print_calls(probe):
    print("\n== boot trace: calls on the boot stack in order, indented by depth ==")
    calls, i = probe.calls, 0
    while i < len(calls):
        # collapse a call, or a pair of calls (lock/unlock), that repeats
        for period in (1, 2):
            repeat = 1
            while calls[i:i + period] == calls[i + repeat * period:i + (repeat + 1) * period]:
                repeat += 1
            if repeat > 1:
                break
        else:
            period = 1
        for depth, addr in calls[i:i + period]:
            print(f"{'  ' * depth}0x{addr:08x} {probe.name(addr)}" + (f"  x{repeat}" if repeat > 1 else ""))
        i += period * repeat
    print("\n== named functions in order of first entry (task id: 0 = boot/kernel) ==")
    for task, addr in probe.named:
        print(f"task {task:2}  0x{addr:08x} {probe.name(addr)}")


def print_itron(probe):
    print("\n== iTRON (REALOS) ==")
    print("objects created: " + ", ".join(f"{n} {kind}" for kind, n in Counter(o[0] for o in probe.objects).items()))
    print("service calls: " + ", ".join(f"{name} {n}" for name, n in probe.services.most_common()))
    emu = probe.emu
    print("\ntasks (atr 2 = TA_ACT, ready at creation; a C++ Task shows its name and Run method):")
    for kind, ident, t, callers in probe.objects:
        if kind != "tsk":
            continue
        what = f"entry 0x{t['entry']:08x} {probe.name(t['entry'])}"
        if t["entry"] == TASK_ENTRY:
            what = f"{emu.cstr(emu.r32(t['exinf'] + TASK_NAME))}  run 0x{emu.r32(emu.r32(t['exinf']) + 8):08x}"
        ran = "never ran"
        if ident in probe.started:
            frames = probe.stacks.get(ident, [])[-4:]
            ran = f"ran #{probe.started.index(ident) + 1}, now in " + " < ".join(probe.where(ret) for ret, _ in reversed(frames))
        print(f"tsk {ident:3}  pri {t['pri']:2}  {what}  stack 0x{t['stk']:08x}+0x{t['stksz']:x}  atr {t['atr']:x}"
              f"  by {chain(probe, callers)}  {ran}")
    print("\nhandlers (cyc: period and phase in ticks):")
    for kind, ident, h, callers in probe.objects:
        if kind != "tsk" and h:
            extra = "  ".join(f"{k} 0x{v:x}" for k, v in h.items() if k != "entry")
            print(f"{kind} {ident:3}  entry 0x{h['entry']:08x} {probe.name(h['entry'])}  {extra}  by {chain(probe, callers)}")


def irq_handler(probe, n):
    """What the first-level table does with IRQ n."""
    emu = probe.emu
    stub = emu.r32(IRQ_TABLE + 4 * n) if n < IRQ_LINES else 0
    if not stub or emu.r32(stub) == ARM_BX_LR:
        return "no handler"
    if target := arm_branch_target(emu, stub):
        while not target & 1 and (further := arm_branch_target(emu, target)):  # veneers chain
            target = further
        return "direct, empty" if not target & 1 and emu.r32(target) == ARM_BX_LR else f"direct {probe.name(target)}"
    if arm_branch_target(emu, stub + 16) != IRQ_SERVER_STUB:
        return f"handler 0x{stub:08x}"
    obj = emu.r32(IRQ_SERVER + 4 * n)
    if not obj:
        return "InterruptServer, nothing attached"
    return f"InterruptServer -> {probe.name(emu.r32(emu.r32(obj) + 8))} (object 0x{obj:08x})"


def print_irqs(probe, devices):
    gic = next((d for d in devices if type(d) is GicDist), None)
    if not gic:
        return
    print(f"\n== interrupts: GIC distributor ICDDCR={gic.v[0]:x}, CPU interface "
          + ", ".join(f"{d.names[d.base + off].split('.')[-1]}={d.v[off]:x}" for d in devices if type(d) is GicCpu
                      for off in (0, 4, 8)) + " ==")
    enabled = {n: rest for n, *rest in gic.irqs()}
    attached = {n for n in range(IRQ_LINES) if probe.emu.r32(IRQ_SERVER + 4 * n)}
    for n in sorted(enabled.keys() | attached):
        state = "prio 0x{:02x}  cpu mask {:x}  {}".format(*enabled[n][:2], "edge" if enabled[n][2] else "level") \
            if n in enabled else "masked"
        print(f"irq {n:3}  {state:32}  {irq_handler(probe, n)}")
    print("\n== timers ==")
    for dev in devices:
        if isinstance(dev, PrivateTimer):
            print(f"{dev.name} 0x{dev.base:08x}: " + "  ".join(f"{name}={dev.v[off]:x}" for off, name, *_ in dev.REGS))
            for pc, addr, value in probe.writes:
                if dev.base <= addr < dev.base + 0x20 and addr - dev.base in (0, 8) and value:
                    print(f"    {dev.names[addr]} = 0x{value:x} at {probe.where(pc)}")


def print_mmio(probe, devices, all_regs):
    names = {addr: f"{dev.name}.{name}" for dev in devices for addr, name in dev.names.items()}
    print("\n== MMIO by 64 KB block ==")
    for base, st in sorted(probe.blocks.items()):
        models = ", ".join(f"{d.name} 0x{d.base:08x}" for d in DEVICES if d.base & -BLOCK == base)
        print(f"0x{base:08x}  r={st['r']} w={st['w']}  first pc {probe.where(st['pc'])}" + (f"  [{models}]" if models else ""))
        regs = sorted(st["regs"].items(), key=lambda kv: -(kv[1]["r"] + kv[1]["w"]))
        for addr, r in sorted(regs if all_regs else regs[:TOP_REGS]):
            print(f"    0x{addr:08x} {names.get(addr, ''):14} r={r['r']}[{hexes(r['rv'])}] w={r['w']}[{hexes(r['wv'])}]"
                  f"  {probe.where(r['pc'])}")
        if not all_regs and len(regs) > TOP_REGS:
            print(f"    ... {len(regs) - TOP_REGS} more registers (--regs)")
    print("\n== polling loops (one register read repeatedly from one block) ==")
    for (pc, addr), n in probe.polls.most_common():
        print(f"0x{addr:08x} {names.get(addr, ''):14} {n} reads at {probe.where(pc)}")


def main(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py bootprobe", description=__doc__.split("\n\n")[0])
    ap.add_argument("--budget", type=lambda s: int(s, 0), default=20_000_000, help="instruction budget")
    ap.add_argument("--depth", type=int, default=2, help="call depth of the boot trace")
    ap.add_argument("--ticks", type=int, default=0, help="go past the first idle: deliver up to N tick interrupts "
                    "(IRQ 30), one per idle and one per 20k busy instructions")
    ap.add_argument("--out", action="store_true", help="print the firmware's own log output")
    ap.add_argument("--regs", action="store_true", help="list every register touched, not the busiest per block")
    ap.add_argument("--raw", action="store_true", help="no register models: every MMIO read returns 0")
    opts = ap.parse_args(argv)
    emu = Emu()
    for name in UNSTUB:
        emu._stubs.pop(emu.resolve(name) & ~1)
    # the core's sns_ctx says "task context" always; keep that (printf needs it early) except inside handlers
    emu.stub("sns_ctx", lambda emu: emu.read(IRQ_NESTING, 1)[0] != 0)
    devices = [] if opts.raw else [cls() for cls in DEVICES]
    for dev in devices:
        dev.install(emu)
    cpsr = emu.uc.reg_read(UC_ARM_REG_CPSR)
    for mode, sp in MODE_STACKS:
        emu.uc.reg_write(UC_ARM_REG_CPSR, mode)
        emu.uc.reg_write(UC_ARM_REG_SP, sp)
    emu.uc.reg_write(UC_ARM_REG_CPSR, cpsr)
    probe = Probe(emu, devices, opts.budget, opts.depth, 0 if opts.raw else opts.ticks)
    try:
        # the probe stops at the budget itself (it then still knows who was running); the core's is a backstop
        r0 = emu.call(MAIN, budget=opts.budget + 1_000_000, timeout_s=3600)
        stop = f"emulation ended without an error (main returned or a wfi outside the idle loop), r0 = 0x{r0:x}"
    except (EmuError, Stop) as e:
        stop = str(e).split("\nlast blocks")[0]
    probe.finish()
    print(f"stop: {stop}")
    print(f"ran about {probe.insns} instructions, {probe.ticks} tick interrupts delivered")
    print(f"in task {probe.task}: " + " < ".join(probe.where(ret) for ret, _ in reversed(probe.frames[-12:])))
    print_calls(probe)
    if opts.out:
        print("\n== firmware output ==\n" + "".join(emu.out))
    print("\n== other events ==")
    print("svc calls (0 dispatch, 3 unlock, 4 lock, 5 idle): " + ", ".join(f"svc {n}: {c}" for n, c in sorted(probe.svcs.items())))
    for kind, pc, addr, value in probe.other[:40]:
        print(f"{kind} at {probe.where(pc)}: 0x{addr:08x} 0x{value:x}")
    print_itron(probe)
    print_irqs(probe, devices)
    print_mmio(probe, devices, opts.regs)
    return 0


assert (TFN[0x05], TFN[0x7D], TFN[0xAD], TFN[0xC1]) == ("cre_tsk", "isig_tim", "ref_alm", "acre_tsk"), "TFN table shifted"
