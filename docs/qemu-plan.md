# QEMU level-2 emulator plan (decision #27)

Goal: run the KP firmware in real time on both cores, with the same scenarios the Python emulator passes (boot, status screen, keys and dials, SD card, capture, playback, live view with a chosen image source, SD Writer and NAND). The facts behind this plan are in `docs/qemu-plan-recon.md`.

## Shape

- **QEMU**: the latest stable release, today 11.1.x, built from a clean checkout in `ext/qemu` (outside git, like Ghidra). Move to each new stable release when it ships (11.2 is at rc1).
- **Our code lives in this repo** under `qemu/`:
  - `qemu/hw/arm/kp.c`: the board;
  - `qemu/hw/misc/kp-*.c`: our devices;
  - `qemu/patches/`: the few QEMU patches we need, for example the hook table in `translate.c`.
  - `tools/qemu/build.sh` copies these into the checkout, applies the patches and builds `qemu-system-arm` only.
- **Taken from QEMU as is**: `a9mpcore_priv` (SCU, GIC, private timer and watchdog, global timer), `l2x0` (PL310), generic SDHCI + `sd-card`, RAM aliases.
- **Ported to C**: timer32, USIO, IPCU, GPIO, RTC, EXIU (qemu-expeed's EXIU is a base), pmon, cc_keys, cc_periph, display, the Denali NAND controller, and the stub logic (about 1700 lines of Python).
- **Firmware function hooks** (about 38 stubs and 35 taps): a hook table (`qemu/hw/misc/kp-hook.[ch]`), called from a small `translate.c` patch (`qemu/patches/fw-hook.patch`), so a hook can use device state. Chosen in Q1 over a TCG plugin (see there).
- **Kept in Python, as host tools**: the test driver, `keys.py` scripts, `viewer.py` (the browser page), `fatimage.py`, `pfw.py`. They talk to QEMU through QMP, a serial chardev for the log, and QOM properties (for example the image source).
- **Two run modes**:
  - MTTCG, one host thread per core, for real-time use (`soc view`);
  - `-accel tcg,thread=single` or `-icount` for deterministic regression runs.
- **The Python emulator stays** as the reference: every QEMU milestone is checked against its log and frames, until the QEMU side passes all scenarios.

## Milestones

Each milestone ends with a test that runs from Python. Q1 to Q3 come first; the order after that can change.

### Q0: build

- [x] Write `tools/qemu/build.sh`: check out the latest QEMU stable tag into `ext/qemu`, add `qemu/`, apply `qemu/patches/`, build `qemu-system-arm`
- [x] Add an empty `kp` machine that starts and stops cleanly

Acceptance: `qemu-system-arm -M kp -nographic` starts and quits; the build script runs from a clean `ext/`.

### Q1: boot to RTOS idle on both cores

- [x] Board: 1 GB RAM at 0x40000000 with the aliases from `emu/soc/machine.py`, `a9mpcore_priv` with 2 CPUs, `l2x0`, `main.bin` loaded at 0x40000000, reset at 0x40300000
- [x] A small C register-table helper (one table per device, like `emu/soc/device.py`): `qemu/hw/misc/kp-regs.[ch]`
- [x] Boot-minimum devices: timer32, USIO (UART log to a chardev), IPCU, GPIO, RTC, pmon, EXIU, SDHCI without a card; plus what the boot polls: mxic, I2C (CC), NAND glue, plain-storage blocks
- [x] Hook mechanism: prototype one stub (`dma.py` START) and one tap (`Log`) both as a `translate.c` hook table and as a TCG plugin; keep the better one
- [x] Python launcher: `kpemu.py qemu run --ms N --until REGEX [--single] [--regs]`, log from the chardev
- [x] Compare the UART log with the Python emulator as far as QEMU gets (2 lines, `tests/test_qemu_boot.py`)
- [ ] Compare the UART log with the Python emulator up to `RootFactory is started` (needs the Q2 stubs)
- [x] Measure host s per guest s with thread=single and with MTTCG
- [ ] Measure again when the boot runs past the NAND stub, with real work to do
- [x] Replace the temporary log-state poke in `kp.c` (`kp_logpoke`) by the `Log_Prepare` tap of the hook mechanism

Board and devices (done): `qemu/hw/arm/kp.c`, `qemu/hw/misc/kp-*.c`. Run by hand:

    ext/qemu/build/qemu-system-arm -M kp -kernel unpacked/main.bin -display none -monitor none -serial stdio \
        [-accel tcg,thread=single] [-global kp-gpio.board-ver=4] [-global kp-pmon.wake=9]

`-kernel` is main.bin (loaded at 0x40000000); `-serial` is the debug UART. Board straps and the wake cause are device properties.
The Python emulator's `MMIO` ranges that no model covers are `unimp` devices: `-d unimp` shows every access to them.
Decisions on the way:
- MPIDR needs no trick: QEMU's A9 reads 0x80000000 | index, and the firmware parks CPU1 itself (its `wfe` loop at 0x403001d4).
- CPU1 starts 100 ms of virtual time after CPU0 (`KP_CPU1_DELAY_NS`). The DC releases it (flag 0x413ffff0) a few ms before it sets up the log ring at 0x413b0010, and the CC's first log line writes into that ring. Free-running cores lose that race (data abort at 0x40029fe4, `[r4+0x10]` NULL; the Python emulator only avoids it by running CPU0 first). The start is not `arm_set_cpu_on` because its reset drops the event the DC's `sev` already left.
- QEMU's `wfe` really sleeps until `sev`; the Python emulator treated it as a yield.
- The firmware prints on the UART only after `Log_Prepare` (see `docs/mmio.md`). Until the hook mechanism has a tap on its return, `kp_logpoke` in `kp.c` sets the two log-state bytes when `Log_Prepare` has stored its mutex.
- Accesses: devices accept 1 to 8 bytes (the firmware uses `ldrd`).

**Hook mechanism** (decided in Q1). Both candidates were built for the NAND stubs (`nand.py`: init, reset and the rest) and the `Log_Prepare` tap, and both boot to the same point:
- (a) `qemu/patches/fw-hook.patch` (26 lines in 4 files of `target/arm`): the A32 and T32 translators ask `arm_fw_hook_at(pc)` for every instruction they translate and, for a hooked pc, emit a call to the helper `fw_hook` before it. The helper calls `arm_fw_hook_run(cpu, pc)`; when that changed the pc (a stub), it leaves the TB with `cpu_loop_exit_noexc`. The call is part of the cached TB, so caching and chaining need nothing else; hooks are added at machine init, before the first translation. The table is `qemu/hw/misc/kp-hook.c`: address -> list of `bool fn(ARMCPU *, void *)` with a core mask, run with the BQL held, so hooks on both cores under MTTCG are serialised and may raise IRQs and set timers. Helpers in `kp-hook.h`: `kp_arg`, `kp_return`, `kp_jump`, `kp_r32`, `kp_read`, `kp_write`, `kp_irq`.
- (b) a TCG plugin (`-plugin`, API version 7): exec callbacks on the hooked instructions, `qemu_plugin_read/write_register`, `qemu_plugin_write_memory_vaddr`, `qemu_plugin_set_pc`. No QEMU patch, but no way to a device: no IRQ, no timer, no GPIO level (needed by rx113, dma, afsensor).
- Cost, measured: per hit the same, about 44 ns. A hot loop of the boot (0x40443eb4, thread=single, 8 s) ran 181 ns per iteration with a plugin inline counter, 225 ns with a C tap (including the BQL) and 224 ns with a plugin callback reading a register. Without hot hooks, an `-icount shift=0,sleep=off` boot to the same UART line (`QueueNo:11`, DC tick 1227) took 461 ms (C) and 493 ms (plugin) host time, best of 7, QEMU start included: the plugin build pays for its instrumentation everywhere.
- Kept: (a). It reaches device state, is less code (no register-handle lookup, no byte arrays) and costs no more. The plugin prototype was deleted (it was never committed).

**Result of the first run** (`kpemu.py qemu run --ms 4000 --regs`, both modes, 10+ runs, no data abort):
- Log: `[CT] .. [Main_CC ] Accelerometer Init Error.` at about 0.2 s, then `[CT] .. [CCMain  ] Accelerometer Init Error.` about every 127 ms, forever. These are the first two UART lines of the Python run, in the same order (`tests/test_qemu_boot.py`). The Python run goes on with `[CP] .. [Main_CC ] BoardVer : 04` at 342 ms, because there the DC gets on; here it does not.
- Both cores run: CPU1 in the CC kernel, CPU0 (DC) in `Log`/NAND code.
- **First stub-dependent stop:** CPU0 spins on the NAND controller interrupt status 0x32800410 (waits for bit 13, reset complete) at 0x4062aafc, inside the library function 0x4062aacc. Its caller chain on the stack is 0x4062c1b4, 0x4062d104: it is the body of `init(work memory 0x30000000)` at 0x4062D0C8, which `emu/soc/stubs/nand.py` replaces (`SUCCEED`, together with 0x4062D2D0 reset). The Python device `nandc.py` answers the reset-complete bit only with `--set nand` or `boot_pins=0`. So the next work is the NAND stubs of Q2 (or the Denali model of Q5), not a missing boot device.
- Speed: in real-time mode the guest clock is the host clock, so 1.0 host s per guest s (MTTCG 995 and single-thread 995 guest ms per host s by the DC tick at 0x410120c8) and the cores wait on the poll. With `-icount shift=0,sleep=off` the same poll loop runs at 68 guest ms per host s (about 15 host s per guest s, 1 ns per instruction): MMIO-bound, so the number is only a floor until the boot has real work.

### Q2: status screen

- [ ] Port the stubs the boot needs: files, flash, nand, corecomm, rx113, sric, ppu, i2c, afsensor
- [x] Port the display device: frame out as a QEMU console and as PNG
- [ ] Check the private-timer clock (QEMU 100 MHz vs our inferred 100.5 MHz)

Acceptance: the status screen PNG matches the Python one (no lens and `lens=kaf`).

### Q3: keys, dials and the browser viewer, in real time

- [x] Port cc_keys and the RX113 buttons; keys and dials set through QMP or a chardev
- [x] Make `viewer.py` drive QEMU: frames, keys, dials, state; the same page
- [ ] Run the menu, info and dial scenarios (`tests/test_soc_lens_dials.py`, `tests/test_soc_viewer.py`) on QEMU

Display and keys (done, tested without firmware: `tests/test_qemu_ui.py`, `tests/test_qemu_viewer.py` on `-M kp-devtest`): `qemu/hw/misc/kp-disp.c` (registers and frame composition as `frame.py`, console 720x480, QMP `screendump` png/ppm), `kp-keys.c` (state and keyboard; QOM on `/machine/kp-keys`: `keys` bit mask, `dial`, `sfd`, `turn-fd|rd|sd`, `lens`, read-only `matrix`, `ports`, `wake`), `kp-ui.h` (the C API for the board and the CC port-chip hooks). The board still has to call `kp_disp_create` and `kp_keys_create`, and the hooks `kp_keys_port_*`. `kpemu.py qemu view` is `emu/targets/qemu_view.py`. Guest time in the viewer is host time (real-time mode).

Acceptance: `soc view` on QEMU runs at 1 s host per guest s or better and the dial tests pass.

### Q4: SD card, capture, playback, live view

- [ ] SD card: QEMU `sd-card` with a FAT image from `fatimage.py`; the firmware's file stub only where the hardware path is not modelled
- [ ] Port capture, mech, jpeg (host JPEG through a library or a helper process), dma, rawcodec
- [ ] Live view: VSYNC and ColorProcess timers; frames from the same ffmpeg pipe as `emu/soc/framesource.py`, the source switched at run time through a QOM property from the viewer's dropdown
- [ ] Run the capture, playback and live-view scenarios

Acceptance: `tests/test_soc_capture.py`, `test_soc_playback.py` and `test_soc_liveview.py` pass on QEMU; a webcam source shows in `soc view`.

### Q5: recovery path

- [x] Port the Denali NAND model and `romboot.py` (`boot=nand`): `kp-nandc.c`, `kp-romboot.c`, `kp-relc.c`, `kp-nand.h`; tested by `tests/test_qemu_nand.py`; `kp.c` wiring (`boot=nand`) pending
- [ ] Run the SD Writer scenarios (`tests/test_soc_sdwriter.py`, `test_soc_sdwriter_entry.py`, `test_soc_rx113_boot.py`)

Acceptance: the stage 1 to 3 recovery tests pass on QEMU.

### Q6: switch over

- [ ] Make every `tests/test_soc_*.py` run against a backend chosen by an option (python or qemu)
- [ ] Make QEMU the default for `soc run` and `soc view`; keep the Python emulator for reference diffs
- [ ] Update `docs/soc.md`, `docs/scenarios.md` and the handoff

## Risks

- **Hook volume.** About 70 hook sites, many in the middle of functions, and many need device state. A TCG plugin alone cannot reach devices. The Q1 prototype decides.
- **MTTCG races.** The single-thread Python emulator ran CPU0 before CPU1 in each quantum and hid races; real parallel cores may show new boot orders. The single-thread mode stays for regression runs.
- **Stricter hardware models.** QEMU's GIC is stricter about levels, MMIO access sizes matter (USIO is read bytewise), and the PL310 dummy registers may differ.
- **Timing.** In real-time mode guest time follows the host clock, so a slow host stretches nothing but may drop frames; deterministic tests need icount or thread=single.
- **QEMU updates.** Our patches must be small so that moving to each new stable release stays cheap.

## Agents

At most 2 at once, on the cheaper models (decision #25). Sonnet for ports with a Python reference, Opus for the hook mechanism in Q1. Small integration edits in the main session. Commits with explicit file lists.
