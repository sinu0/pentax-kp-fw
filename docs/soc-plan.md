# Level-2 system emulator: plan (fw 1.31)

> **Historical (retired 2026-11-30, decision #38).** The Python level-2 emulator (`emu/soc`, `kpemu.py soc run`/`soc view`)
> is gone; QEMU (`docs/qemu-plan.md`) does its job. The platform facts below still hold. The `emu/soc/...` files named here and in `qemu/` comments
> are in git: `git show 43767fb:emu/soc/<path>`. What QEMU, Studio and the tests still use moved to `emu/kp/`
> (`keys.py`, `frame.py`, `viewer.py`, `fatimage.py`, `nand.py`).

Source: planner reconnaissance (Fable, xhigh), 2026-11-25. Tags: **V** verified by disassembly or prototype, **V1** taken from level-1 files, **I** inferred.

**Decision.** Stay on Unicorn + Python. Each core gets its own `Uc` instance, and the cores share RAM. We write exception entry, the GIC, the A9 timers and IRQ injection ourselves. A ~150-line prototype boots the DC image from 0x40300000 through MMU setup, scatterload, `main`, kernel start, 5110 tick IRQs and the idle `wfi`. The run is deterministic, and the prototype also starts CC on a second instance.

We stay on Unicorn because the four external chips and the NAND stack have to be faked at service level, which is natural in Python and awkward in QEMU. QEMU remains the fallback; the switch criteria are in section 4.

## 1. Corrections to earlier assumptions

- There are four processors:
  - DC on CPU0;
  - CC on CPU1;
  - an external Renesas RX113 power/IO MCU (the firmware calls it "CPU"; its image is the 0x7e0200 partition, `subcpu.bin`);
  - a shake-reduction IC ("SRIC").
  - The DC talks to each through its own stack: `CoreCommunicationService` (CC, shared memory), `CpuCommunication` (RX113: SIO plus handshake ports, log format `#D->C CMD=%02x PCK=%02x`) and `SricCommunication*`.
- Resources come from on-board NAND FAT drives A, B, E and J. Drive C: is the SD card. The stack is `FileSystemServiceFactory` → `VirtualFileSystem` → `FatFileSystemWrapper` / `ExFatFileSystemWrapper`.
- The RTOS tick comes from the A9 private watchdog in timer mode (V).
- Unicorn never delivers guest exceptions. We must enter SVC, IRQ and abort ourselves (V).
- Unicorn's Cortex-A9 starts non-secure (SCR = 1). The guest then cannot clear CPSR.F, and the kernel's "CPU locked" test is always true. Fix: write SCR = 0 before boot (V). Level 1 has the same latent issue.
- Slicing `emu_start` with `timeout=` diverges (V). Slice with `count=` only.
- The SoC is a Socionext Milbeaut M-7M (source paths `M7M_API/.../dd_gic.c`, `dd_top.c`, `dd_csio.c`, `dd_uart.c`, `dd_hdmac1.c`, `dd_gpv.c`, `dd_relc.c`, `im_mxic.c`).
- The DC has its own key emulation: `SW_menu` and the other `SW_*` commands. Button injection needs neither CC nor GPIO.

## 2. Verified platform facts

### Reset and `main` (DC)

**Reset (V).** Both cores enter at 0x40300000 and branch on MPIDR & 0xf (0x40300028, 0x40300180).

CPU0:
1. Clears [0x413ffff0].
2. Sets up PL310 and SCU.
3. Copies the L1 table and enables the MMU.
4. Sets VBAR = 0x01004000.
5. Sets the mode stacks:

   | Mode | Stack |
   |---|---|
   | UND/ABT | 0x41083168 |
   | SVC | 0x010047b0 |
   | FIQ | 0x01004bf0 |
   | IRQ | 0x01004bb0 |
   | SYS | 0x010065b0 |
6. Jumps 0x403122a0 → scatterload → `main`.

CPU1:
1. Does the same MMU setup.
2. Waits in `wfe` at 0x403001d4 until [0x413ffff0] == 1.
3. Branches `bx 0x40020000` to the CC entry (VBAR 0x01007000, SYS stack 0x01009580).

**L1 table (V).**
- Flat mapping, VA = PA.
- 0x01100000 and 0x01200000 alias 0x01000000.
- 0x00000000..0x01000000 has no access, so NULL dereferences abort.
- 0xc0000000..0xd0000000 is an identity-mapped RAM alias (I).
- 0x30000000 +16 MB and 0x34000000 +16 MB are executable normal memory.

**`main` at 0x40313a3c (V):**
1. Reads the board version from four strap bits: 0xD000202C bits 4,3 and 0xD0002028 bits 1,0. The reader is 0x408f66dc; the value is cached at 0x41011b61. It selects a pin-init routine:

   | Board version | Routine |
   |---|---|
   | 0 | 0x403141a8 |
   | 1 | 0x40314750 |
   | 2 or 3 | 0x40314cf8 |
   | other | 0x40313c00 (likely production, I) |
2. Checks boot pins. If 0xD0002000 bit 5 and 0xD0002034 bit 1 are both 0, it jumps to the loader at 0x40000000, which ends in the SD Writer. So PDR0 bit 5 must be 1.
3. Sets `[0x3f000040] |= 0x80`, then runs MXIC init (0x407450dc) and 0x40a2ff60.
4. Releases CPU1: writes [0x413ffff0] = 1, sets the L1 entry for 0x41300000 to 0x41304c22, then `sev`.
5. 0x40300204: `cps #0x12; b 0x403695cc` (kernel start).

The init task 0x40a4efc4 then runs `RootFactory` stages 0..4 (V1). The first log lines are `BoardVer : %02X`, `System is started`, `BasicFactory is started`.

### Exceptions, interrupts, tick

**Vectors at 0x01004000 (V).**

| Vector | Address |
|---|---|
| undef | 0x01004138 |
| svc | 0x01004210 |
| pabt | 0x01004144 |
| dabt | 0x01004150 |
| irq | 0x01004040 |
| fiq | 0x01004134 |

**SVCs.**
- SVC 6..21 are handled in low RAM (V):

  | SVC | Action |
  |---|---|
  | 6 | restore I from r0 |
  | 7 | return the old CPSR and set I |
  | 8..13 | cache operations |
  | 14 | dsb |
  | 15 | CPU id |
  | 16 | TTBR0 |
  | 17 / 18 | clear / set SCTLR C+M |
  | 19 | set VBAR |
  | 20 / 21 | ACTLR |

- SVC 0..5 go to the kernel at 0x4073ff08: 3 unlock, 4 lock, 5 idle (`wfi` at 0x40413348).
- Tasks run in USR mode.

**IRQ handler at 0x01004040 (V).**
1. Reads IAR at 0xF810010C.
2. For id ≤ 223, calls handler table 0x41011b88[id] in SYS mode with IRQs enabled.
3. Writes EOI to 0xF8100110.
4. Related state: nesting counter 0x410e3882, delayed-dispatch flag 0x410e3881 → 0x4073ff88, dispatch-enabled flag 0x410e3880.

**GIC (V).**
- Distributor at 0xF8101000, init 0x40306776.
- CPU interface at 0xF8100100, init 0x40306704: PMR 0xF8, BPR 2, then drains IAR until it reads 1023. IAR must return 1023 when idle.

**Tick (V).**
- Watchdog 0xF8100620: load 0x18893, auto-reload, IRQ enabled. Setup 0x404133a0; ISR 0x404133ec → 0x40316998; GIC id 30.
- System time is a u64 at 0x410120c8.
- The private timer at 0xF8100600 is used only for busy-wait delays (0x403152ac, 0x403152e0).
- Enabled early: PPIs 27, 29 and 30, plus 83 SPIs.

### Inter-CPU

- Hardware lock at 0xFFF50200 (16 locks at 0xFFF50100 + 0x80·i) (V):
  - write your id (DC 0x4000, CC 0x8000) and read it back;
  - `+0x900` bit 2 must be 0;
  - `wfe` on failure, `sev` on release.
- CC has its own banked watchdog tick and `wfi` idle at 0x400e20cc.
- CC claims SPIs 50, 61, 93, 95, 129, 130, 133, 154, 155, 188, 200, 208, 209 and 216.
- Open: the core-to-core notification mechanism; an SGI sender exists at 0x403069d0 but no caller was found.
- DC very likely depends on CC (I).

### Peripherals

Needed up to the current frontier, in order of first access:

| Address | Peripheral | Minimal behaviour |
|---|---|---|
| 0xF8102000 | PL310 | +0x77c/+0x7bc/+0x7fc read 0 |
| 0xF8100000 | SCU | storage |
| 0xD0002000 | GPIO (Milbeaut PDR/DDR/...) | PDR0 bit 5 = 1; straps = board version |
| 0xD0001000 | clock/reset `Dd_Top` | storage; +0x34 bit 5 gates MXIC |
| 0xD0000000 | chip top | storage |
| 0x31000000 | boot checkpoint (byte 0xdb) | ignore |
| 0x3F000000 | unknown handshake | bits 16 and 8 follow bit 0; +0x40 bit 7 |
| 0x20010000, 0x24130000 | MXIC arbiter | +0x24 bit 0 = 1 |
| 0x2C090000 + 0x10·ch | USIO; ch5 = debug UART, ch1 = CSIO to RX113 (I) | status bits 1,0 = TX ready; bit 2 = RX full |
| 0x2C011000 + 0x10·n | 10 reload timers | storage |
| 0x2C012000 | PWM | storage |
| 0x36000000 | SDHCI | +0x24 = 0x000A0000 (stable, no card); +0x2c bit 1 follows bit 0 |
| 0xFFF6F000 | external interrupt unit | storage |
| 0x32800000, 0x33000000 | NAND controller (Denali-like, I) | +0x410: bit 13 done, bit 3 error, write-1-to-clear. **Current frontier.** |

Touched later (from a run with the F-bit fault, so this is a census, not a boot order):
- RTC 0xD0003000 (bit 7 = ready), 0xD0004000, 0xD0005000.
- 0x2C013000/0x2C014000/0x2C080000.
- Image macros: 0x20000000, 0x20020000..0x2002A000, 0x20040000, 0x20060000, 0x20080000, 0x200A0000.
- JPEG 0x200D0000, RAW codec 0x200E0000; tables 0x24120000.., 0x24138000.
- Display units at 0x200C0000..0x200C3000 and 0x200C4000..0x200C7000; the +0x1000 block has about 126 registers.

### Input

- `SW_menu` (0x40a57fe0) calls 0x40a57538(0x22, value), which calls 0x40374b78(service, id, value).
- `SW_keonly`, `SW_kereset`, `SW_kedata` and `SW_kelog` control key-emulate-only mode.
- The shell loads command names from `A:\cmd_dc.txt` (`Shell::RegisterCommand` 0x4073dc78).

### Unicorn 2.1.4 quirks (V)

| Quirk | Handling |
|---|---|
| No exception delivery | emulate entry (section 3) |
| SCR resets to 1 | write SCR = 0 via CP_REG (15,0,0,1,1,0,0) before boot |
| `timeout=` slices corrupt execution | use `count=` only |
| `wfi` returns from `emu_start` with PC after the instruction | gives idle detection |
| `wfe` raises `UC_ERR_INSN_INVALID` with PC after the instruction | treat as yield (6 sites) |
| MPIDR reads 0x80000000 and writes are ignored | CPU1 fix-ups at 0x4030002c, 0x40300184, 0x40201204, 0x010074f4 |
| VBAR via CP_REG reads 0 when sec=0 | read both and take the non-zero value |
| FAR reads 0 after an abort | take the address from the memory hook |
| A code hook can fire twice at a slice end | make hooks idempotent |
| `UC_HOOK_CODE` with begin = end = addr is free | use it for stub dispatch |
| Two `mem_map_ptr` regions can share one host buffer | use it for the RAM alias and dual-core RAM |

## 3. Prototype results

Exception entry recipe:

```python
def exc(uc, mode, vec, lr):
    cpsr = uc.reg_read(UC_ARM_REG_CPSR)
    uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x0600FC3F) | mode | 0x80 | (0x100 if mode != 0x13 else 0))
    uc.reg_write(UC_ARM_REG_SPSR, cpsr); uc.reg_write(UC_ARM_REG_LR, lr); uc.reg_write(UC_ARM_REG_PC, vbar + vec)
# SVC: UC_HOOK_INTR intno 2 -> exc(uc, 0x13, 8, pc)
# IRQ: between slices when pending and CPSR.I == 0 -> exc(uc, 0x12, 0x18, next_pc + 4)
```

- **Single run:** reset to the SD-host poll in 0.2 s, 4558 SVCs, deterministic.
- **Count slices of 200 000 instructions with IRQ 30:** 5110 IRQs, system time 5109, no fault.
- **Idle:** after `wfi`, single-step until I clears. Without this the clock starves.
- **Determinism:** two 400-slice runs give identical PC, IRQ count, system time, MMIO counts and RAM SHA-1.
- **Speed:** 482 MIPS free-running, 143 MIPS in count mode; about 1.2 M MMIO callbacks per second.
- **Dual core:** CPU1 is released, enters CC, initialises its GIC and tick, makes 43 SVCs, then data-aborts at 0x40029fe4 on a NULL log-ring pointer `[r4+0x10]`.

## 4. Architecture decision

Unicorn system emulator in Python, because:
1. Service-level fakes (RX113, SRIC, PPU, NAND/FAT, lens) are a one-line stub here.
2. The CPU-side gaps cost about 150 lines and are already proven.
3. Level-1 knowledge carries over unchanged.
4. Speed is enough: about 100 MIPS, with idle skipped.
5. Runs are deterministic.

Switch to QEMU if any of these happens:
- an unfixable Unicorn CPU bug;
- boot to GUI takes more than about 10 minutes of wall time after the poll fixes;
- dual-core interleaving is too coarse for the CC handshake.

To keep that switch cheap, devices are tables of read, write and irq handlers, which map directly onto QEMU `MemoryRegionOps`.

## 5. Design

- **Entry point:** `tools/kpemu.py soc ...` dispatches to `emu/targets/soc.py`, which drives the `emu/soc/` package. Level 2 never imports `Emu`; it shares only pure code: `load_symbols`, `emu/png.py`, `tools/icons.py`, `tools/pfw.py`.
- **Machine:**
  - shared host-buffer RAM: 1 GB at 0x40000000 with an alias at 0xc0000000, plus 1 MB of low RAM;
  - MMIO dispatch by page;
  - one `Cpu` per core.
- **Time:**
  - the virtual clock counts executed instructions; `--mips` (default 100) sets instructions per ms;
  - devices schedule events on the clock;
  - cores run alternating quanta of 20 000 instructions;
  - a core in `wfi` with nothing pending is skipped, and when both are idle the clock jumps to the next event.
- **Interrupts:**
  - the GIC keeps per-core pending and active state, banked PPIs, SPIs routed by ITARGETSR and SGIs by target list;
  - an IRQ is injected at a slice end when CPSR.I is clear;
  - when an IRQ is pending but masked, the core steps 1, then 16 instructions at a time.
- **Faults:** the run stops with a report giving PC symbol, fault address, registers and stack code pointers.
- **Devices:** one file per device in `emu/soc/devices/`. Every `Device` subclass that sets `base` is auto-loaded. Rows use the same format as `bootprobe.py`:
  ```python
  class Rtc(Device):
      name, base = "rtc", 0xD0003000
      REGS = [*reg(0x00, "STATUS", reset=0x80)]
  ```
  Unmodelled registers read 0 and ignore writes, counted per page.
- **Poll detector:** if the same register returns the same value more than 100 000 times, the run stops and reports the register, PC symbol and count.
- **Stubs:** one file per stub in `emu/soc/stubs/`, each with `install(machine)`. `cpu.stub(addr, fn)` registers a single-address code hook.
- **Log tap:** until the UART works, hooks on `Log` 0x40741954, `printf` 0x407425a4 and the asserts 0x40742290 / 0x40743b60 print the format string and raw arguments.
- **Board config:** a dict in `machine.py` (board version, default 4 (I); boot pins; mips), overridden by CLI flags.
- **Firmware input:**
  - `--root DIR` loads `DIR/main.bin` and serves `DIR/res/`;
  - `--fw FILE` runs `pfw.unpack` into a temp dir first, so the emulator boots exactly what the packer produced;
  - `--patch ADDR:HEX` pokes bytes after load.

### Core API (frozen after C0)

```python
class Machine:
    def __init__(self, root="unpacked", cores=1, mips=100, board=None)
    cpus: list[Cpu]; now_ms: float; log: list[str]
    def run(self, ms=None, until=None) -> str         # until: "idle" | regex on log | pc
    def at(self, ms, fn); def irq(self, n, level=1)
    def read(self, addr, n) -> bytes; def write(self, addr, data); def r32(self, addr) -> int; def cstr(self, addr) -> str
    def state_hash(self) -> str
class Cpu:
    def stub(self, addr, fn=None, ret=0); def arg(self, i) -> int; def reg(self, name) -> int
class Device: name, base, REGS; def irq(self, n, level=1); def at(self, ms, fn)
def reg(off, name, reset=0, read=None, write=None, count=1, step=4)
```

### Files and owners

| Files | Owner |
|---|---|
| `emu/targets/soc.py`, `emu/soc/{__init__,machine,cpu,device}.py`, `emu/soc/devices/a9.py`, `docs/soc.md` | C0 |
| `emu/soc/devices/{gpio,top,mxic,usio,timer32,pwm,exiu,rtc,sdhci}.py` | A |
| `emu/soc/stubs/{nand,files,flash}.py` | B |
| `emu/soc/stubs/{rx113,sric,ppu,i2c}.py` | C |
| `emu/soc/cc.py`, `emu/soc/stubs/corecomm.py` | D |
| `emu/soc/devices/disp.py`, `emu/soc/stubs/{rawcodec,dma,jpeg}.py`, `emu/soc/frame.py` | E |
| `emu/soc/keys.py` | F |

## 6. C0 core (sequential)

1. `cpu.py`:
   - Uc setup with SCR = 0;
   - exception entry, SVC via the INTR hook;
   - `wfe` catch and `wfi` detection;
   - count slices and masked-IRQ stepping;
   - stubs, fault report, CPU1 MPIDR fix-ups.
2. `machine.py`:
   - memory, MMIO page dispatch, clock and event queue;
   - core scheduling and `run` stop conditions;
   - poll detector, log tap, MMIO report, `state_hash`.
3. `device.py`: `Device`, `reg`, auto-load.
4. `devices/a9.py` and `hwsem.py`: SCU, GicCpu, GicDist, PrivateTimer, Watchdog, Pl310 and CpuComm, lifted from `bootprobe.py`, with per-core state and time from the machine clock.
5. `targets/soc.py`: `run [--root|--fw] [--cores N] [--ms N] [--until X] [--mips N] [--board-ver N] [--patch ..] [--mmio-report] [--break ADDR]` and `selftest`.
6. Temporary poll constants up to the NAND, each marked for A to replace.

Acceptance: `.venv/bin/python -I tools/kpemu.py soc selftest` exits 0, checking:
- on synthetic code, SVC round-trips, an IRQ is taken and returned from, and `cpsie f` clears F;
- the DC boot logs `BasicFactory is started`;
- after 1000 ms of guest time the system time is at least 990 and idle was entered;
- two runs give the same `state_hash`;
- with the NAND unmodelled, the run stops with a poll report on 0x32800410.

## 7. Parallel work packages

**A. Boot peripherals and UART**
1. Move `Gpio`, `Mxic` and `SdHost` from `bootprobe.py` and add the rest of the peripheral table. Remove C0's temporary constants.
2. `usio.py`: TX to stdout or `--uart FILE`, RX queue, TX/RX IRQs.
3. Turn on the firmware's UART logging: after `Log_Prepare` 0x407422fc, set +0x2a = 1 and +0x25 = 0 in the state at 0x41026540.
4. Loop: run to the next poll report, model it, record the register in `docs/mmio.md`.

Acceptance: `soc run --ms 2000 --uart -` prints `System is started` and `BasicFactory is started`, and the run does not stop on a poll of any device A owns.

**B. Storage**
1. `nand.py`: stub `CNandFlashDriver` at its method boundary so mount succeeds.
2. `files.py`: replace the file-service methods (locator 0x4073f0c0; Open +0x14, Close +0x18, Read +0x1c, GetSize +0x28; find Write, Seek, FindFirst and FindNext) to serve host files:
   - A, B, E → `<root>/res/...`
   - C → `--sdcard DIR`
   - J → a temp dir
3. `flash.py`: back `CFlashMemoryService` with one host file.

Acceptance: `soc run --until "FileSystem is started"` exits 0; the log shows opens of `E:\*.bin` and `A:\cmd_dc.txt` with the right sizes; editing a byte in `res/B/Mode.bin` changes what the firmware reads.

**C. External chips**
1. Log `#D->C` / `#C->D` traffic.
2. `rx113.py`: answer with acknowledgements and fixed data (power-on reason, mode dial, good battery).
3. `sric.py`, `ppu.py`, `i2c.py`: return success or a clean timeout.

Acceptance: `soc run --until "Service is initialized"` exits 0 with no `cpu startup step` error.

**D. CC core**
1. `--cores 2`: fix the abort at 0x40029fe4.
2. Bring CC to idle.
3. Find the inter-core notification.
4. Decide with evidence whether DC needs CC; if CC cannot run, fake it in `corecomm.py`.

Acceptance: `soc run --cores 2 --ms 2000` shows both cores ticking and idle, or `docs/soc.md` records the decision to fake CC with evidence.

**E. Display and frame dump**
1. `disp.py`: store writes to 0x200C0000..0x200C7FFF, decode the layer registers (field names come from `GUI_lcdreg`), raise vsync at 60 Hz.
2. `rawcodec.py`: stub `HuffmanDecode` with `tools/icons`.
3. `dma.py`: stub copy and fill with host memory moves.
4. `frame.py`: OSD layer → palette → PNG.
5. `jpeg.py`: only if needed.

Acceptance: `soc run --until frame --png <path>` writes a 720x480 PNG with at least 8 colours, and a second run produces an identical file.

**F. Input**
1. `--shell "SYS_tskt"` via the UART RX queue.
2. `keys.py`: `--keys "wait 500; SW_menu 1; wait 100; SW_menu 0"`.
3. Fallback: call 0x40a57538(id, value) from idle.

Acceptance: a frame captured after a menu key press differs from the M3 frame.

## 8. Milestones

| Milestone | Content |
|---|---|
| M1 | Reset to RTOS tick and idle (C0) |
| M2 | All five init stages run, UART log appears, `SYS_tskt` works (A, B, C, F1) |
| M3 | First GUI frame (E, plus D if needed) |
| M4 | Key injection changes the frame (F) |

## 9. Risks and fallbacks

| Risk | Fallback |
|---|---|
| RX113 protocol is opaque | fill `Cpu*InformationService` data and set the startup flag directly |
| CC needs hardware we cannot emulate | stub CC services; otherwise fake the DC side in `corecomm.py` and park CPU1 |
| File service has more users than expected | hook the FAT wrapper; last resort is a FAT image (`mformat`/`mcopy`) behind a block-level NAND stub |
| GUI needs image hardware | stub at the driver API; blank backgrounds are acceptable for M3 |
| Wrong board version | try `--board-ver` 0, 1, 2, 4 and 0xf and compare logs |
| Firmware decides to power off | fix the values reported by the RX113 / corecomm stubs |
| Boot is slow | give polled status registers their final value; otherwise apply the QEMU criteria |

## 10. Parallelism rules

- C0 lands first. After that, A–F run in parallel.
- The core API is frozen after C0; changes go through the integrator.
- Nobody edits `emu/core.py`, `tools/kpemu.py` or the level-1 targets.
- Device classes are copied from `bootprobe.py`, not imported.
- One owner per file.
- Run everything as `.venv/bin/python -I tools/kpemu.py soc ...`; no pip, no `-m`, no git commits, no `timeout=` in `emu_start`.
- Use a private scratch subdirectory `.../scratchpad/L2<letter>/`.
