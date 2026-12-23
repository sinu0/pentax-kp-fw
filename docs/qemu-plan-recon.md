# QEMU plan: reconnaissance (2026-11-25)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`.

Input for decision #27 (level-2 emulator moves to QEMU). The owner then changed the scope: **KP devices and the board are written in C**, like QEMU and qemu-expeed. Rust is not the target.

Marks: **[code]** = read in source. **[doc]** = read in project docs or headers. **[guess]** = ours, not checked.
Clones (outside the project): `/tmp/claude-1000/qemu-recon/qemu-src` (QEMU master at 11.1.91, 2026-11-24) and `/tmp/claude-1000/qemu-recon/qemu-expeed` (commit 0d8476d, 2026-11-11). Nothing was built or run.

## 1. Rust in QEMU: why not now (short)

- Latest stable is QEMU **11.1.0** (tag 2026-08-11, point release 11.1.3). 11.2.0-rc1 was tagged 2026-11-18. [code: tags]
- `rust/` has only two devices: `pl011` (1230 lines) and `hpet` (1210 lines), plus bindings (~12k lines). [code]
- `docs/devel/rust.rst` [doc]: the goal is `SysBusDevice` devices in safe Rust. Boards ("complete boards") are only a possible later goal, so a Rust board is not supported. The board must be C anyway.
- Binding status per that doc: qdev, sysbus, vmstate, memory, timer are "stable"; `migration::migratable` and `util::log` are "proof of concept". Rust is off by default (`rust="disabled"` in `configure`). It needs rustc >= 1.83, bindgen and a recent meson (the `configure` check wants 1.12 for Rust). [code]
- No Rust model of a timer, SDHCI, DMA or GIC exists to copy. Every KP device would be written from the bindings.
- Verdict: C. It matches qemu-expeed (all C), and Rust brings a toolchain and API risk for no gain on the first milestone.

## 2. qemu-expeed

Repo `github.com/abaeyens/qemu-expeed`, GPL-2.0-or-later, one commit in the clone, 2026-11-11 (README status 2026-11-08). The author says most C is LLM-written "slop" and is being cleaned. [doc]

Facts:
- **Target:** Nikon Z 6II, two Expeed 6 SoCs, each with 2 Cortex-A7 and a GIC-400. This is **not** an M10V/Milbeaut sibling at register level: it is GoPro GP1/GP2 style. [code: `expeed6.c`, `z6ii.c`]
- **QEMU version:** forks nothing; it copies files into an unpacked **QEMU 9.1.0** tree (`apply_and_build.sh`), applies 13 patches (1045 lines) and adds a Kconfig entry `Z6II`. [code] Porting to 11.x is needed: the QEMU header paths and APIs changed (the 11.x tree has `hw/core/qdev-properties.h`, `hw/core/sysbus.h`; qemu-expeed includes `hw/qdev-properties.h`).
- **Size:** 16329 lines of C, headers and patches in `qemu/`. Machine file `z6ii.c` 299 lines. `expeed6.c` 539 lines (cluster, 64-entry "stall breaker", installer). About 40 device files, many of them image pipeline (IIP, MIPU, H264, JPEG, sensor, ...) that we do not have. [code]
- **Firmware load:** the unpacked firmware is put into a 64 MB NOR-style image (`scripts/make_flash_image.py`), which `load_flash()` writes with `address_space_write_rom` at 0x10000000 and aliases at 0x0 with a stand-in loader (`ldr pc,[pc,#-4]`). The boot ROM is not modelled. The reset vector is simply the alias. [code]
- **Two SoCs:** two separate `MemoryRegion` roots ("expeed6.mas", "expeed6.sla"), one `AddressSpace` each, one GIC each, in **one QEMU process** (4 CPUs). `gic-cpu-index-base.patch` adds a `first-cpu-index` property to the GIC so a second GIC can serve CPUs 2..3. The link ("DualEngine"/LLI) is a device pair that has a peer pointer, plus alias windows between the roots (`expeed6_lli_link_clusters`, `expeed6_lli.c` 386 lines). [code]
  - For us: DC and CC are **two cores of one A9 MPCore sharing RAM**, so the problem is simpler. One root, one `a9mpcore`, two CPUs. We only need a different start state per core (see section 3).
- **Function hooks / firmware patches:** **none**. The code has no per-address hook. It patches QEMU instead: `idle-wfi.patch` (265 lines) makes the camera's busy idle loop halt a vCPU, matching **address and encoding** in `translate.c`; `spin-yield.patch` does the same for a spinlock retry branch. The author injects code through gdb (`drive_poweron.py`: hardware breakpoints, `restore ... binary`, setting registers, "hijack" of the idle PC). [code]
- **Input:** keyboard events. `z6ii_exmcu.c` registers a `qemu_input_handler`, maps QKeyCodes to buttons, and drives GPIO input bits or sends frames from a fake "Ex MCU". [code]
- **Display:** `expeed6_disp.c` (294 lines) uses `graphic_console_init` and `qemu_console_resize` (GTK or VNC). [code]
- **SD card:** `expeed6_sd.c` (136 lines): QEMU's `TYPE_SYSBUS_SDHCI` plus `TYPE_SD_CARD` and a register file for the Milbeaut vendor words at +0x100..+0x2ff. Image from the host. [code]
- **Test approach:** no unit tests. A Python driver (`drive_poweron.py`) starts QEMU with `-qmp unix:...`, `-gdb unix:...`, `-S`, `-icount shift=N,sleep=off`, and a gdb batch script with a timeline of pauses, pokes and calls. Verification is by screenshots and logs. Env vars configure the machine. [code]
- **Speed:** the README says the camera needs "about one minute" to live view and runs slower than real time. It uses `-icount` (single-threaded TCG) for determinism, and its patches try to recover speed lost to idle spinning. [doc + code]

Device reuse for the M-7M (our layouts: `emu/soc/devices/*.py`, `docs/mmio.md`):

| Block | qemu-expeed | Our M-7M | Verdict |
|---|---|---|---|
| USIO serial | `expeed6_uart.c`, 107 lines: only TX at +4 and LSR at +3, everything else "all ones" | `usio.py` 149 lines: SMR/SCR/ESCR/SSR/RDR/BGR/FCR/FBYTE, CSIO mode, RX queue, IRQs | Ours is richer. Port ours to C. The qemu-expeed file is no help. |
| Reload timers | `expeed6_timer.c`, 227 lines: different layout (12 channels at 0x2c010000, control at (n+1)*0x100) | `timer32.py` 115 lines: 10 timers at 0x2C011000, stride 0x10 (TMCSR/TMR/TMRLR1/2, as Linux `timer-milbeaut.c`) | Different layout. Not reusable. |
| SDHCI | QEMU generic SDHCI + vendor register file | `sdhci.py` 178 lines at 0x36000000, standard layout | QEMU's SDHCI is the base (see section 3). Copy the vendor-register-file idea only. |
| GPIO | `expeed6_gpio.c`, 255 lines, base 0x04282000 | `gpio.py` 43 lines, Milbeaut PDR/DDR at 0xD0002000 | Layout probably differs (their DIR at +0x100 is the same as our DDR +0x100 [guess]). Ours is tiny; rewrite. |
| EXIU | `expeed6_extint.c`, 171 lines: +0x08 REQSTA, +0x0c RAW, +0x10 clear, +0x14 polarity | `exiu.py`: MASK 0, SRCSEL 4, REQSTA 8, RAWREQSTA 0xC, REQCLR 0x10, LEVEL 0x14, EDGE 0x18, SIR 0x1C | **Same Socionext EXIU register order** (both cite `irq-sni-exiu.c`). Reusable as a base after adding our 20 lines and the GIC wiring. |
| XDMAC | `expeed6_xdmac.c`, 240 lines, 4 channels, descriptor mode | Not modelled (only debug commands use it, see `docs/soc.md`) | Not needed now. Keep for later. |
| Machine, GIC, CPU setup | `z6ii.c`, `expeed6.c` | `machine.py`, `a9.py` | Pattern only (A9 differs: use `a9mpcore`). |

Useful as patterns, not as code: keyboard handler (`z6ii_exmcu.c`), console (`expeed6_disp.c`), the "stall breaker" (an unmodelled MMIO window that reads all ones and reports a register read 64 times in a row). Our `device.py` poll detector does the same job and must be kept in the C bus (see table below).

## 3. What QEMU already gives for our SoC

Read in the 11.1.91 tree. [code]

| Need | In QEMU | Notes |
|---|---|---|
| Cortex-A9 MPCore private block | `hw/cpu/a9mpcore.c`, type `a9mpcore_priv`. Properties `num-cpu`, `num-irq`. Contains SCU (`a9scu.c`), GIC, global timer (`a9gtimer.c`), private timer + watchdog (`arm_mptimer.c`). | Same layout as ours: periphbase + 0x0 SCU, +0x100 CPU interface, +0x200 global timer, +0x600 private timer/wdt, +0x1000 distributor. Zynq (`xilinx_zynq.c`) and i.MX6 use it the same way. Ours is at 0xF8100000. PPIs 27/29/30 are wired inside it. |
| PL310 | `hw/misc/arm_l2x0.c` (type `l2x0`, "dummy L210/L220/PL310", cache id 0x410000c8) | Zynq maps it at periphbase + 0x2000 = our 0xF8102000. The firmware reads +0x77c/+0x7bc/+0x7fc (0 in ours): check what the dummy returns there. |
| Private timer clock | `arm_mptimer.c`: tick = `(prescaler+1) * 10 ns`, i.e. 100 MHz at prescaler 0, from `QEMU_CLOCK_VIRTUAL` | Ours assumes 100.5 MHz so reload 100499 = 1 ms. In QEMU it gives a 1.005 ms tick. Small but real. Fix only if it matters (patch the scale, or accept). [guess on effect] |
| SDHCI | `hw/sd/sdhci.c`, `TYPE_SYSBUS_SDHCI`, plus `TYPE_SD_CARD` from a `-drive` image | Covers the standard registers. Add the F_SDH30 vendor words (+0x100..+0x230) as a register file, like qemu-expeed. |
| Denali NAND | **none** (no `denali` file anywhere under `hw/`) | The NAND controller and the raw NAND must be ported (`nandc.py`, 151 lines). Many `stubs/nand.py`, `flash.py` hooks avoid it anyway. |
| Alias regions | `memory_region_init_alias` | Our 0xC0000000 alias of RAM, and the 0x01100000/0x01200000 aliases of 0x01000000: one alias region each. Cheap. |
| Two cores, different start images | The A9 has CPU1 held in `wfe` by the firmware itself (see `docs/soc-plan.md`): both cores enter at 0x40300000 and branch on MPIDR. | Do not model different images. Load `main.bin` once, let both reset at the same vector (set `reset-cbar`/start address, `arm-powered-off` not needed). The CC image at 0x40020000 is loaded by the firmware's own loader. QEMU's `cortex-a9` MPIDR gives cpu index in `a9mpcore`'s CPUs: check that CPU1 reads 1 in bits 0..3 (the Python emulator needs 3 MPIDR fix-ups only because of Unicorn). |
| Secure state | QEMU's A9 starts secure if `has_el3` (default for a9). | The Unicorn SCR=1 quirk disappears. |
| Exceptions | native | All 16 `quirk:` entries in `cpu.py` (exception entry, MPIDR, VBAR, DFAR, wfi/wfe, count slices) are gone with real TCG. |

### Replacing a firmware function at an address

The Python emulator has `cpu.stub(addr, fn)` (replace, return to lr) and `cpu.tap(addr, fn)` (observe). Counts in `emu/soc/stubs/*.py`: about **38 stubs and 35 taps**, many in the middle of a function (for example `dma.py START = 0x40433DAC`, "all set up, before the trigger write"), and the handlers read registers and guest memory, write RAM, schedule events and raise IRQs. The log tap on `Log`/`printf` and the trace of every known function entry are also hooks. Options:

| Option | Can do | Cannot / cost | Verdict |
|---|---|---|---|
| **TCG plugin** (C shared library, `-plugin`) | Plugin API version 7 [doc: `include/plugins/qemu-plugin.h`] has `qemu_plugin_register_vcpu_insn_exec_cb`, `qemu_plugin_read/write_register`, `qemu_plugin_set_pc` (does not return), `qemu_plugin_read/write_memory_vaddr` and `_hwaddr`. So stub = callback at the address: write r0, `set_pc(lr)`. Tap = callback, no pc change. No change to QEMU. | A plugin cannot call QEMU device APIs (raise a GIC line, `timer_mod`). It could write to a KP "hook" device through `qemu_plugin_write_memory_hwaddr` [guess, not checked for MMIO]. Per-instruction callbacks cost speed; a callback at a few dozen addresses is cheap. Mid-function stub (skip code to an address) works with `set_pc`. | Good first choice for taps and simple stubs. |
| **In-tree QEMU patch** (hook table, helper call at translation) | Full access: device state, IRQs, timers, any register. Precedent: qemu-expeed's address+encoding match in `translate.c` (`idle-wfi.patch`). | One more patch to keep on each QEMU update (qemu-expeed carries 13). | Use for hooks that need devices (most of the 38 stubs). Or build the hook table in a KP device and expose it through a small patch. |
| **Guest patch to a trapping MMIO access** (replace function entry with `ldr r12,=HOOK; ldr r0,[r12]; bx lr`, device read handler runs C) | No QEMU patch. Works at function entry (stubs with a return value in r0). | Needs 12+ bytes per site, cannot observe mid-function without relocating instructions, cannot set registers other than the load target [guess: TCG caches registers around MMIO helpers, writes to `env->regs` from the handler are unsafe], breaks the "unmodified firmware" property, breaks trace/compare. | Only for simple "return a constant" stubs. |
| **gdbstub** (`-gdb`, hardware breakpoints) | Can set `pc`, registers and memory from Python. qemu-expeed uses it for payload injection. | Every hit stops the vCPU and costs a round trip (ms). Fine for rare events, wrong for `Log` or busy-wait hooks. | Debug and one-off pokes only. |
| `hvc`/`bkpt`/undefined instruction patched into RAM | None: the A9 has no EL2 (`hvc` undefined), and `bkpt`/undefined go to the guest's own handlers. QEMU does not offer a "call a device" opcode. | | Not workable without a QEMU patch. |

Recommended: write the hooks as a **KP hook device in the machine (C)** with a table `addr -> C function(cpu, device state)`, installed by a ~100-line QEMU patch in `translate.c` (a call to a helper when a translation block starts at, or an instruction is at, a listed pc), or, to avoid patching, as a plugin that forwards to the device through hwaddr writes if that works. Decide by a 1-day prototype of one stub (`dma.py START`) and one tap (`Log`) both ways. [guess]

### Driving a test from Python

- **QMP** (`-qmp unix:path,server,nowait`): `stop`, `cont`, `screendump`, `send-key` (QKeyCode), `human-monitor-command`, `query-status`. The Python `qemu.qmp` library ships with the QEMU tree (`python/`), and qemu-expeed talks QMP the same way. [doc/code]
- **gdbstub** (`-gdb unix:path,server=on,wait=off`) for memory reads and writes and registers (`gdb-multiarch -batch` or a small RSP client).
- **Chardev:** the debug UART (USIO channel 5) as `-serial file:` for the log, or a socket chardev to feed the shell RX queue (`Usio.send` today). Keys: the firmware reads buttons from the CC key matrix (`cc_keys.py`); a KP key device can take input through `qemu_input_handler` (as qemu-expeed) **and** through a QOM property or chardev set from QMP, so tests need no GUI. [guess on the property route]
- **Own QOM properties** set by `-global` or `qom-set` (qemu-expeed uses `object_property_add_str` on the machine for runtime commands: `exmcu-push`, `sd-card-present`).
- **Pause at a virtual time:** a timer on `QEMU_CLOCK_VIRTUAL` that calls `vm_stop` (qemu-expeed `EMU_PAUSE_AT`) gives the equivalent of `--ms` and `--until`.
- **Log lines** as stop conditions: our `--until REGEX` needs the log tap on `Log`. Do it in the hook device (log with the host-formatted line to a chardev or stderr, plus an optional stop-on-match).

## 4. Real-time behaviour

- **MTTCG:** `arm_tcg_ops.mttcg_supported = true` for all ARM CPUs (`target/arm/cpu.c:2614`). `accel/tcg/tcg-all.c` turns MTTCG on by default if the guest supports it **and icount is off**. Then each A9 core runs on its own host thread. [code + `docs/devel/multi-thread-tcg.rst`]
- **Without icount** the virtual clock follows the host clock. The private timer, watchdog and global timer run on `QEMU_CLOCK_VIRTUAL`, so guest time passes at wall time. This is the "real-time use" the owner wants. A `wfi` halts the vCPU thread; the machine idles on the host. No `--mips` scaling and no 20000-instruction quanta.
- **With icount** (`-icount shift=N,sleep=off`): single-threaded round robin, deterministic, virtual time = instruction count (1 instruction = 2^N ns). qemu-expeed chose this; it needed `idle-wfi`, `spin-yield` and `icount-*` patches because idle loops burn the shared budget. Only worth it for reproducible runs. `sleep=off` jumps the clock to the next timer, like our "all idle, jump to next event". [code]
- **Determinism tradeoff:** our `state_hash` equality across runs is lost under MTTCG. Keep a deterministic mode as `-icount` with `thread=single` for regression tests, and MTTCG for real-time view. Plan for both. [guess]
- **Timers in step:** all KP timers (reload timers, USIO byte time, key matrix, AF sensor edges, `machine.at(...)` events) become `QEMUTimer` on `QEMU_CLOCK_VIRTUAL`, so they follow the same clock as the A9 timers in both modes. IRQs raised from timer callbacks run under the BQL, so device code stays single-threaded. MMIO from the other core's thread is serialised by the BQL unless the region sets `disable_reentrancy`/`global_locking` otherwise (default is locked). [guess]
- **Busy-waits:** the CC busy-waits on reload timers (Python emulator: 70 idles per second, 3.5 s host per guest s). Under MTTCG they just spin on a separate host thread at host speed, which is fine.
- **Inter-core mailboxes** (`cc_ipcu.py`, GIC lines 48+unit) and the `wfe`/`sev` handshake work as on hardware: QEMU implements `wfe`/`sev` for the A9. Check that CPU1 really parks in `wfe` and wakes on `sev`. [guess]
- **Speed expectation:** the Python emulator needs 2 to 2.7 s host per guest s. TCG is typically hundreds of MIPS per core, so a 1 s guest boot should take well under a second of host time if MMIO traffic is low. [guess, not measured]. qemu-expeed is slower than real time, but it runs two SoCs with image pipelines under icount.

## Table: current Python module -> QEMU built-in / port to C / drop

Python line counts from `wc -l`.

| Module (lines) | What it models | Action |
|---|---|---|
| `machine.py` 294 | RAM, clock, event queue, quanta, stop conditions | **Drop** (QEMU main loop, `QEMUTimer`, `-icount`). Rewrite the board init in C (~300 lines: RAM 0x40000000 1 GB, low RAM, aliases, `a9mpcore`, devices). Stop conditions move to the hook device and QMP. |
| `cpu.py` 366 | Unicorn core, 16 quirks, stubs/taps, fault report | **Drop** (QEMU CPU). Stub/tap -> hook device (section 3). Fault report -> QEMU `-d int,guest_errors` and gdb. |
| `device.py` 176 | register tables, MMIO bus, poll detector | **QEMU built-in** (`MemoryRegionOps`) for the bus. **Port to C**: a small `kp_regfile` helper (reset values, per-register read/write handlers, per-page statistics) and the poll detector (same value read N times). Keep this helper first: it keeps most devices small. |
| `devices/a9.py` 283 | SCU, GIC, private timer, watchdog, PL310 | **QEMU built-in** (`a9mpcore_priv`, `l2x0`). Check: 224-SPI limit (`num-irq` up to 256 ok), SPI targets set by the firmware, PL310 odd registers, mptimer clock (100 MHz vs 100.5). |
| `devices/timer32.py` 115 | 10 reload timers, IRQ 128..135, 200, 201 | **Port to C** with `QEMUTimer`. Must keep "no two reads equal" behaviour of TMR used by CC waits. |
| `devices/usio.py` 149 | USIO UARTs, CSIO mode, RX queue | **Port to C**. Use `qemu_chr_fe` for the debug UART (chardev for log and shell input). |
| `devices/sdhci.py` 178 + `fatimage.py` 49 | SD host with SD card | **QEMU built-in** `sysbus-sdhci` + `sd-card` on a `-drive` image at 0x36000000. **Port to C**: vendor registers. `fatimage.py` stays in Python as a host tool (build a FAT image from a directory). |
| `devices/nandc.py` 151 | raw NAND + Denali-like controller | **Port to C** (no QEMU model). Needed by the SD Writer path only. Defer. |
| `devices/gpio.py` 43 | Milbeaut PDR/DDR, pin levels | **Port to C**. Small, but central: lens, key, AF-sensor pins hang on it. |
| `devices/exiu.py` 9 | EXIU storage | **Port to C**, with the qemu-expeed `expeed6_extint.c` as the starting point (edge/level to GIC lines 172..191, 208..219). |
| `devices/cc_ipcu.py` 105 | IPCU mailboxes DC<->CC | **Port to C**. Core of the 2-core boot (GIC lines 48..50). |
| `devices/cc_periph.py` 102 | CC I2C master, A9 global timer helper | **QEMU built-in** for the global timer (`a9gtimer` inside `a9mpcore`). **Port to C**: I2C master stub, with the I2C devices. |
| `devices/cc_keys.py` 203 | key matrix, dials, switch block | **Port to C**, with the input handler. Contains the camera-specific knowledge; keep the Python table as a spec. |
| `devices/disp.py` 146 + `frame.py` 213 | display controller and frame compose | **Port to C** (registers, layers -> `DisplaySurface`, `graphic_console_init`). Reuse `expeed6_disp.c` as a pattern. `frame.py` logic moves with it. |
| `devices/top.py` 38, `mxic.py` 15, `pwm.py` 7, `pmon.py` 18, `rtc.py` 20 | storage-like blocks (chip top, clocks, MXIC, PWM, power monitor, RTC) | **Port to C** as `kp_regfile` rows (a few lines each). `unimplemented-device` for plain storage would report accesses but not store values, so use the regfile helper. |
| `romboot.py` 43 | model of the unseen boot ROM (NAND boot) | **Port to C**, or keep as a Python pre-step that builds the RAM image. Prefer the Python pre-step: it runs once at start and its output is a loadable image. |
| `keys.py` 191 | key script (`wait; menu; ok`) | **Keep in Python**, driving QMP `send-key` or a key QOM property. |
| `viewer.py` 370 | web viewer, keyboard | **Keep in Python**, reading frames from QMP `screendump` or a shared-memory/chardev frame feed. Or drop for the QEMU GTK/VNC window. |
| `trace.py` 105 | function-entry trace | **Port to C** in the hook device (or a plugin: `contrib/plugins/hotblocks.c` is a pattern). Keep the Python diff tools. |
| `stubs/__init__.py` 29 | stub loader | **Drop**. Replaced by the hook table. |
| `stubs/nand.py` 42, `flash.py` 62, `files.py` 272, `capture.py` 143, `liveview.py` 162, `jpeg.py` 268, `dma.py` 138, `rawcodec.py` 18 | service-level fakes (NAND I/O, flash records, FAT files, photo capture, live view, JPEG codec, rectangle DMA, RAW codec) | **Port to C** as hook functions. Biggest effort: `files.py`, `jpeg.py`, `liveview.py`, `capture.py`. JPEG needs a decoder/encoder: link `libjpeg` or keep it as a host helper process and call it from the hook. Heavy Python logic (Exif, picture develop) may stay in a host helper reached over a chardev [guess]. |
| `stubs/rx113.py` 176, `sric.py` 38, `ppu.py` 49, `afsensor.py` 59, `mech.py` 34, `i2c.py` 41, `corecomm.py` 7 | external chips and the CC log tap | **Port to C** as hook functions. All small. `corecomm.py` (CC log tap) is the same mechanism as the DC `Log` tap. |
| `emu/targets/soc.py` (CLI) | `soc run`, options | **Replace** by a Python launcher that builds the QEMU command line (`-M kp`, `-plugin`, `-qmp`, `-serial`, `-drive`, `-icount` or MTTCG) and a QMP client for `--until`, keys, screendump. |

## Risks

1. **Hook volume.** About 70 hook sites with device access need a hook mechanism that QEMU does not provide. Plugin-only hooks cannot touch devices. The in-tree patch costs maintenance. Prototype before committing.
2. **Two-language split.** All stub logic (about 1700 Python lines) becomes C. Risk of regressions in subtle behaviour (the notes in `docs/soc.md` and `docs/mmio.md` are the only spec). Mitigation: keep the Python emulator as the reference and compare logs (`trace_diff`, `state_hash` is lost).
3. **MTTCG timing differences.** Races the single-thread emulator hid (CC vs DC order inside a quantum is fixed there) will show up: mailboxes, the hardware lock at 0xFFF50200, `wfe`/`sev`. Run first with `-accel tcg,thread=single` to match, then MTTCG.
4. **A9 model gaps.** Private timer clock 100 MHz vs the inferred 100.5 MHz; PL310 dummy registers; the GIC `a9mpcore` versus our SPI-routing observations (14 SPIs to CPU1) must be checked at the first boot.
5. **Real GIC strictness.** The Python GIC raises "latched" levels leniently; QEMU's GIC is exact. A device that leaves a line high (the firmware leaves SPIs level-sensitive) will re-interrupt. This is correct behaviour and the Python rules ("lower the line when acknowledged") must be copied.
6. **MMIO access size.** Our register table answers only exact addresses and sizes. QEMU's `MemoryRegionOps` needs `valid`/`impl` sizes set (USIO is read bytewise).
7. **QEMU version drift.** qemu-expeed is pinned to 9.1.0 and carries patches. We should pin one version (11.1.x now), keep our code out-of-tree (files copied in like qemu-expeed, or a git branch), and keep patches few.
8. **JPEG/image helpers.** No QEMU model; needs a library or a host helper.
9. **Not measured:** speed, the plugin-to-device route, the hwaddr write to MMIO, and `wfe` behaviour were not tried.

## Recommendation: first milestone (like M1 of `docs/soc-plan.md`)

Goal: **boot DC + CC to the RTOS idle** in `qemu-system-arm -M kp`, same as the Python emulator reaches `idle` after `RootFactory is started` / the status screen at about 0.7 s guest time.

1. Pin QEMU 11.1.x. Add `hw/arm/kp.c` (board, ~300 lines) plus a Kconfig entry; keep it in our repo and copy it in (qemu-expeed style).
2. Board: 1 GB RAM at 0x40000000, alias at 0xC0000000, low RAM, `a9mpcore_priv` at 0xF8100000 with 2 CPUs and 256 IRQs, `l2x0` at +0x2000. Load `main.bin` at 0x40300000 with `-device loader` (or `-kernel` raw), both CPUs reset there. Start with both cores running (the firmware parks CPU1 itself).
3. Devices needed to reach idle (from `docs/soc.md`, in order): `kp_regfile` helper; chip top, clock, GPIO (straps, PDR0 bit 5), MXIC, 0x31000000/0x3F000000 handshake, reload timers, USIO (debug UART to `-serial`), IPCU, RTC, power monitor, SDHCI (no card), EXIU, PWM, I2C master.
4. Hooks: a **minimal hook mechanism** (prototype both plugin and patch, section 3), with only the stubs the boot needs: NAND (`nand.py`, `flash.py`), the file service tap for the SD mount, `Log` tap, RX113, SRIC.
5. Test: a Python launcher that runs QEMU with `-S -qmp`, a `-serial file:` log, stops at the log line `RootFactory is started` or at the idle `wfi`, and compares the log with the Python emulator's from `soc run --cores 2 --until idle`.
6. Measure host time per guest second with `-accel tcg,thread=single` and with MTTCG. This answers the main reason for decision #27.

Defer: display, keys, SD Writer/NAND, live view, capture, JPEG, trace tools, viewer.
