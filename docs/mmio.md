# Pentax KP hardware notes (fw 1.31, DC image)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. The models in use are in `qemu/hw/`.

What the firmware expects from memory and peripherals, and how far its boot gets in the level-1 emulator. This is the starting point for a level-2 full-system port.

Each fact is marked by how it was found:
- **verified**: seen in disassembly, or the firmware ran on with a model that behaves that way;
- **inferred**: a reading of names, strings or register layouts that nothing has tested yet.

Everything here can be reproduced with the boot probe:

```
.venv/bin/python -I tools/kpemu.py bootprobe                 # stops at the first idle (no interrupts)
.venv/bin/python -I tools/kpemu.py bootprobe --ticks 300 --out   # goes on with timer ticks, prints the firmware log
.venv/bin/python -I tools/kpemu.py bootprobe --regs          # every register touched
.venv/bin/python -I tools/kpemu.py bootprobe --raw           # no register models: shows the first stall
```

The register models live in `emu/targets/bootprobe.py`, one small class per peripheral with a register table (`DEVICES`). They are written to be ported. The level-2 emulator's models (`emu/soc/devices/`, `docs/soc.md`) supersede them: `soc run --set uart=-` prints the firmware's own UART log.

## Platform

- SoC: Milbeaut **M7M** (verified: source paths such as `System/M7M/M7M_API/Project/DeviceDriver/ARM/src/dd_gic.c` in assert strings). Two Cortex-A9 cores with SCU, GIC, private timers and a PL310.
- RTOS: **SOFTUNE REALOS/ARM**, Fujitsu Semiconductor, µITRON 4.0 (verified: banner string at 0x4073fd40). Tasks run in USR mode and reach the kernel through `svc`.
- The DC image runs on CPU0. The CC image (0x40020000) runs on CPU1.
- Vendor driver library `M7M_API` (Thumb, 0x40300000..0x40312fff, with libc): `dd_uart`, `dd_csio`, `dd_hdmac1`, `dd_gic`, `dd_top`, `dd_relc`, `dd_gpv`; `im_mxic` is at 0x40743de4..0x40748594.
- A Marvell WLAN driver ("MARVELL iTRON AP DRIVER VER.0101") is linked into `.data`, so its code runs from RAM at 0x41200000.

## Memory map

Flat, virtual address = physical address.

| Range | Use | Emulator |
|---|---|---|
| 0x00fff000 +4 KB | nothing on the camera | stop page: return address of `Emu.call` |
| 0x01000000 +1 MB | low RAM: L1 page table (0x01000000), vectors and trampolines (0x01004000..0x010045a4), exception stacks | RAM |
| 0x0120fc00 +0x100 | zeroed by `shared_mem_init` (0x4031255c); use unknown | outside the mapped 1 MB: lazy zero page |
| 0x40000000..0x80000000 | RAM, 1 GB. **Real KP (L1 table in `camera-backup/DUMP/LOWRAM.BIN`, 2026-11-25 dump):** all of it mapped as sections VA = PA, normal cacheable (TEX 4/5), full access; code 0x40000000..0x40100000 and 0x40300000..0x41000000 read-only (AP 6); 0x41300000..0x41400000 (shared) uncached; 0x80000000..0xC0000000 mapped with no access (AP 0); 0xC0000000..0xD0000000 full access uncached. So the firmware expects 1 GB, as the IMAGE pool top 0x7FFA0000 and the CC heap near 0x7FFDC000 also say (`docs/stage4-stage6.md`) | first 256 MB mapped (level-1 Python model) |
| 0x40000000 | "SD Writer" updater stub (`main.bin` +0) | loaded |
| 0x40020000 | CC image, entry 0x40020000, runs on CPU1 | loaded, never run |
| 0x40300000..0x41000000 | DC image code (read-only), entry 0x40300000 | loaded |
| 0x41000000..0x41300000 | DC data and bss; 0x41200000 holds the RAM-resident WLAN driver code | set up by boot init |
| 0x41300000..0x41400000 | memory shared between the two CPUs | RAM |
| 0x41400000..0x42871b08 | more DC bss (zeroed by `__scatterload`) | RAM |
| 0x42a00000.. | task stacks handed out by the kernel pools (seen: 0x42a06e00..0x42a19e00) | RAM |
| 0x44000000..0x4f000000 | not touched by boot init | `Emu.alloc` heap; C++ objects made by the `operator new` stub land here |
| ..0x4fff0000 | not touched by boot init | `Emu.call` stack, grows down |
| 0x7fbf0000.., 0x7ff90000.. | top of RAM, written by 0x40316024 during kernel start (pool headers, inferred) | lazy zero pages |
| 0xc0000000..0xd0000000 | uncached alias of RAM | not mapped: an access gets a lazy zero page, not the aliased data |

Shared memory cells written by the DC before the kernel starts (verified, `shared_mem_init`):

| Address | Value |
|---|---|
| 0x41300000 +0x3000 | zeroed first |
| 0x41300026 | board version byte |
| 0x413a0000, 0x413a3000 | 0 |
| 0x413a4000 | 0xa5 |
| 0x413ffff0 | CPU1 release flag: 0 from the reset code, 1 from `main` |

MMIO ranges (the core maps them all; a register without a model reads 0):

| Range | Contents |
|---|---|
| 0x20000000..0x28000000 | MXIC 0x20010000 and 0x24130000, display and OSD 0x200c0000 / 0x200c2000, RAW codec 0x200e0000 |
| 0x2c000000..0x30000000 | reload timers 0x2c011000, PWM 0x2c012000, DMA 0x2c020000 and 0x2c030000, UART 0x2c090050 |
| 0x31000000 +1 MB | bus interconnect remap (GPV) |
| 0x32000000..0x34000000 | NAND controller 0x32800000, NAND data port 0x33000000 |
| 0x36000000..0x39000000 | SD host 0x36000000 |
| 0x3a000000..0x3c000000 | DMA 0x3b000000 |
| 0x3f000000..0x40000000 | NAND glue block 0x3f000000 |
| 0xd0000000 +1 MB | chip top 0xd0000000, clock generator 0xd0001000, GPIO 0xd0002000 |
| 0xf8000000 +2 MB | Cortex-A9 private peripherals: SCU, GIC, timers, PL310 |
| 0xffe00000..0xffffffff | inter-CPU unit 0xfff50000, external interrupt unit 0xfff6f000 |

## Boot

### Reset code (0x40300000, both CPUs, verified by disassembly)

1. Turn the MMU and caches off, invalidate TLB and I-cache.
2. CPU0 only (MPIDR & 0xf == 0): clear the CPU1 release flag `[0x413ffff0]`, set up and enable the PL310 (aux control, invalidate all ways with a poll on +0x77c, enable), then write the SCU (invalidate all, control bits 5 and 6 set, bit 0 clear).
3. Copy the 16 KB L1 page table from 0x40e84000 to 0x01000000, set TTBR0, DACR = 0x55555555, enable the MMU and caches.
4. CPU0: VBAR = 0x01004000, then the stacks per mode: UND and ABT 0x41083168, SVC 0x010047b0, FIQ 0x01004bf0, IRQ 0x01004bb0, SYS 0x010065b0. Continue to `__scatterload` (0x40312124) and `__rt_entry` (0x4031228e), which calls `main` (0x40313a3c) from 0x40312298.
5. CPU1: loop on `wfe` at 0x403001d4 until `[0x413ffff0] == 1`, flush the TLB, jump to the CC image at 0x40020000.

The scatter table is at 0x40eca2a4 (copy handler 0x40312158, zero handler 0x40312174).

### What the emulator does instead

The core (`emu/core.py`) skips steps 1 to 4 and runs without the MMU:
1. CPSR = 0x3f (SYS mode), then SP = 0x010065b0. The order matters because SP is banked per mode.
2. Enable VFP: CPACR (`C1_C0_2`) = 0xf << 20, FPEXC = 0x40000000. Without it `%f` fails.
3. Run 0x40312125 until 0x4031228e (`__scatterload`, about 1.5 million basic blocks).
4. Run 0x4031228f until 0x40312298 (`__rt_entry` up to the call of `main`).

MMIO touched by steps 3 and 4: only the PL310 (0x4031246c cleans and invalidates by way).

The boot probe adds what `main` needs beyond that:
- the banked stacks of step 4 above (the kernel start switches to IRQ mode);
- real SVC entry: on `svc` it enters the vector 0x01004008 in SVC mode with SPSR and LR set, so the firmware's own handler and dispatcher run;
- with `--ticks`: real IRQ entry through 0x01004018 for the timer tick, with the GIC model answering the acknowledge;
- it removes the core's `get_tid`, `Mutex::Lock` and `Mutex::Unlock` stubs, which would falsify a run of the real kernel, and makes `sns_ctx` report interrupt context from the nesting counter. The `operator new`, `Log` and `uart_write` stubs stay: with the firmware's own `Log` and `sns_ctx` nothing reaches the UART this early.

### Vectors and low-RAM code (copied from 0x4108eb80 to 0x01004000, verified)

| Vector | Target |
|---|---|
| reset | 0x40300000 |
| undefined | 0x01004138 |
| SVC | 0x01004210 |
| prefetch abort | 0x01004144 |
| data abort | 0x01004150 |
| IRQ | 0x01004040 |
| FIQ | 0x01004134 (`subs pc, lr, #4`) |

Trampolines: 0x010041dc jumps to the SD Writer at 0x40000000; 0x010041e4 sets the PL310 address filter (+0xc04 = end, +0xc00 = start | 1).

SVC numbers (handler 0x01004210; numbers below 6 go to the kernel table at 0x4073ff20):

| SVC | Meaning | Status |
|---|---|---|
| 0 | dispatch (0x40740008) | verified: tasks switch |
| 1, 2 | kernel entry points 0x4073ffd0 and 0x40740018 (context start and switch) | inferred |
| 3 | unlock: clear I and F in the caller's CPSR | verified |
| 4 | lock: set I and F in the caller's CPSR | verified |
| 5 | idle hook: calls 0x40413348, which is `wfi` | verified |
| 6 | restore the IRQ mask from r0 | verified |
| 7 | mask IRQs, return the previous CPSR in r0 | verified |
| 8..21 | table at 0x01004240: cache and ACTLR operations | not decoded |

Kernel services check the CPU mode first: in USR mode they use `svc 3` / `svc 4`, in privileged modes they change CPSR directly.

IRQ entry (0x01004040, verified by disassembly and by tick delivery):
- reads the GIC acknowledge register 0xf810010c; an id above 0xdf gets an end-of-interrupt but no handler, and 1023 gets neither;
- nesting counter byte at 0x410e3882, "dispatch needed" byte at 0x410e3881;
- first-level handler table `u32[224]` at 0x41011b88;
- the handler runs in SYS mode with IRQs enabled again, on the stack 0x010065b0 when not nested;
- writes the id to end-of-interrupt 0xf8100110; when the outermost handler leaves and the dispatch flag is set, it goes to the dispatcher through 0x0100459c (0x4073ff88).

### Board version and the updater

`get_board_version` (0x408f66dc, verified): makes PA0, PA1, PB3 and PB4 inputs with pull-up enabled, waits 0x2741 timer counts, and returns `PB4<<3 | PB3<<2 | PA1<<1 | PA0`. The result is cached at 0x41011b61. With pull-ups on, an unstrapped (open) pin reads 1.

`main` enters the updater when the buttons on P0 bit 5 and PD bit 1 both read low (and, for board versions other than 0 and 1, P9 bit 1 as well): it blinks the LED on P9 bit 2 twice (`FUN_40313998(2)`, P9 bit 2 set and cleared with a private-timer wait of 0x2741 counts each way) and jumps to the SD Writer. With all GPIO inputs reading 0 the boot therefore ends in the SD Writer, polling its UART. `tests/test_soc_sdwriter_entry.py` boots all 16 versions with all 8 pin combinations: the SD Writer starts only for P0.5 + PD.1 low and, on versions 2..15, P9.1 low too; P9.2 rises exactly twice before it.

#### The pins (facts: Ghidra, runtime taps in the emulator, the assert strings of the drivers)

| Pin | Name in the firmware | Meaning | Read by |
|---|---|---|---|
| P0.5 | `m_pcPortSwR` | shutter release, full press | `main`; CC `SwitchService` (switch block byte 5 bit 1, id 0x1f swr); DC `SwitchService` and `ReleaseCheckService` |
| PD.1 | `m_pcPortSwAf` (CC), `m_pcPortSwAfAel` (DC) | AF / AE-L button | `main`; CC (byte 5 bit 0, id 0x1e afstart); DC `SwitchService` |
| P9.1 | `m_pcPortCardDoor` | card door switch | `main`; CC `SwitchService` only, and only on versions above 1 (switch block byte 7 bit 2) |
| P9.2 | `CardLedDriver` (GPIO driver 0x69) | card access LED | the card LED driver; the only user of driver 0x69. P9 bit 2 is output on every version |
| P9.0 | `EnableCis1_2V_High` (logical id 0x88) | 1.2 V sensor supply enable | only on versions above 2 |
| PD.0 | `m_pcPortSwFlPop` | flash pop-up switch | CC only, versions above 1 (byte 2 bit 7, id 0x10 flpop) |
| P17.2 | SP (AF sensor) | M100 AF-sensor control line, read back after each command | CC `FUN_4009b2e8` (`docs/af-loop-model.md` 3.1, `kp-stub-afsensor.c`) |
| P5.4 | TINT (AF sensor) | M100 integration line, read back with SP | CC `FUN_4009b2e8` |
| P0.4 | ADEND (AF sensor) | A/D end; EXIU channel 28, GIC 216 | CC `AfSensorReadout::OnInterrupt` 0x400a20ac, `WaitAdEnd` 0x400a250c |

- The CC runs on core 1 of the same SoC and reads the DC pins itself. So P0.5 and PD.1 are the real buttons, not separate test lines: the CC scan builds the switch block from them, and the DC reads them too. `emu/kp/keys.py` already drives `swr` and `afstart` through these pins.
- Switch block byte 7 bit 2 (P9.1) has no switch id in the DC table at 0x40AA74E0 (byte 7 ids: 0x26 mask 1, 0x27 mask 2, 0x28 8, 0x29 0x10, 0x2a 0x20, 0x2b 0x80). Who on the DC uses that bit is not known.
- The pin does not appear in any other reader: the only references to logical id 0x84 (card door) are the CC `SwitchService::Create` and its table entry; DC drivers never ask for it. The RX113 reports the card door too (its own P1.7, switch id 0x34), separately.

Pin setup of P9.1 and its neighbours (`port_init_production` and the three special routines, values written to the port registers; **PUDCR bit = 1 meaning pull-up is inferred** from the buttons, which are active low with the same setup):

| Board version | Routine | P9 direction (1 = output) | P9 pull enable / direction | P9.1 |
|---|---|---|---|---|
| 0 | 0x403141a8 | 0xfc | 0xf3 / 0xf3 | input, pull-up (but ignored: the tests skip it) |
| 1 | 0x40314750 | 0xff | 0xf0 / 0xf0 | output, driven low (not read) |
| 2, 3 | 0x40314cf8 | 0xfd | 0xf2 / 0xf2 | input, pull-up |
| 4..15 | 0x40313c00 | 0xfd | 0xf2 / 0xf2 | input, pull-up |

- With the pull-up, an open P9.1 reads 1, so something must pull it low. **Hypothesis:** the card door switch does, and it does so when the door is open. The other switches are active low, and the RX113's door bit reads 1 for closed. The polarity is not proven: the CC clears block byte 7 bit 2 when the pin is low, and the DC never shows what that bit means.
- P0.5 is an input with a pull-up on every version (versions 1 and up: direction 0x04, pull 0x20; version 0: 0x42, pull 0xb0). PD.1: version 0 has no pull-up on PD (direction 0xf1, pull 0x00); version 1 has a pull-up on PD.1 only (direction 0xfd, pull 0x02, PD.0 is an output); versions 2 and up have pull-ups on PD.0 and PD.1 (direction 0xfc, pull 0x03).
- The routines for versions 2, 3 and 4..15 differ in one value only: P11 pin function 0x70 against 0xf0.

#### Which board version has a production KP (**CONFIRMED on real hardware 2026-11-25: `BOARD VER = 0x0F`, `DSP CHIP VER = 0x03`**)

Confirmed via `Development Menu7` on a production Pentax KP (fw 1.31): **`BOARD VER = 0x0000000F`** (all four straps open — matches rank #1 below and the emulator's `BoardVer : 0F`) and **`DSP CHIP VER = 0x00000003`** (M-7M rev 3).

**Stage 2 real-hardware button check (2026-11-25, fw 1.31, no SD card):** holding Shutter full press (`P0.5`) + AF/AE-L (`PD.1`) at power-on with the SD card door **both open and closed** did **not** trigger the 2× LED blink / SD Writer (closed door booted normally and took a shot; open door was rejected by RX113 standby check). This confirms that on production board `0x0F`, **`P9.1` (`m_pcPortCardDoor`) is NOT pulled low by the SD card door switch** (the card door is read only by RX113 `P1.7`).

Original ranking before hardware confirmation:

1. **0x0F (all four straps open).** Open straps read 1 through the pull-ups, so a board with no strap resistors reads 0xF. The RX113 reads its own straps the same way (P0.7, P0.2 with pull-ups, open = mode 3 = "PP Final"). The only version-specific branch for a single value above 3 is `SetupLvds` (0x406f645c), which has a separate sensor lane mapping for 0xF. The emulator's GPIO model reads open pins high, so the firmware prints `BoardVer : 0F` there.
2. **4..0xE.** The common path 0x40313c00 with no special code. A strapped pilot or development run is possible. Nothing in the firmware tells these apart from each other.
3. **2 and 3.** Their own pin routine and GPIO map (0x405ac42c, 142 entries). Version 3 powers the sensor supplies through GPIO (above 2), version 2 does not. `DspCoreInstructionService::Create` sets one flag for versions below 4 and clears it from 4 up, which makes 4 and up look newer.
4. **1.** Its own GPIO map with 134 entries: it has no logical ids 0x81..0x89 (no card door, no flash pop-up switch, no 1.2 V sensor supply enable) and P9.1 is an output. An early board.
5. **0.** A bring-up board: the audio test shell commands and `FUN_405f64bc` (a 3 s "please wait until the fw update" countdown) run only here, `AeSensorControl::Initialize` clears a flag, `SetupLvdsInput` uses its own lane order, and PD has no pull-ups. Its GPIO map is the common one only because the selector (0x405ad590) falls through to it.

The version checks (31 callers of `get_board_version`) by what they change:
- Pin setup and GPIO map: `main`, `FUN_405ad590` (map 0x405abb30 for 0 and 4+, 0x405acd24 for 1, 0x405ac42c for 2 and 3).
- A buyer could notice only on version 0: the 3 s update countdown (`FUN_405f64bc`), the audio test (`FUN_40a513a4`, `FUN_40a517e0`), and a shutdown step skipped (`FUN_405f50f4`, `FUN_40738dc8`: extra work for versions above 0).
- Hardware wiring, invisible to a buyer: sensor supply enables (`EnableCis1_2V_High`, `EnableCis4_5V_High`, versions above 2), LVDS lane order (`SetupLvds`: 0xF; `SetupLvdsInput`: 0), the Slimport driver id (`Create`: 0xbd for version 1, else 0xc4), the DPU regulator bits (`FUN_408d6280`: versions 0 and 1 against the rest), `DspCoreInstructionService::Create` (below 4), `AeSensorExposureService::Initialize` and the DSP version report (`DspVersionInformationToCpuService::Create`, `FUN_403edfc4`) carry the value on.
- Debug output only: `BoardVer : %02X` in the log (`FUN_40a5091c`) and `BOARD_VER` on a debug OSD page (`FUN_405eeca0`).

### CPU1 and the CC image

- `main` writes `[0x413ffff0] = 1` at 0x40313b38, rewrites the L1 entry of the 0x41300000 section to 0x41304c22, and executes `sev`. That releases CPU1 from the loop in the reset code (verified by disassembly).
- On the path executed so far the DC does not wait for the CC: `main` runs straight into the kernel start, and the build and initialize phases 0 to 2 below contain no wait on shared memory.
- The DC takes the inter-CPU lock (0xfff50200) 9 times, all in `pl310_clean_inv_all`.
- Whether later phases wait for the CC is unknown: they were not reached.

### Where the level-1 run ends

Without interrupts (`bootprobe`, about 1.1 million instructions): every task waits and the idle loop (0x4036a4fc) reaches `wfi` at 0x40413348.
- The init task (task 1) is in `dly_tsk`, called from the NAND driver's power-up (0x406d73ec) inside `RootFactory::FileDriverInitialize`.
- Tasks Shell, Script and Log have started and wait in `dly_tsk` too.
- Only the timer tick (IRQ 30) can make time pass, so nothing can continue. This is the level-2 boundary.

With ticks (`bootprobe --ticks N`): the NAND reset completes and the firmware logs `NAND Flash Mount Success! : B Drive` and `E Drive`. Then every flash operation fails or times out (`CNandFlashDriver::Write ErrorCode = -12`, `CUserDataFlash::IsEnabled Flash Error`), because there is no NAND model behind the reset. The init task stays in `FileSystemService::MountVolume`: the NAND driver (0x4062ac80) polls the time with `get_tim` for a completion that never comes. After 150 million instructions and 7490 ticks it was still there.

## Verified

A register is listed here when the firmware went on after the model answered as described.

| Address | What | Behaviour the firmware relies on |
|---|---|---|
| 0xf8100000 | SCU | +0x0c invalidate and +0x00 control, written by the reset code |
| 0xf8100100 | GIC CPU interface | +0x00 control = 1, +0x04 priority mask = 0xf8, +0x08 binary point = 2. Init drains +0x0c (acknowledge) until it reads 1023 and writes each id to +0x10. A model that reads 0 here hangs the boot |
| 0xf8100600 | Cortex-A9 private timer | busy-wait delays: `ptimer_start` (0x403152ac) writes the count to +0x04 and sets control bit 0; `ptimer_wait` (0x403152e0) polls +0x04 until 0, then clears control and writes 1 to +0x0c |
| 0xf8100620 | Cortex-A9 watchdog in timer mode | the RTOS tick: see Tasks and IRQs |
| 0xf8101000 | GIC distributor | 256 lines hardcoded (8 enable words). Enable set +0x100, enable clear +0x180, pending clear +0x280, priority bytes +0x400, config +0xc00 |
| 0xf8102000 | PL310 L2 cache controller | write a way mask and poll until the register reads 0: +0x77c invalidate, +0x7bc clean and invalidate, +0x7fc clean. Also +0x730 sync, +0x7b0 clean line, +0xc00 / +0xc04 address filter (0x40000000..0xd0000000) |
| 0xfff50000 | inter-CPU unit | +0x200 is a lock: write 0x4000, read it back, held if it reads 0x4000, else `wfe` and retry; write 0 and `sev` to release. While +0x900 bit 2 is set the caller does not try and only waits |
| 0xd0002000 | GPIO | per port n: data +4n, direction +0x100 (1 = output), pin function +0x200, pull enable +0x300, pull direction +0x400. Ports are 8 bits wide; port A is n = 10. With unconnected inputs high, P0 bit 6 must read 0: `SricCommunication` (0x40365d08) waits while it is 1 (inferred: SRIC busy). `main` takes the SD Writer path only when P0 bit 5, PD bit 1 and (board version > 1) P9 bit 1 are all 0 |
| 0x20010000 | MXIC bus arbiter (`im_mxic.c`) | after a configuration write, +0x24 bit 0 is polled until it is set. The driver read-modify-writes most of the page, and reads the byte tables at 0x24130000 back once (0x4074551e) |
| 0x36000000 | SD host, SDHCI layout | +0x2c bit 1 (internal clock stable) must follow bit 0; +0x24 bit 17 (card state stable) must be set. With bit 16 clear the firmware sees no card and goes on. The software reset bits 24..26 of +0x2c are polled until they clear (0x4036ee08). The firmware's driver also writes F_SDH30 / bridge words +0x100, +0x200 (RSTX), +0x204, +0x208, +0x210, +0x220, +0x230 once at init (unmodelled: reads 0, writes dropped, harmless); never +0x158; never tests +0x24 bit 19 (debug log only); details in `docs/linux-m10v-compare.md` |
| 0x3f000000 | NAND glue block | +0x00: bits 8 and 16 must follow enable bit 0, in both directions. `main` sets +0x40 bit 7 |
| 0x32800000 | NAND flash controller | +0x410 interrupt status, write 1 to clear: bit 13 = reset complete, bit 3 = timeout, polled after power-up |
| 0x2c090000 +0x10·ch, ch = 0..5 | USIO serial channels (`dd_uart.c` asserts ch < 6); ch 5 = debug UART | bytes: +0 SMR (bits 7..5 mode, 2 = CSIO), +1 SCR (bit 7 UPCL, bit 4 RIE, bit 3 TIE, bit 2 TBIE, bit 1 RXE, bit 0 TXE), +3 SSR (bit 2 RDRF, bit 1 TDRE, bit 0 TBI; write bit 7 clears errors), +4 RDR/TDR (16 bit), +6 BGR (0x6cf), +0xc FCR0, +0xd FCR1 (bit 2 FDRQ, bit 1 FTIE). See "Debug UART" and "USIO channels 0..4" below |
| 0x200c0000 / 0x200c2000 | display and OSD layer | 720x480, stride 0xb40 |

Debug print state at 0x41026540 (filled by `Log_Prepare`, 0x407422fc, on the camera; by the emulator's baseline stubs otherwise):

| Offset | Field |
|---|---|
| +0x00 | mutex taken around `printf` |
| +0x10 | format buffer pointer |
| +0x25 | minimum level that `Log` (0x40741954) records |
| +0x2a | byte: send `printf` output to the UART |

### Debug UART (USIO channel 5)

Verified in the level-2 emulator (`emu/soc/devices/usio.py`); the shell answers `SYS_tskt` through it.
- Interrupts: GIC 206 = receive, 207 = transmit. The first-level stubs 0x40313194 / 0x4031319c call `Dd_Uart` RX (0x40301250) and TX (0x40301204) with ch = 5.
- Transmit, interrupt mode (`uart_write` 0x4050f304 → 0x404901d0): bytes go into an 8 KB ring at 0x4107ff20 and SCR.TIE is set. The TX handler needs SSR.TBI, clears TIE and calls 0x4048fc54, which writes one byte (0x40300dac: wait TDRE, write TDR, wait until TDRE reads 0, set TIE again). One byte per interrupt.
- Transmit, polled mode (when [0x41081f30+0x14] is set, 0x4048ff24): `Dd_Uart_PutChar` (0x40301532) waits for TDRE, read-modify-writes TDR as a halfword, waits for TDRE. The read of RDR/TDR also takes a received byte: received bytes must arrive one at a time, not as a burst.
- Receive: the RX handler checks SSR bits 5..3 (parity, framing, overrun), reads RDR bytewise and calls 0x4048fbe0, which stores into a 1 KB ring at 0x4107fb10.
- Firmware logging reaches the UART only after `Log::Log_Prepare` (0x407422fc, called by the Log task) when +0x2a of the state above is 1; the emulator sets +0x2a = 1 and +0x25 = 0 at its return (0x40742388). Lines start with ANSI colour codes and `[DP]`, `[DW]`, `[DD]` + system time + task name.
- The shell reads serial input only when the debug setting checked by 0x405e6e78 is on: byte +0x64 == 1 of the config object, or its +0x1c object's +0x28 == 0x5aa5a55a (0x40416ee0). Otherwise it logs `Serial Input is disabled!` and ignores the UART.

### USIO channels 0..4

Read from the disassembly (2026-11-30). The CC (`FUN_4003a2d8`) and the DC (`FUN_40a4474c`) build the same five channel objects (vtable 0x4011ae80, ISR `FUN_4003a914`; register pointers +0x1c SCR, +0x20 SMR, +0x24 SSR, +0x28 ESCR, +0x2c DR, +0x30 BGR, +0x34 FCR (16 bit), +0x38 FBYTE): driver id 0xf5 + ch, and `InterruptServer::AttachInterrupt` of **GIC 162 + 2·ch and 163 + 2·ch**, both to the one ISR, which sorts the cause by SCR and SSR itself (so which of the two is RX does not matter). `kp.c` wires them as RX, TX.

| ch | user (driver id) | how | in QEMU |
|---|---|---|---|
| 0 | CC lens contacts (`FUN_4002e568`, `FUN_4003ecac`, KAF ROM `FUN_4003ef84`) | CSIO, polled | clocks in 0; KAF ROM hooks (`kp-stub-keys.c`) |
| 1 | CC and DC port chip (`DpuDriver`, DC `DpuDriver_2`; chip select through the driver's +0x58 object, inter-core arbitration `FUN_4002c3f0`); CC PPU (`AfPPUDriver`, FIFO) | CSIO, polled | port chip = slave `kp_keys_port_chip`; PPU faked at `ExecuteComm` |
| 2 | DC RX113 (`CpuCommunication`) and SRIC (`SricCommunication`) | RIE / TIE interrupts | faked at `Transact` / `SricSio` (`kp-stub-rx113.c`, `kp-stub-sric.c`) |
| 3 | CC AF sensor M100 (`AfDriver`) | CSIO, polled through FBYTE2 (`AfSensorSio` 0x4009bbd4); FRIIE set, no RIE | clocks in 0, FBYTE2 counted |
| 4 | DC `PPUControlSpiDriver` | DMA, RIE / TIE | faked at `TransmitDataQueue` (`kp-stub-ppu.c`) |

Port chip protocol (`DpuDriver::GetReg` / `ClearSetRegBit` / `GetMultipleReg` / `SetMultipleReg`): per transfer the driver sets the channel up again (SMR, SCR), then sends an address byte (bit 7 = write; registers 0..0x1b), then one byte per register from there up; a read sends 0 and takes the byte clocked in. Before each byte it sets SCR.UPCL.

Bits no driver needs, so `kp-usio.c` leaves them out:
- SCR.TBIE (bit 2): never set. The only writers are clears (`FUN_4034e380`, and SCR = 0 / 0x80 at set-up); the ISR tests it and `FUN_4003accc` reads it for an error log.
- SCR.UPCL (bit 7): written before every port-chip byte and at set-up; every driver reads RDR after each byte, so RDRF never needs the reset.
- FCR0 FCL1 / FCL2 (bits 2, 3): FIFO clear at set-up (`dd_uart` init writes FCR0 = 0x0c on ch5; `FUN_4003afa4` from the AF sensor init `FUN_4005eed4` on ch3 and the CC PPU `FUN_400758e4` / `FUN_40076374` on ch1). `AfSensorSio` reads every byte it clocks, so the FBYTE2 count is 0 there anyway; the PPU transfer itself is faked.

Unicorn behaviour the emulator depends on (2.1.4):
- MMIO must be mapped with `mmio_map` and read 0. Lazily mapped RAM there would hang the PL310 poll.
- Writing memory does not invalidate translated code. `Emu.patch` calls `ctl_remove_cache`; a plain `Emu.write` over code that already ran has no effect.
- A block hook added after code was translated is not called for that code until `ctl_flush_tb`.
- Inside an MMIO callback the PC is the start of the current basic block, not the accessing instruction.
- `wfi` ends `emu_start` without an error, and `wfe` raises "invalid instruction". The probe stops at the idle `wfi` itself.
- Writing CPSR, SPSR, LR and PC from an interrupt or block hook is enough to enter an exception; the firmware's `movs pc, lr` and `subs pc, lr, #4` returns work.

### Added by level-2 packages

| Address | What | Source |
|---|---|---|
| 0x200C0000 / 0x200C4000 | display interfaces HDMI / LCD: main layer +0, output +0x1000, OSD0 +0x2000, OSD1 +0x3000; vsync GIC 77 / 76 (flag bit 16) | `devices/disp.py` |
| 0x200D0000 | rectangle fill/copy engine (`TransRectService`), completion GIC 90 | `stubs/dma.py` |
| 0x24138000 | JPEG codec, completion GIC 68 | `stubs/jpeg.py` |
| 0xD0004000 | power monitor: +0x00 ShutDown (bit 3 off, bit 2 restart), +0x04 wake cause bits 12..8 and off status bits 4..0, +0x0C..+0x1C backup words (+0x0C magic 0x3215, +0x10 0x1235); bit order of every field: RTC, SW3, SW2, SW1, SW0 (`docs/soc.md` "0xD0004008 switch levels") | `kp-pmon.c` |
| 0xD0004008 | switch levels (0 = on): bit 0 SW0 main, bit 1 SW1 half press, bit 2 SW2, bit 3 SW3, bit 4 RTC | `kp-keys.c` |
| 0xFFF50000 | IPCU: 8 mailboxes at +0x100 + 0x80·n, GIC 48 + unit (DC 0, CC 2), +0x900 taken bitmap; mailbox 2 = inter-core lock | `devices/cc_ipcu.py` |
| 0x2C090030 +0xE | USIO ch3 FBYTE (FIFO byte counts), CC AF-sensor link | `devices/usio.py` |
| GPIO P4.1 / P3.7 / P6.2 | mechanics: mirror up, mirror down, shutter charge (rest: 1 / 0 / 0) | `devices/gpio.py` |
| 0x41300020 | 17-byte switch block, CC → DC, active-low | `emu/kp/keys.py` (table) |

## Inferred

| Address | What | Evidence |
|---|---|---|
| 0x2c090050 | debug UART at 115200 baud | BGR 0x6cf + 1 = 1744 divides a 200 MHz bus clock to 114.7 kbaud |
| 0xfff6f000 | external interrupt unit: +0 mask, +0x10 clear, +0x14 level, +0x18 edge | written by `ExternalInterruptDriver`; offsets match the Socionext EXIU. Level 2 boots with plain storage; nothing drives a line yet |
| 0x2c011000 +0x10·n, n = 0..9 | 32-bit reload timers: +0 TMCSR (bit 0 TRG, 1 CNTE, 2 UF, 3 INTE, 4 RELD, 10..12 clock select), +4 count, +8 reload | IRQs 128..135, 200, 201 go to `32bitReloadTimerDriver`. The CC's elapsed-time driver reads timer 6's count (0x4003ea38) at 27 counts per µs and polls it (verified: it hangs on a count that does not move); timer 7 reloads 168750 at clock select 2, 100 ms if that divides 27 MHz by 16; the CC's µs wait (0x4003c908) polls UF |
| 0x2c012000 +0x400·n, n = 0..3 | PWM | `PwmDriver::Create`; +0 is written 0x3210 and read back 0x210. Plain storage is enough so far |
| 0x2c020000, 0x2c030000, 0x3b000000 | HDMAC DMA controllers; +0 bit 31 enables | `DmaControlDriverFactory`, `dd_hdmac1.c` |
| 0x33000000 | NAND data and command port | 322 reads and 322 writes during the mount attempt |
| 0x31000000 | interconnect remap: `main` writes 0xdb | 0x4030f0ee sits next to `dd_gpv.c` |
| 0xd0000000 | chip top; +0 bits 28..31 are read as a version | 0x408f6814 |
| 0xd0001000 | clock generator; +0x34 bit 5 gates the MXIC clock, +0x28 bit 1 the NAND glue block | the bit is cleared before the block is touched (and for the MXIC set again after). Read-modify-written; plain storage is enough |
| 0xd0003000 | RTC: +0 control (bit 7 ready, bit 6 time valid, bits 4 and 3 busy; write 0xd0 = latch for reading, 0xc8 = set after 0x5555 / 0xaaaa at +0x24 / +0x28), +0x10 time (hour 16..20, minute 8..13, second 0..5), +0x14 date (year - 2000 24..30, month - 1 16..19, day - 1 8..12, weekday 0..2) | 0x4031c52c waits for bit 7, then logs an error when bit 6 is clear; 0x40315a1c waits for bits 4 and 3 |
| 0x200e0000 | RAW codec: DNG and PEF encode, Icon.bin Huffman decoding; registers in `docs/qemu-raw.md`, completion GIC 84 | `RawCodecService::Codec` 0x40507b0c |
| 0xfff50000 +0x100, +0x114, +0x140.. | inter-CPU mailbox: interrupt set bits and 9 data words per CPU | 0x40466a14, 0x409cfb84 |

- The tick is 1 ms (inferred): the watchdog reloads 100499 counts, and the cyclic handlers use periods of 10, 5000 and 60000 ticks.
- "CpuCommunication" in class names means the link to the camera body's other microcontroller, not to CPU1 (inferred from `cpucomm_portstat`, `HandShakeBase`, `CpuSendPeriodicMessageService`).
- The NAND holds the drives the resources belong to (`A:\`, `E:\`) and the user settings (inferred from the mount messages and `FlashMemoryService::SetUserData`, `SetAdjustData`).

## Needs a model

Ranked by how much each blocks the way to the GUI.

1. **Interrupts and the tick**: GIC acknowledge and end-of-interrupt, the A9 watchdog timer, real IRQ entry. Nothing gets past the first `dly_tsk` without it. The probe does this for IRQ 30 only (`--ticks`), with time that advances per idle and per 20000 instructions.
2. **NAND flash**: controller 0x32800000, data port 0x33000000, glue 0x3f000000, IRQ 102, and a flash image with the B and E drives. `FileServiceInitialize` cannot finish without it. This is where the run stops today.
3. **Body microcontroller link** (build and initialize phase 3, "CpuComm"): serial channel, handshake pins, external interrupts. Keys, dials and power state come through it. Not reached yet.
4. **CPU1 running the CC image**, or a model of what the DC expects from it: shared memory 0x41300000, mailbox and lock at 0xfff50000.
5. **Display path** (phase 4): OSD and display at 0x200c0000 / 0x200c2000, `GraphicDriverFactory`, the PPU register drivers behind `PPUControlSpiDriver`, backlight PWM.
6. **External interrupt unit and GPIO inputs**: buttons, card door, card detect. The current model reads every input high.
7. **PWM** at 0x2c012000, the private timer as an interrupt source (IRQ 29) and the global timer (IRQ 27). The reload timers count and interrupt in level 2.
8. **DMA controllers** (IRQs 108..111, 196..199).
9. **SD host** beyond "no card".
10. Low priority: USB device controller (IRQs 92..95, 204, 205), WLAN, the RAW codec (a Python model replaces it at function level), the uncached RAM alias at 0xc0000000, the file service that serves resources by path.

Already good enough as plain storage: clock generator, chip top, MXIC and its tables, interconnect remap, PWM, external interrupt unit, SCU, PL310.

## Boot trace

Order of the calls, from `bootprobe`. Names without `::` are ours.

`main` (0x40313a3c), on the boot stack:

| # | Address | Name | What it does |
|---|---|---|---|
| 1 | 0x4031232c | `dcache_clean_all` | cleans the L1 data cache by set and way |
| 2 | 0x40982a24 | `pl310_clean_inv_all` | PL310 clean and invalidate, 8 ways, under the inter-CPU lock |
| 3 | 0x406b1b6c | `pl310_set_addr_filter` | filter 0x40000000..0xd0000000 |
| 4 | 0x408f66dc | `get_board_version` | reads the 4 strap pins |
| 5 | 0x4031255c | `shared_mem_init` | clears the shared-memory header, stores the board version |
| 6 | 0x40313884 | `early_hw_init` | clock generator, then `gic_setup` (0x403132d0): `Dd_GIC_Init` and 72 lines enabled one by one |
| 7 | 0x40313c00 | `port_init_production` | GPIO data, direction, function and pulls for 18 ports |
| 8 | - | updater check | see Board version and the updater |
| 9 | 0x4030f0ee | `gpv_remap` | writes 0xdb to 0x31000000 |
| 10 | - | `[0x3f000040] |= 0x80` | between `svc 7` and `svc 6` |
| 11 | 0x40313a14 | `mxic_init` | bus arbiter setup |
| 12 | - | release CPU1 | `[0x413ffff0] = 1`, new L1 entry for 0x41300000, `sev` |
| 13 | 0x403124d8 | `kernel_config_init` | kernel constants |
| 14 | 0x40300204 | `kernel_start` | `cps #0x12`, then 0x403695cc; does not return |

Kernel start (0x403695cc), static configuration from tables:

| Created | Count |
|---|---|
| tasks (`cre_tsk`, 0x403158ac) | 13 |
| semaphores | 15 |
| event flags | 6 |
| mailboxes | 3 |
| mutexes | 3 |
| message buffers | 5 |
| fixed-size pools | 2 |
| variable-size pools | 1 |
| cyclic handlers | 11 |

It then starts the tick timer (0x4041343c) and dispatches task 1.

Init task (task 1, 0x40a4efc4): `RootFactory` builds and then initializes the system in phases (0x40a4f904 and 0x40a504a0, verified by disassembly). The log shows `System is started` and `BasicFactory is started` on the way.

| Phase | Build | Initialize | Reached |
|---|---|---|---|
| 0 | `SystemBuildPackage` (Log, Shell, Script tasks) | `SystemInitialize` | yes |
| 1 | `BasicDriverBuildPackage` (GPIO, interrupts, timers, DMA, PWM) | `BasicDriverInitialize` | yes |
| 2 | `FileDriverBuildPackage` (SD, NAND, PPU register drivers), `FileServiceBuildPackage` (flash, file system, DCF, contents, Eye-Fi, movie library, tether) | `FileDriverInitialize`, `FileServiceInitialize` | build yes; initialize stops in the NAND driver |
| 3 | `CpuCommBuildPackage` | `CpuCommInitialize` | no |
| 4 | `DriverBuildPackage`, `ServiceBuildPackage`, `ApplicationBuildPackage` | `DriverInitialize`, `ServiceInitialize`, `ApplicationInitialize` | no |

At the first idle the firmware has made about 1700 kernel service calls and created 28 tasks, 23 semaphores, 40 event flags, 13 mailboxes, 28 mutexes, 5 message buffers, 3 fixed pools, 12 variable pools, 13 cyclic handlers and 1 alarm handler. The full ordered list of named functions is in the probe output ("named functions in order of first entry").

## Tasks and IRQs

### Tasks

A C++ task enters at `Task::Entry` (0x40740a1c) with the `Task` object in r0. It calls the object's `Run` (vtable +8) and then `ext_tsk`. The object holds its name pointer at +0x18. Priority 1 is the highest.

| Id | Priority | Entry or `Run` | Name | Stack size | State at the first idle |
|---|---|---|---|---|---|
| 1 | 1 | 0x40a4efc4 | init task | 0x2000 | waits in `dly_tsk` (NAND power-up) |
| 2..5 | 18 | 0x41204778, 0x412088a4, 0x41207fc0, 0x41208820 | WLAN driver (inferred) | 0x200..0x2000 | never started |
| 6, 7 | 19 | 0x412035f4, 0x41203550 | WLAN driver (inferred) | 0x400, 0x800 | never started |
| 8, 9 | 20 | 0x41203580, 0x412086f0 | WLAN driver (inferred) | 0x200, 0x800 | never started |
| 10 | 21 | 0x404347b0 | HTTP server (inferred) | 0x400 | never started |
| 11 | 23 | 0x40422b90 | HTTP server (inferred) | 0x1000 | never started |
| 12 | 24 | 0x40a592f4 | HTTP handler (inferred) | 0x1000 | never started |
| 13 | 25 | 0x40a59260 | HTTP handler (inferred) | 0x1000 | never started |
| 14 | 31 | 0x4055dd00 | Log | 0x1000 | started 4th, waits in `dly_tsk` |
| 15 | 14 | 0x4055e9f4 | Shell | 0x1000 | started 2nd, waits in `dly_tsk` |
| 16 | 14 | 0x4055e7bc | Script | 0x1000 | started 3rd, waits in `dly_tsk` |
| 17 | 20 | 0x404536d0 | EyeFiStatusMonitor | 0x1000 | never started |
| 18 | 20 | 0x403efe24 | EyeFiService | 0x2000 | never started |
| 19, 20 | 20 | 0x4072fdec | CameraContentsControlService | 0x1800 | never started |
| 21 | 20 | 0x404505a0 | CameraContentsCopyService | 0x1000 | never started |
| 22 | 20 | 0x4072fdec | VendorContentsControlService | 0x800 | never started |
| 23 | 20 | 0x4072fdec | TemporaryContentsControlService | 0x800 | never started |
| 24 | 9 | 0x408d9894 | CardControl | 0x800 | never started |
| 25 | 20 | 0x404f37d4 | CardTemperatureMonitor | 0x800 | never started |
| 26 | 19 | 0x4044ae68 | StoreImageQueue | 0x1000 | never started |
| 27 | 20 | 0x4072fdec | RemoveImageQueue | 0x800 | never started |
| 28 | 20 | 0x4072fdec | TetherFileSeq | 0x1000 | never started |

Tasks 1 to 13 come from the static kernel configuration; only task 1 has `TA_ACT`. Tasks 14 and up are made by `Task::CreateTask` (0x407405e0) through `acre_tsk`. 0x4072fdec is a `Run` shared by several tasks (inferred: a message loop).

Time-event handlers:

| Object | Handler | Period | Made by |
|---|---|---|---|
| cyc 1..10 | 0x412041f4 (WLAN driver, exinf 1..10) | 10 ticks | static configuration |
| cyc 11 | 0x412040d0 (WLAN driver) | 60000 ticks | static configuration |
| cyc 12 | 0x405abac8 (`CyclicTimer`) | 5000 ticks | `EyeFiStatusMonitor::Create` |
| cyc 13 | 0x405abac8 (`CyclicTimer`) | 5000 ticks | `CardTemperatureMonitor::Create` |
| alm 1 | 0x404c6e10 (`AlarmTimer`) | - | `SdHostControllerM7M::Create` |

### Timers

| Timer | Use | Setup |
|---|---|---|
| A9 watchdog, 0xf8100620 | **RTOS tick**, IRQ 30 | `tick_timer_setup` (0x404133a0): load 0x18893, control = 7 (enable, auto-reload, interrupt; watchdog mode off, prescaler 0). Handler 0x404133ec writes 1 to +0x0c and tail-calls `isig_tim` (0x40316998) |
| A9 private timer, 0xf8100600 | busy-wait delays before and during driver init; IRQ 29 has a handler too | `ptimer_start` / `ptimer_wait` |
| A9 global timer | IRQ 27 is enabled with a handler; no register access seen yet | - |

### Interrupts

`gic_setup` (0x403132d0) in `main` enables 72 lines, all routed to CPU0 (target mask 1), all level-sensitive. Priorities: IRQ 30 = 0x08 (highest); 27, 128, 132 = 0x38; 189 = 0x40; 64, 65, 66, 131 = 0x50; all others 0xf0. The CPU interface mask is 0xf8.

Each entry of the first-level table (0x41011b88) is a small stub. Most call `InterruptServer::IntHandler(irq)` (0x4073eeec), which looks the line up in `u32[224]` at 0x41026130 and calls the attached object's method at vtable +8. Drivers attach with `InterruptServer::AttachInterrupt` (0x4073ef48).

State at the first idle (the probe prints every line):

| IRQ | Enabled | Handler | Owner |
|---|---|---|---|
| 27 | yes | 0x40a456a0 | timer driver (inferred: global timer) |
| 29 | yes | 0x40a45b68 | timer driver (inferred: private timer) |
| 30 | yes | 0x404133ec, direct | RTOS tick |
| 48 | yes | 0x409cf7cc | unknown (near `FrontEndAeDriver`) |
| 60, 206, 207 | yes | own stubs 0x4031279c, 0x40313194, 0x4031319c | unknown |
| 64..72, 74..81, 83, 84, 86, 88, 90 | yes | none attached yet | - |
| 92..95, 204, 205 | no | 0x404a1eec | `UdcDriver` (USB device) |
| 96 | yes | 0x40381a90 | SD host (inferred) |
| 99, 100 | yes | 0x4033c2d4, direct | unknown |
| 101 | yes | direct, empty | - |
| 102 | no | 0x40357650 | `NandFlashDriver` |
| 103, 159..161, 194, 195 | yes | none attached yet | - |
| 105 | yes | 0x4030ead6 (Thumb), direct | inside `dd_relc.c` |
| 108..111, 196..199 | 196 only | 0x40a3f710 | DMA (inferred) |
| 118..121, 143..158 | 118, 119, 144, 145, 147, 151, 152 | 0x4036e01c | DMA channels (inferred: the handler tests HDMAC stop-status bits 16..18 and count bits 24..28 through the registers 0x4036a628 writes); not serial |
| 123, 124, 202, 203 | 123, 203 | 0x403ec56c | unknown |
| 125, 126 | no | 0x40a3d7a0 | unknown (near the DMA factory) |
| 128..135, 200, 201 | 128, 131, 132, 201 | 0x405349b0 | `32bitReloadTimerDriver` |
| 136..138, 192 | 137, 138 | 0x40a432b8 | unknown |
| 162..171 | 166 | 0x4034e0a8 | unknown, 5 objects with 2 lines each |
| 172..191, 208..219 | 172, 173, 177, 179, 183..185, 189..191, 212, 217..219 | 0x40443aac | `ExternalInterruptDriver` (32 lines) |
| 220 | yes | 0x40477e2c | unknown |
| 221 | no | 0x4031c368 | unknown |
