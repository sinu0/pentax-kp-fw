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
- [x] Python launcher: `kpemu.py qemu run --ms N --until REGEX [--after MS] [--single] [--regs]`, log from the chardev, QEMU's stderr (stub log lines) as `qemu: ` lines
- [x] Compare the UART log with the Python emulator as far as QEMU gets (2 lines, `tests/test_qemu_boot.py`)
- [x] Compare the UART log with the Python emulator up to `RootFactory is started` (needs the Q2 stubs)
- [x] Measure host s per guest s with thread=single and with MTTCG
- [x] Measure again when the boot runs past the NAND stub, with real work to do
- [x] Replace the temporary log-state poke in `kp.c` (`kp_logpoke`) by the `Log_Prepare` tap of the hook mechanism
- [ ] Find why one loaded MTTCG run did not reach `RootFactory is started` in 8 s (see the boot result below)

Board and devices (done): `qemu/hw/arm/kp.c`, `qemu/hw/misc/kp-*.c`. Run by hand:

    ext/qemu/build/qemu-system-arm -M kp -kernel unpacked/main.bin -display none -monitor none -serial stdio \
        [-accel tcg,thread=single] [-global kp-gpio.board-ver=4] [-global kp-pmon.wake=9]

`-kernel` is main.bin (loaded at 0x40000000); `-serial` is the debug UART. Board straps and the wake cause are device properties.
The Python emulator's `MMIO` ranges that no model covers are `unimp` devices: `-d unimp` shows every access to them.
Decisions on the way:
- MPIDR needs no trick: QEMU's A9 reads 0x80000000 | index, and the firmware parks CPU1 itself (its `wfe` loop at 0x403001d4).
- Both cores start at reset. The DC releases CPU1 (flag 0x413ffff0) about 6 ms before it gives the CC's log ring (0x413b0000) its buffer (+0x10 = 0x413b0014, written at 0x4074145c), and the CC's first log line writes into that ring about 3 ms later. That is a real race: with the DC's thread stalled 50 ms at 0x4074145c the CC takes a data abort at 0x40029fe4 (`[r4+0x10]` NULL); the Python emulator avoids it only by running CPU0 first in each quantum. A hook at the entry of the CC's ring writer (0x40029EAC, `kp.c`) waits until the ring has a buffer (`kp_wait`). It replaced a 100 ms start delay of CPU1, which put every CC line 100 ms late; a wait in the middle of the writer was wrong (it had read the ring's fields already: `log buffer overflowed`).
- Both cores write that ring (0x41026548 for the DC's writer, 0x4102654c for its Log task and 0x40201ee4 for the CC all hold 0x413b0000) under the inter-core lock (IPCU mailbox 2 SRC: the DC writes 0x4000, the CC 0x8000), but the DC's Log task (`FUN_407434d0`) polls and parses it without the lock, and the writers move the write index before they store each byte (CC: `str` at 0x40029fe0, `strb` at 0x40029fe4). A CC vCPU stopped inside an entry (a time slice under `-icount`, a host preemption under MTTCG) let the DC format a half-written entry: the Data Abort `strcmp(NULL, "OVF")` at 0x4074867c (`FUN_40741e30(entry+8)` from `FUN_407432d4`), or a stale pointer as DFAR; the Log task then dies and the UART goes quiet. On the SoC an entry takes well under a microsecond. A hook at the Log task's poll (0x40743524, `kp.c`) sends it down its own empty-ring path (10 ms `dly_tsk`, poll again, 0x40743514) while the CC holds the lock; a spin there instead (`kp_wait`) could starve the DC's lower tasks. `qom-set /machine cc-log-stall MS` stops the CC's next entry after its write index (`tests/test_qemu_log_ring.py`: without the hook the abort comes every time, icount and MTTCG; with it, none). The Python emulator has the same race at a CC slice end (20000 instructions; it hit `tests/test_soc_save_nandfs.py` once the photometry tap shifted the timing) and the same hook (`emu/soc/cc.py`).
- QEMU's `wfe` really sleeps until `sev`; the Python emulator treated it as a yield.
- The firmware prints on the UART only after `Log_Prepare` (see `docs/mmio.md`): a tap on its return (`kp.c`) sets the two log-state bytes, as `usio.py`.
- QEMU's GIC drops a pulse on a level-sensitive SPI (the firmware leaves them all level-sensitive; the Python GIC latched pulses). Pulses go through the EXIU instead, which is now a model (`kp-exiu.c`): an edge channel latches until REQCLR, a level channel follows its pin, inputs idle high, MASK starts all masked, outputs on GIC 172..191 and 208..219. The RX113's SSHS is EXIU pin 17 (`kp_ext_irq`).
- Accesses: devices accept 1 to 8 bytes (the firmware uses `ldrd`).

**Hook mechanism** (decided in Q1). Both candidates were built for the NAND stubs (`nand.py`: init, reset and the rest) and the `Log_Prepare` tap, and both boot to the same point:
- (a) `qemu/patches/fw-hook.patch` (29 lines in 4 files of `target/arm`): the A32 and T32 translators ask `arm_fw_hook_at(pc)` for every instruction they translate and, for a hooked pc, emit a call to the helper `fw_hook` before it and end the TB after it (`translator_io_start`: under `-icount` only a TB's last instruction may read the clock, and the RX113 hooks do). The helper calls `arm_fw_hook_run(cpu, pc)`; when that changed the pc (a stub), it leaves the TB with `cpu_loop_exit` and the `exception_index` the hook left: -1, or `EXCP_YIELD` for `kp_wait` (run the instruction again after the other vCPU had a turn, also in thread=single). The call is part of the cached TB, so caching and chaining need nothing else; hooks are added at machine init, before the first translation. The table is `qemu/hw/misc/kp-hook.c`: address -> list of `bool fn(ARMCPU *, void *)` with a core mask, run with the BQL held, so hooks on both cores under MTTCG are serialised and may raise IRQs and set timers. Helpers in `kp-hook.h`: `kp_arg`, `kp_return`, `kp_jump`, `kp_wait`, `kp_r32`, `kp_read`, `kp_write`, `kp_irq`, `kp_ext_irq`, `kp_log`.
- (b) a TCG plugin (`-plugin`, API version 7): exec callbacks on the hooked instructions, `qemu_plugin_read/write_register`, `qemu_plugin_write_memory_vaddr`, `qemu_plugin_set_pc`. No QEMU patch, but no way to a device: no IRQ, no timer, no GPIO level (needed by rx113, dma, afsensor).
- Cost, measured: per hit the same, about 44 ns. A hot loop of the boot (0x40443eb4, thread=single, 8 s) ran 181 ns per iteration with a plugin inline counter, 225 ns with a C tap (including the BQL) and 224 ns with a plugin callback reading a register. Without hot hooks, an `-icount shift=0,sleep=off` boot to the same UART line (`QueueNo:11`, DC tick 1227) took 461 ms (C) and 493 ms (plugin) host time, best of 7, QEMU start included: the plugin build pays for its instrumentation everywhere.
- Kept: (a). It reaches device state, is less code (no register-handle lookup, no byte arrays) and costs no more. The plugin prototype was deleted (it was never committed). (Measured before the TB end was added; that adds one TB boundary per hook site.)

**Result of the boot to `RootFactory is started`** (`tests/test_qemu_boot.py`):
- Stubs in C, one file per Python module (`qemu/hw/misc/kp-stub-<name>.c`): nand, flash, files, rx113, sric, i2c, ppu, and of capture only the AE-sensor tap (without it `VALID AE SENSEOR FUNC CALL 1`). Not needed for these lines, so not ported: corecomm (its `cc_Log` tap only feeds the Python host log), afsensor, dma, the cc_keys taps. Shortcuts noted in the files: no `--set flash=FILE`, `sdcard=DIR`, `rx113_log`, `sric_log`; the RX113 blocks stay at their start values.
- UART lines up to the DC's `RootFactory is started`, ANSI colours and ticks ignored: the same 72 lines as the Python run, each core's in the same order (DC `[D?]` 49, CC `[C?]` 18, untagged 3, CC `[CT]` 2), in MTTCG (10 runs), `--single` and `--single -icount`. Also 30 MTTCG runs with other QEMUs loading the host, and 4 with the DC stalled 50 ms at the ring set-up.
- Not the same: how the two cores' lines interleave. Both append to one log ring at their own speed (the Python emulator runs them at the same instruction rate, QEMU at host speed), and the CC prints `[CT]` lines straight to the UART, sometimes inside a DC line (the test cuts them out). The test compares each core's lines on their own.
- Speed: real time (MTTCG, no icount) reaches `RootFactory is started` 0.29 s after start, guest time = host time. With `-icount shift=0,sleep=off` (1 ns per instruction, deterministic) the same line comes at 48 guest ms, 0.33 s host after start (QEMU start included), and afterwards the guest runs at about 4.9 host s per guest s (CC tick 25 -> 1976 in 9.6 host s): one host thread at about 200 MIPS for a clock that wants 1000. The Python emulator needs about 2 host s for its 1.5 guest s run.
- Once, in a loaded 30-run batch, a run did not reach `RootFactory is started` in 8 s (the CC went on printing); not seen again in 180 loaded runs. Watch for it.

**Result of the first run**

**Result of the first run** (`kpemu.py qemu run --ms 4000 --regs`, both modes, 10+ runs, no data abort):
- Log: `[CT] .. [Main_CC ] Accelerometer Init Error.` at about 0.2 s, then `[CT] .. [CCMain  ] Accelerometer Init Error.` about every 127 ms, forever (gone since `kp-stub-level.c` answers the accelerometer). These were the first two UART lines of the Python run, in the same order (`tests/test_qemu_boot.py`). The Python run goes on with `[CP] .. [Main_CC ] BoardVer : 04` at 342 ms, because there the DC gets on; here it does not.
- Both cores run: CPU1 in the CC kernel, CPU0 (DC) in `Log`/NAND code.
- **First stub-dependent stop:** CPU0 spins on the NAND controller interrupt status 0x32800410 (waits for bit 13, reset complete) at 0x4062aafc, inside the library function 0x4062aacc. Its caller chain on the stack is 0x4062c1b4, 0x4062d104: it is the body of `init(work memory 0x30000000)` at 0x4062D0C8, which `emu/soc/stubs/nand.py` replaces (`SUCCEED`, together with 0x4062D2D0 reset). The Python device `nandc.py` answers the reset-complete bit only with `--set nand` or `boot_pins=0`. So the next work is the NAND stubs of Q2 (or the Denali model of Q5), not a missing boot device.
- Speed: in real-time mode the guest clock is the host clock, so 1.0 host s per guest s (MTTCG 995 and single-thread 995 guest ms per host s by the DC tick at 0x410120c8) and the cores wait on the poll. With `-icount shift=0,sleep=off` the same poll loop runs at 68 guest ms per host s (about 15 host s per guest s, 1 ns per instruction): MMIO-bound, so the number is only a floor until the boot has real work.

### Q2: status screen

- [x] Port the stubs the boot needs up to `RootFactory is started`: files, flash, nand, rx113, sric, ppu, i2c, capture (AE sensor tap only)
- [x] Port the stubs the status screen needs: `kp-stub-keys.c` (cc_keys taps over `kp-keys.c`), afsensor, dma, jpeg (decode and analyse only), rawcodec (the icon Huffman stage: without it the DC waits for the hardware and the screen stays black), mech; the RX113 stub follows the keys device (disp/light/gps). Not ported: corecomm (it only feeds the Python host log)
- [x] Port the display device: frame out as a QEMU console and as PNG
- [x] Check the private-timer clock (QEMU 100 MHz vs our inferred 100.5 MHz): not needed, left as is. The boot, the status frame (pixel-exact) and the keys do not depend on it; the cost is a 1.005 ms scheduler tick (0.5 %), guest time 1.01 host s per guest s in MTTCG

Acceptance: the status screen PNG matches the Python one (no lens and `lens=kaf`). Met: `tests/test_qemu_status.py`.

**Result of Q2** (`tests/test_qemu_status.py`, `tests/test_qemu_viewer_kp.py`, `tests/test_qemu_bootnand.py`):
- `kpemu.py qemu run` got `--lens`, `--dial`, `--sfd` (qom-set on /machine/kp-keys while the machine is stopped with `-S`) and `--screendump FILE.png`.
- "New Mode Id 1" comes 410 ms after start in MTTCG (DC tick 364 to 424 depending on the run), 540 ms host time with `-icount`. The first status frame follows within about 1 s.
- Frame: 720x480, **pixel-identical** to the Python emulator (`soc run --cores 2 --ms 3000 --png`) for no lens and `--lens kaf`, 3 MTTCG runs and 1 `--single -icount shift=0,sleep=off` run per lens; no tolerance needed (QEMU's PNGs are RGB, Python's are palette, so pixels are compared, not files). The JPEG stub spawns `magick` like the Python one (decision #22): same decoder, same planes, and the simplest thing that works (no library to link in QEMU's build; `g_spawn_sync` plus two temporary files, as it has no stdin).
- Speed (UART tick of the CC against host time, 8 to 10 s runs): MTTCG 1.01 host s per guest s; `-icount shift=0,sleep=off` 4.0 host s per guest s (was 4.9 before the status-screen work, which has real work to do).
- Viewer on `-M kp` (`qemu view --dial M --lens kaf`, driven through its page endpoints): the status screen appears, an e-dial turn (`/dial fd 3`), INFO and MENU each change the frame within the test's 6 s. The viewer's own `speed` field is `None` on QEMU (no guest clock there yet).
- Live view on `-M kp`, `live` lever through kp-keys: mode 2 comes at once and the frame changes; mode 3 comes about 10 s later, and then the LiveView service logs `SLVS-EC Training NG`, `WaitForProcess() NG` and `Frame Drop by Process` every second: the sensor link of `emu/soc/stubs/capture.py` (SLVS-EC training, process wait) is not ported yet, so the testsrc picture does not reach the screen (the frame source fills the buffers: `liveview: filled 256x192`). Fixed in Q4: the two sensor-link stubs (see Result of Q4).

### Q3: keys, dials and the browser viewer, in real time

- [x] Port cc_keys and the RX113 buttons; keys and dials set through QMP or a chardev
- [x] Make `viewer.py` drive QEMU: frames, keys, dials, state; the same page
- [x] Run the menu, info and dial scenarios on QEMU: `tests/test_qemu_viewer_kp.py` (e-dial, INFO, MENU through the viewer on `-M kp`). The mode-dial, smart-function-dial and 3rd-dial checks of `tests/test_soc_lens_dials.py` run on QEMU too: `tests/test_qemu_lens_dials.py` (same file, `KP_BACKEND=qemu`; no device fix was needed; 3 parallel runs pass)

Display and keys (done, tested without firmware: `tests/test_qemu_ui.py`, `tests/test_qemu_viewer.py` on `-M kp-devtest`): `qemu/hw/misc/kp-disp.c` (registers and frame composition as `frame.py`, console 720x480, QMP `screendump` png/ppm), `kp-keys.c` (state and keyboard; QOM on `/machine/kp-keys`: `keys` bit mask, `dial`, `sfd`, `turn-fd|rd|sd`, `lens`, read-only `matrix`, `ports`, `wake`), `kp-ui.h` (the C API for the board and the CC port-chip hooks). The board still has to call `kp_disp_create` and `kp_keys_create`, and the hooks `kp_keys_port_*`. `kpemu.py qemu view` is `emu/targets/qemu_view.py`. Guest time in the viewer is host time (real-time mode).

**Auto power off and wake (done, `tests/test_qemu_wake.py`, about 2.5 min).** The black screen in `qemu view` after about a minute is the camera's auto power off, not an LCD blank: the default time is 1 minute, the DC logs `TriggerShutDown(1)!` at 60.3 s, `Power Hold Force Off`, `CIS Shut Down Power Mclk...`, and the CC ends in `ShutDown process complete!`. The `PH ON->OFF` lines after a half press are the AE power-hold timer (`PowerHoldService`), not a wake. In the shutdown the DC (`FUN_4054f888`, the sensor/PPU supply) writes a PPU register and then waits for PP_Hs (P0.7) to go low; nothing drove it, so the DC hung there for good, the LCD stayed as the last frame (it only went black by chance) and the supply was never cut. The real camera cuts the supply at "PPU and DC/DC Shut Down" (`FUN_4054f9ac`) and the RX113, which stays alive, boots it again on a key. Model: `kp-stub-ppu.c` pulls PP_Hs low on entry to `FUN_4054f888` (the PPU answers) and, at `FUN_4054f9ac`, calls `kp_keys_power_cut()`: the display resets (black) and the next key press (`set_down` in `kp-keys.c`, any key, INFO or the half press) raises PP_Hs and requests a machine reset, which boots to the status screen (about 4 s of host time). That needed reset handlers: every `kp_regs` device registers one (`kp-regs.c`) and `kp-disp.c` got `kp_disp_reset`; ROM and RAM were already restored by the loader. Not checked: the Python emulator (same firmware, same PP_Hs poll, so it should hang the same way; its GPIO model never drives P0.7); whether a real KP wakes on every key or only on the half press and the power switch (the DC shell's wake bits are `main`/`sws`, `pmon.py`); the power-save time setting (`AutoPowerOffTimerService::SetAutoPowerOffTime`, 0x4045c154) is not poked, the test runs in real time.

**Leaked QEMU processes (fixed).** Launchers started QEMU with a plain `Popen`, so a killed or crashed Python parent left it running at 100% CPU. `emu/targets/qemu.py` now has `spawn()` (`prctl(PR_SET_PDEATHSIG, SIGKILL)` in the child): `qemu run`, `qemu view`, `Session` and the tests that start QEMU use it, so QEMU dies with its parent even after `kill -9`. Note that `.venv/bin/python` is a wrapper: QEMU's parent is the inner interpreter.

Acceptance: `soc view` on QEMU runs at 1 s host per guest s or better and the dial tests pass.

**Flaky status test (fixed).** The no-lens status screen has a blinking "F --" (box x 499..622, y 75..116, 1216 pixels; the same blink `tests/test_soc_lens_dials.py` notes). The Python reference is dumped at a fixed guest time and always lands in one phase; QEMU's screendump lands in whichever phase host time gives, and a loaded machine shifts it (8 loops x 4 in parallel: 31 of 32 frames differed, only there). Not a race or a half-drawn frame. `tests/test_qemu_status.py` now compares everything outside that box; with a lens the frame is still exact. A stable-frame wait would not help (a blink never settles).

**Lost RX113 presses (fixed 2026-11-29).** `press("disp", 200)` lost about 1 press in 100 in the suite, so tests used `Session.press_until`. Measured with a stress script (disp 200 ms, mode 1 <-> 6, N busy loops on the 24-core host) and trace hooks on the DC's 0x2a00 send (`FUN_406cf3ac`), its CoreCommunicationService slot (`FUN_404edfa4`/`FUN_404ee004`, `SendData` 0x404ee3c0), the IPCU SEND, the CC's handler `FUN_400d376c` (writes block bytes 12..16 at 0x41300020) and `SwitchService::BuildSwitchInfo` (0x403753fc, the DC's only reader of the block). The CC scan `FUN_400d2220` was not involved (it rewrites the block only while CC records exist). Three host-speed causes, no protocol bug:
- **Unseen press:** the CC wrote byte 12 = 0xe0 and 200 ms later 0xe4 correctly, but BuildSwitchInfo (every ~80 ms idle, max gap 94 ms) did not run in between: on a loaded host its gaps reach 1.1 s of guest time (MTTCG guest time follows the host clock). The block is a level, the DC makes the edge, so the press vanished.
- **Lost message, IPCU:** the SEND wait in `kp-ipcu.c` gives up after 5 ms (acks took up to 14 ms under load) and the DC's next message overwrote the 0x2a00 in mailbox 0. A lost release leaves the button down and the next press has no edge. A longer wait is no cure: with 50 ms both cores sometimes waited for each other in SEND (mb0 DC->CC and mb1 CC->DC) and stalled for the whole 50 ms.
- **Lost message, DC slot:** `FUN_404edfa4` keeps one message, and a 0x2600 from another task overwrote the 0x2a00 before the CoreCommunicationService task sent it (`slot OVERWRITE 00002a00 by 00002600`): a firmware race that the emulator's timing widens.
Fix, all in `kp-stub-rx113.c`, checked at each BuildSwitchInfo: a pressed button stays down until the DC has read it down (at most 3 s), and a switch change the block still lacks 100 ms after it was sent goes out again (only the stub's own changes, so an agent's CC-record hold is not fought; a repeat of the same byte is harmless). Results (`press_until` dropped): 12 busy loops 1/300 lost before, 0/500 after; idle 0/300 before. At 20-32 busy loops the remaining losses come with the CC's `AF_PWM_OFF_ERROR` / `AfSensor.cpp:360 WaitAfCpControl` assertion right after the press: the DC saw the press, the firmware's own AF-sensor timeout aborts the mode change (not the key path; a lost answer, fixed below: "CC AF control answer"). Not fixed: the Python twin (`emu/soc` is single-threaded, no host starvation).

**IPCU mutual SEND wait (fixed 2026-11-30).** A vCPU inside the SEND wait of `kp-ipcu.c` takes no interrupt, so when the DC waits in a SEND to the CC (mb0) and the CC then sends to the DC (mb1), neither reads the other's mailbox and both wait out the cap. Now the second sender does not wait when the other vCPU is blocked in a SEND whose acknowledge has not come (one already acknowledged is only about to wake: counting those too made 55 "mutual" waits out of 8 real ones); it returns, takes the other's request, and that wait ends. With that the cap is 50 ms (was 5). QOM counters on `/machine/kp-ipcu`: `sends` (SENDs with a receiver), `overwrites` (a request withdrawn by SEND 0 or replaced before the receiver took it), `timeouts`, `mutual` (waits skipped), `wait-us` (guest time in SEND waits). Stress: MENU in/out 300 times (150 ms press, 400 ms after), 16 busy loops, about 32000 SENDs a run:

| cap, break | timeouts | mutual | wait | overwrites | lost presses |
|---|---|---|---|---|---|
| 5 ms, no (before) | 38 | 8 | 4.4 s | 0 | 0 |
| 5 ms, yes | 30 | 6 | 4.8 s | 0 | 2 |
| 50 ms, no | 23 | 12 | 5.5 s | 0 | 0 |
| 50 ms, yes (now) | 0 | 4 | 4.4 s | 0 | 1 |

No message was overwritten in any run, even with no wait at all (cap 0, 12 busy loops, 30 presses): the DC frees mailbox 0 only after the CC's acknowledge, so at this load the IPCU loses nothing and the gain is that no SEND times out and no wait is spent on a blocked receiver. Each run had as many assertions in the log as lost presses (likely the `AfSensor.cpp:360` kind of a slow host above; not checked), and no IPCU event explains them. `tests/test_qemu_ipcu.py` forces the mutual SEND with a 34-word guest program instead of the firmware (the DC sends and waits, the CC sends back, then takes the DC's message): the DC waits under 1 ms; without the break both time out.

**CC AF control answer (fixed 2026-11-29).** Before the AF sensor starts or stops (lever LV, remote LV, other mode changes) the CC's `FUN_400b56e0` sends the DC command 0xa0/0x0f (on/off) through CoreCommunicationService (IPCU mailbox 5) and then sets the awaiting byte CoreComInstructionService +0x31. `AfSensor::WaitAfCpControl` 0x4009966c polls that byte for up to 1000 ms of TMR6 time, not 1 ms: the elapsed helper 0x40048e6c divides by 27 and by 1000, and the limit is 1000. The CC's IPCU interrupt (`FUN_400af680`, line 50, mailbox 6 -> `FUN_400aeec0` -> `FUN_400b574c`) clears the byte when the DC's answer comes, 0.3..3 ms later. Under host load the CC vCPU was held between its SEND and the set (in the IPCU SEND wait, then waiting for a host CPU) for longer than the DC took to answer. The interrupt cleared the byte, the set came after it, and the wait ran its full 1000 ms with no answer to come (`AF_PWM_OFF_ERROR`, `AfSensor.cpp:360`, the mode change stops). Trace taps (24 busy loops): in every timeout the DC's mailbox-6 answer came before the CC's set; in every good wait it came after. So this was a lost answer, not slow emulation. Fix in `kp-stub-afsensor.c`: a tap on the `bl` to the send sets the byte first, and a tap on the `strb` skips it when the answer has already cleared it (and logs `afsensor: the DC's 0xa0/0x0f answer came before the CC set its wait flag`). That is the SoC's order: there the set follows the send by a few instructions, far less than the DC's answer time. On an idle host nothing changes for the guest: the byte is set three instructions earlier and nothing reads it in between. `test_qemu_lvjpeg` with 24 busy loops (24-core host, load 21..30), runs alternated:

| build | test failures | AF_PWM_OFF_ERROR timeouts | early answers caught |
|---|---|---|---|
| before | 5 of 8 | 27 | - |
| fixed | 1 of 8 | 0 | 33 |

The two "lever live view did not start" failures (one each build) had no timeout in the log; their cause is open (handoff). Idle host: `test_qemu_lvjpeg`, `_af`, `_afc`, `_lv_af`, `_liveview`, `_rx113_boot` pass.

The same send-then-set order follows 12 other CoreComInstructionService sends (`bl 0x400af17c` at 0x400b4e28..0x400b567c, bytes +0x24..+0x35); not checked whether anything waits on those bytes, not changed.

### Q4: SD card, capture, playback, live view

- [x] SD card: QEMU `sd-card` on the SDHCI with a FAT image from `fatimage.py` (launcher `--sdcard DIR|IMG`); the firmware's file stub serves C: from DIR in place, as the Python emulator does (the SDHCI card is only for the SD Writer there too)
- [x] Port capture, mech, jpeg (host `magick`, decode and encode), dma, rawcodec
- [x] Live view: VSYNC and ColorProcess timers; frames from the same ffmpeg pipe as `emu/soc/framesource.py`, the source switched at run time through a QOM property: `kp-framesrc.c`, `kp-stub-liveview.c`, `tests/test_qemu_framesrc.py`
- [x] Run the capture, playback and live-view scenarios: `tests/test_qemu_capture.py`, `test_qemu_playback.py`, `test_qemu_liveview.py`
- [x] Live view speed: an in-process scaler for the 2000x800 -> 720x480 resize instead of `magick` per frame (see the numbers below)

Acceptance: `test_soc_capture.py`, `test_soc_playback.py` and `test_soc_liveview.py` scenarios pass on QEMU (met, MTTCG and `-icount`); a webcam or video source shows in `qemu view`.

**Result of Q4**:
- SD card: `kpemu.py qemu run --sdcard DIR|IMG --photo PICTURE`; `emu/targets/qemu.py` also has `Session` (a running QEMU for tests: log, keys, guest-time waits, screendumps). A DIR becomes a FAT32 image of its root files, padded to a power of two (QEMU wants that), on the SDHCI, and the machine property `sdcard=DIR` makes the file stub serve DIR as C: in place: the JPEG a shot writes lands in DIR, no copy-out is needed. An IMG goes on the SDHCI as it is (writable); the stub's C: is then empty (shortcut: no FAT reader). Machine properties `sdcard` and `photo` (what a shot develops; default the newest frame of a camera or video source, else `logo:`).
- Capture (`kp-stub-capture.c`, `kp-stub-jpeg.c` encode): release permission, no AE sensor, sensor link (`TRAINING_COMPLETE` and `STANDBY_IN_COMPLETE` return 1: **this was what live view lacked**, no more `SLVS-EC Training NG`, `WaitForProcess() NG`, `Frame Drop by Process`; mode 3 comes about 3 s after mode 2 as in Python), read-out, development of the full frame and the 720x480 one, resizer by `magick`, JPEG encode by `magick` (baseline, JFIF dropped), the firmware writes the Exif and APP7 parts. A shot gives one `IMGP0001.JPG` of 6016x4000, 829058 bytes, the same layout as the Python test checks. `magick` runs through temporary files (`kp_magick`, `@IN` and `@OUT` in its arguments).
- Three things that made the real-time (MTTCG, or thread=single without icount) runs flaky, and their fixes (before them about half of the shots wrote no file):
  - **The codec interrupt came too early.** A timer started at the entry of `EncodeProcess` (1 ms) could fire before its body had set up what the handler looks for, because the body runs in real time and its first run is translated first. Now the entry only notes the flag and the timer starts from hooks at the return sites of the three `bl` calls (0x403B32D4 analyze, 0x405092D0 decode; a 50 ms timer from the entry is the fallback). Encode is hooked at `EncodeProcess`'s own `pop pc` (0x40508C38), as the agent and apps call it from outside main.bin (2026-11-30).
  - **Slow hooks stalled the guest clock only in icount.** A `magick` of a second inside a hook holds the BQL, but in real-time mode the virtual clock goes on, so the firmware's waits and its CC timed out. `kp_time_stop()` and `kp_time_start()` (`kp-hook.c`) stop the virtual clock around the host work (magick, plane copies, the live-view ring-buffer fill), so hooks take no guest time, as in the Python emulator and under `-icount`. A QOM property `guest-ms` on `/machine/kp-keys` reads the guest clock; `Session.run(ms)` waits in guest time (a key release 300 ms after the press has to follow the guest's events, not host time).
  - `kp_hook_pc()` gives a hook the address it is hooked at (`env.regs[15]` is stale inside a hook, and writing it there breaks the translation block: a tap's log line came out garbled), so a hook can continue at `pc + 4` (the waits that Python patches to `mov r0, #1`).
- Playback: `disp` with that card enters mode 190, `resized 6016x4000 (4:2:2)` runs, the frame has about 18000 colours.
- Live view: steady in mode 3, no errors for seconds; a lavfi `testsrc` clip shows different frames from one screendump to the next, and `qom-set /machine/kp-framesrc source` to another clip (`smptebars`) changes the picture.
- Tests (all skip without `qemu-system-arm`, and without `magick` or `ffmpeg`): capture, playback and live view each run MTTCG twice (`QEMU_CAPTURE_RUNS`, `QEMU_PLAYBACK_RUNS`, `QEMU_LIVEVIEW_RUNS`) and once `-icount`; each file also ran in 3 batches of 2 MTTCG + 1 icount, all passed, and about 20 single capture runs after the fixes. The icount runs are deterministic. Wall time: capture 55 s, playback about 90 s, live view about 100 s.
- Live-view speed (`kp-stub-capture.c` resizes the 2000x800 live frame to the 720x480 display layer with `magick` for every new frame; the clock stands still meanwhile): with a 1280x720 30 fps lavfi clip the screen changes **11.8 times per wall second** (screendump polling, 15 s) while the guest runs at 0.37 guest s per host s, i.e. 32 frames per guest second (the clip's 30 fps). The viewer polls the LCD at 10 Hz, so it shows at most 10 per second. The Python emulator needs 85 s of wall for 12 s of guest. An in-process scaler instead of `magick` is the next speed-up (open box above).
- **Live-view speed after the scaler** (`scale_plane` in `kp-stub-capture.c`: separable triangle filter on the Y, Cb, Cr planes, bilinear up and box-like down; the resize takes 6 to 9 ms for 2000x800 -> 720x480 with its checksum and plane copies; `magick` stays for JPEG encode and decode and for the `logo:`/photo develop). Same 1280x720 30 fps clip, no polling (the host was loaded by other agents, load average 6 to 14): **0.23 -> 0.69 guest s per host s**, display updates **6.8 -> 20.8 per host s** (30 per guest s, one per clip frame). Polling with `screendump` costs more than it shows (about 140 ms of PNG encode with the BQL held each), so the bench counts the `capture: resized` log lines instead. Not yet real time: what is left is not the resize but the host load and the other hook work (ring-buffer fill, checksums); to measure on an idle host. The `kp-framesrc` side was not changed (it already scales each ring buffer to its size; the 2000x800 frame is the firmware's own resizer input).
- Reset: the live-view and JPEG stubs reset with the machine (`qemu_register_reset`: timers, recipes, filled-frame cache, pending interrupts); kp-framesrc and the capture stub keep nothing that must start over (the frame source keeps the selected source; the resize cache is keyed by content). `tests/test_qemu_wake_liveview.py`: auto power off, key wake-up, live view, frames change.
- **PPU pool leak, the `LiveViewSvc` abort at 0x403D907C (2026-11-28, fixed).** The KPHB-caught data abort (dfar 0, lr 0x4073D6F8) in Studio `--emu` LV sessions was an emulator artefact. `FUN_403d9040` (PDSP register write over the PPU SPI queue, called async with 0x101 by `PDSPTuningService::UpdateParameter` and `FUN_409898bc`, about twice per LV half press) takes two 0x8aa buffers from MemoryPool pool 1 (`PPU`, 128 KB at 0x44ca0000; `MemoryPool::Alloc_2` -> `pget_mpl`, no wait) and does not check them: when the pool is empty Alloc_2 returns 0 and `strb r1, [r4]` at 0x403D907C faults; lr is left from Alloc_2's own `bl pget_mpl`. On the KP the SPI DMA handler `FUN_40706bd0` calls the slot listener's vfunc 2 with event 0x1200001 (`FUN_403d801c` for the PDSP driver; the other PPU register drivers have the same callback), which frees the buffers of a type-4 slot, copies a read's rx data into the driver's register copy, sets the driver's flag for a sync request and notifies an observer. `kp-stub-ppu.c` skipped that callback and only set the flag, so each write leaked 4.4 KB (gdb probe: 13 writes, 0 frees in 6 half presses; the pool had ~105 KB free in LV, so ~25 half presses or shots end in the fault). Fix: the stub now jumps to the listener's callback (returning to the epilogue as before), with a read's length set to 0 so the register copy keeps its value (no PPU behind it). `tests/test_qemu_ppu_pool.py` walks the pool's uITRON free list (as `ref_mpl` 0x4043e9e4): 104780 -> 69260 bytes over 4 half presses before, 109220 -> 109220 after. The firmware path itself can fault on a real KP only if its PPU pool ran out, which needs a DMA that never completes; nothing points to that. The Python emulator's `emu/soc/stubs/ppu.py` still has the old shortcut.
- Open: webcam source was not tried (no camera attached here; the framesrc code path for `/dev/videoN` is the one `test_qemu_framesrc.py` covers); the QEMU runs leave no stub for `soc view`'s `speed` field.
- **Sensor VSYNC rate** (2026-11-30): `kp-stub-liveview.c` no longer ticks at a fixed 30 Hz. It hooks the SG setters (`SynchronousSignalDriver`'s PPU PWM register driver: HD - 1 via 0x409FC370 at +0x64, VD - 1 via 0x409FC3A0 at +0x6A) and ticks every (HD x VD) / 72.115 MHz. The clock comes from the firmware's own VD time (`FUN_409fa06c`: line = entry[5] / 49.09 MHz; sync 0xA: 516 / 49.09 MHz x 1586 lines = 16.67 ms, the same as 758 x 1586 SG clocks at 72.115 MHz). [QEMU] boot 85.5 ms (sync 0..4), still LV 16.67 ms = 59.99 Hz (mode 6, sync 0xA), movie standby 33.36 ms = 29.97 Hz; the MJPEG redirect to sync 0xF gives 100 Hz. [KP] 59.97 fps in still LV (MJPEG preset 5), 99.5 fps at 540 x 1334 (svr=0). QOM `/machine/kp-liveview.vsync-ns`. Not modelled: SVR >= 1 (the KP's sensor then skips VDs; QEMU's LV AE keeps svr=0). Cost: twice the guest frame work per second in still LV; in MTTCG under host load (load average 4-7) `test_qemu_liveview` saw 1-4 `Frame Drop by Process` per run (30 Hz: 0-2), none with icount; `test_qemu_wake_liveview` failed 2/2 (30 Hz 1/2). The MJPEG 100 Hz preset now runs the SG's 100 Hz in QEMU too, and the display phase lock (`FUN_409fa2b4`) now toggles VD by 2 lines as on the KP (diag `vd=1336`; KP 890 for 888).
- **Smooth browser viewer** (no `screendump` per frame): `kp-disp` composes the LCD at each LCD vsync when `-global kp-disp.shm=PATH` is set and copies it into that file (32-byte header "KPFB", w, h, stride, u64 sequence, odd while writing; BGRA pixels) only if it differs from the last copy. `qemu view` reads the file in a thread, feeds a persistent `ffmpeg` (rawvideo -> mjpeg `-q:v 3`, `-threads 1` or frame threads hold the last frame back) and the page shows `/stream.mjpg` (multipart/x-mixed-replace, one part per changed frame, nothing while still). `/frame.png` is a `screendump` on request (tests). Keys never waited on the screendump any more; the page sends keydown/keyup only (no browser repeat), a held key stays down (checked in `test_qemu_viewer_kp.py`). `qemu run --window` and `qemu view --window` use QEMU's GTK window (`-display gtk,zoom-to-fit=on`). Idle cost: about 4 % of a core (compose + compare at 60 Hz). Bench: `tools/qemu/bench_view.py doom|live`. Before (screendump at 10 Hz, page polling `/state` at 4 Hz): Doom E1M1 with Up held **3.7 frames/s** at the client, guest 1.00 s per host s; live view (1280x720 30 fps lavfi clip) **3.4 frames/s**, **0.36 guest s per host s**. After: Doom **20.1 frames/s**, guest 1.00; live view **23.2 frames/s**, **0.72 guest s per host s** (the clip's 30 fps is limited by the capture stub, not the viewer). Shortcut: the picture is composed every vsync even when the guest did not touch it (no dirty tracking of guest RAM); the shared file is sized for up to 1280x800.

### Q5: recovery path

- [x] Port the Denali NAND model and `romboot.py` (`boot=nand`): `kp-nandc.c`, `kp-romboot.c`, `kp-relc.c`, `kp-nand.h`; tested by `tests/test_qemu_nand.py`; `kp.c` wiring done (`-machine kp,boot-nand=on`)
- [x] Boot from the SD Writer's NAND image: `tests/test_qemu_bootnand.py` (the Python SD Writer run writes the NAND, `-machine kp,boot-nand=on -global kp-nandc.file=...` reaches "New Mode Id 1" and draws the status screen, 23 s)
- [x] Run the SD Writer scenarios on QEMU: `tests/test_qemu_sdwriter.py` (runs `test_soc_sdwriter.py` with `KP_BACKEND=qemu`), `test_qemu_sdwriter_entry.py`, `test_qemu_rx113_boot.py` (see Result of Q5)

Acceptance: the stage 1 to 3 recovery tests pass on QEMU.

Result of Q5:

- The SD Writer runs from main.bin +0 with `-global kp-gpio.boot-pins=0` (or `held-pins=7`), the card on the generic SDHCI (`--sdcard DIR` builds the FAT32 image), the NAND model `-global kp-nandc.file=F -global kp-nandc.blocks=256` (`kp-nandc.bad=1,3`). Two things were missing for the card: (1) the SD Writer's driver wants an SDHC card (OCR CCS), so `card_args` now makes the image a sparse 4 GiB file (QEMU sets CCS above 2 GiB); (2) its driver sends ACMD41 twice, and QEMU's card rejects CMD55 and ACMD41 in the ready state: `qemu/patches/sd-repeat-acmd41.patch` allows both (a real card accepts them). Then the card reads, the NAND is written and "complete!" comes after about 6 s.
- `tests/test_qemu_sdwriter.py`: the five scenarios of `test_soc_sdwriter.py` ((a) no card, (b) complete and NAND layout, (c) boot from that NAND, (d) damaged DATA.BIN, (e) bad blocks) through `tests/backend.py` (`sdwriter()`, `boot_nand()`); 67 s. The same file on the Python backend is unchanged in meaning (it now goes through the same helpers).
- `tests/test_qemu_sdwriter_entry.py`: 16 board versions x 8 pin combinations (new kp-gpio properties `board-ver` and `held-pins`, the latter also settable at run time as `/machine` property `kp-gpio-held-pins`), 18 entries, and the CC switch block bits; 37 s (4 QEMUs in parallel). The P9.2 LED blinks are not counted (Python test only).
- `tests/test_qemu_rx113_boot.py`: dead DC (the SD Writer never calls HandShake): the four log lines, "HS error, SD BOOT mode." at 12075 ms guest, no further lines 8 s later; normal boot silent; 23 s.

### Q6: switch over

- [x] Make every `tests/test_soc_*.py` run against a backend chosen by an option (python or qemu) (superseded: the Python emulator was retired, decision #38; `tests/backend.py` is QEMU-only). Started: `tests/backend.py` (`KP_BACKEND`, default python; `session(lens, dial, sfd)` with `run(ms|until)`, `dial`, `sfd`, `turn`, `press`, `frame`, `log`); on both backends: `test_soc_lens_dials.py` (boot log, e-dials, mode dial, sfd, 3rd dial), `test_soc_status.py` (boot log, status screen). The viewer tests stay per backend (`test_soc_viewer.py`, `test_qemu_viewer_kp.py`); capture, playback and live view are the other agent's; the rest not converted
- [x] Make QEMU the default for `soc run` and `soc view`; keep the Python emulator for reference diffs (superseded: `soc run`/`soc view` were retired, decision #38; `qemu run`/`qemu view` remain, the boot and status references are frozen in `tests/data/` and `test_qemu_status.py`)
- [x] Update `docs/soc.md`, `docs/scenarios.md` and the handoff (marked historical, decision #38)

### Q7: AF.S model and timing profile

Design and results: `docs/af-loop-model.md` (section 7 has the constants, the profile table and the 112 ms finding).

- [x] Event-count mode for reload timer 2 in `kp-timer32.c` (CSL 3: `kp_timer32_count()` decrements TMR, underflow raises GIC 130; reset handler for all timers)
- [x] Motor and lens: `kp-stub-afmotor.c` (taps on the PWM calls, pulses at duty x `R_max`, EXIU 16, timer 2; QOM `/machine/kp-af` `target`, `pos`, `rmax`, `trace`)
- [x] Sensor line data: `kp-stub-afsensor.c` writes the scene into A and B at `FUN_4007aab8` and `AfPredictor::MeasureDefocus`; calibrated with `shift-force` (shift unit 256 per sample, 115 defocus units per sample, `shift-gain` 0.006 sample per pulse)
- [x] Half press on `lens=kaf` reaches focus OK (decision code 0xc of `FUN_400582e4`), for targets 0, +100, +400, +800, +1500, +3000 and -800 pulses
- [x] Timing log (`kp-stub-aflog.c`, `log` 1) and the profile table, run under `-icount`
- [x] Find the 112 ms gap: a start-up effect, not a half-press wait (see the model doc)
- [x] Reset the AF stubs and timers with the machine (power-off and wake): `tests/test_qemu_af_wake.py`
- [x] `tests/test_qemu_af.py`: two targets, focus OK, final position within 60 pulses, timings printed
- [ ] Vary the speed parameters of section 5.1 at run time and compare the table
- [ ] Check the AF frame and the beep on focus OK
- [x] LCD dark on a half press: the firmware blanks it itself (FDOEN), Python does too; tests/test_qemu_af.py checks it (docs/af-loop-model.md 8)
- [ ] End stops, acceleration and brake pulses in the lens model; the real `R_max`

### Q8: viewfinder metering (AE sensor) (2026-11-27, scene EV knob 2026-11-28)

Problem: with `lens=kaf` in P the status screen never shows shutter and aperture, not even after a half press; live view shows them (`1/100 F2.8 ISO AUTO`). No model was written yet; this is what was found, so the next step can start from it.

What QEMU does today: `kp-stub-capture.c` clears `AeSensorControl`+0xc ("valid AE sensor") in `AeSensorControl::Initialize` (0x40936760, tap 0x40936778), as the firmware itself does on board version 0. With valid = 0 `CommandToAeSensor` (0x40936b04) answers each command at once through its listener and never touches the sensor. In the traces below `AeSensorControl` did not run at all after boot.

The viewfinder chain in the firmware (all DC, read in the pseudo-C, not run):
- `AeSensorService` (object from `AeSensorServiceFactory`, `ASS::fn_4066c3e8` is its state step) owns the RGB sensor: front-end driver (AFE, 10 phase registers, `AeSensorAfePhaseAdjustMode`), `m_pcPortAfeVd` / `m_pcExtIntPortAfeVd` (the sensor's VD interrupt), `m_pcPortPpuInt0`, a PRO pass with PR4/PR5 DMA (`IRQ_PRO_PR4_DMA_ERR`), wave detect (`AeSensorWaveDetectService`, the hardware statistics block), `AeSensorPPUControlService`. Errors it can log: `ASS: VSYNC ERROR`, `ASS: START METERING ERROR`.
- `AeSensorPipeService` message handler `FUN_409dd4e8`: message 0x80000003 runs `FUN_409dd218`, which calls the photometry `FUN_409d62cc` and waits on its flag bit 4.
- `FUN_409d62cc` runs `AeSensorExposureAlgorithm::PhotometryModeCalcAverage256` (0x409d3058) on the wave-detect data, works out the brightness (`FUN_409d45d8`, `FUN_409d4558`) and sets the AE context's +0x4a.
- `AeSensorTransferService::vfunc_5` (0x409c1824) puts the result into `ExposureInformationService` (registry +0x60) or `BvdInformationService` (+0x2c) and tells `CameraInstructionService` (`FUN_406cfd20`, `FUN_406cfc30`).
- The AE program runs on the DC all the time, sensor or not: `FUN_409132c0` (calc object 0x42fddf60 in QEMU) -> `FUN_4090f494` (program diagram) -> `FUN_409108f0`, which writes `AeInformationService` (registry +0x14; ids 2/3/4 = Tv/Av/Sv, id 0x16 = calc object +0x4a). Id table at 0x40aa4d48 (8 bytes per id: data offset, mask, shift); getter `FUN_4071cfa8`, setter `FUN_4071d0b4`, commit `FUN_4071cd68`.

Measured in QEMU (memory dumps with `pmemsave`, exec and `in_asm` logs with `-dfilter`):
- Idle and after a half press the AE data is the same: Tv 124 (1/125), Av 92 (F2.8), Sv 32 (ISO 100), that is Bv 5, a default; the half press runs no AE code that idle does not.
- In live view: Tv 121, Sv 48; and ids 0x16, 0x1e, 0x23, 0x2b, 0x2f, 0x31 become 1.
- `ExposureInformationService` and `BvdInformationService` stay all zero, in live view too (live view meters by another path).
- Forcing calc +0x4a = 1, or forcing all six flags above into every `AeInformationService` commit, does not change the status screen at all (same PNG). So the status screen does not hide Tv/Av on these AE flags; the gate is somewhere else.

The status screen's Tv/Av gate (static read of the pseudo-C, 2026-11-28, not run):
- `StatusDisplayMode` (0x405b9000..0x405c1000). `FUN_405be58c` is the full refresh; `FUN_405bd80c` draws the Tv box and `FUN_405bd454` the Av box (`F%d.%d`). Both pick a display kind: 3 = no aperture info, 2 = a dial-locked value, 1 = the dial changes this value (`CaptureAssociatedDataHelper::IsEnableDialControl`, which is 0 for programs 0..2, so for P), 0 = otherwise. The box is visible when the kind is not 0, else when `this+0x60` is 1. So Tv/Av/M always show their boxes and P shows them only on `+0x60`.
- `+0x60` is set by `FUN_405bff2c` (the status screen's change check, from the timer step `FUN_405c0ce0`; it returns 1 on a change and the screen is redrawn): `+0x60 = AE id 0x24 && AE id 0x23 && helper+0x3c3 && StateInformationService id 4 == 1` (`FUN_4070c8b4`, `FUN_4070c8fc`, `FUN_4070c99c`, `FUN_4070c868`).
- AE ids 0x23 and 0x24 are bits 0x10 and 0x20 of AE data byte 0x23 (id table 0x40aa4d48). The Q8 test above forced 0x23 but not 0x24, and not the two other terms.
- `StateInformationService` id 4 (registry +0x08, byte 0 bit 7) is the power hold (metering timer): `FUN_404e8418` asks the sub CPU for it and logs `power hold %s timeout`. It is written on the CC side and copied to the DC by `CoreCommunicationService` (`FUN_404ee7f4` case 1 tells its listeners, message 0xa0200).
- helper+0x3c3 (`CaptureAssociatedDataHelper`, static at 0x4104e324, so the byte is 0x4104e6e7) is "photometry done in this power hold". Only the photometry `FUN_409d62cc` sets it (the call at 0x409d678c: when it sets the AE context +0x4a to 1 and power hold is 1). `FUN_4065841c` (when power hold goes to 0), `FUN_4049e18c` and `GuiApplicationBase::Operate` clear it.
- AE id 0x23 is set by `FUN_409108f0` (the AE program write-out) when helper+0x3c3, calc+0x58 or calc+0x50 is set. `FUN_4065841c` and `Operate` clear it.
- AE id 0x24 is set only by `FUN_404e7db0`, from the listener `FUN_404e7e20` on message 0xa0200, when the first 2 bytes of the state data change, for example at power hold on. No code was found that clears it.
- So in QEMU the missing term is the photometry: the AE sensor path never runs, so `FUN_409d62cc` never sets helper+0x3c3, and 0x23 follows from it. Power hold and 0x24 should come from the half press and still need a check.

Smallest stub (proposal, `shortcut:`): in `kp-stub-capture.c`, `kp_hook(0x409108f0, KP_DC, ...)` (entry of the AE write-out, which runs all the time): when power hold is 1, write 1 to 0x4104e6e7. That is what `FUN_409d62cc` does with a valid result. `FUN_409108f0` then sets AE 0x23 in the same commit, and the firmware still clears both at power hold off. Upgrade to the real AE sensor (next item) when Bv must follow the scene. If 0x24 is 0 after the half press, set bit 0x20 too.

RAM a test can check (registry 0x41049D84; QEMU pointers in `docs/usb-live.md`):
- power hold: StateInformationService = [registry+0x08], buffers [+0x04]/[+0x08], index +0x0c (bit 15 = write on, read the other buffer); data byte 0 bit 7.
- photometry done: byte 0x4104e6e7.
- AE gate bits: AeInformationService = [registry+0x14] (0x4305B460 in QEMU), buffers +0x0c/+0x10, index +0x14; byte buffer+4+0x23, bits 0x30.
- Expect after a half press in P: all three set, and the status screen PNG with `1/125` and `F2.8` (the AE defaults) in the Tv/Av boxes; after power hold off all three are back to 0 and the boxes are hidden.

Next steps:
- [x] Find the status screen's gate for the Tv/Av boxes (GUI class `0x405b06d8`; `FUN_405bff2c` reads AE id 0x23/0x24, `+0x3c3` of the capture helper and `StateInformationService` id 4: a lead, not checked)
- [x] Checked in QEMU and added the photometry-done `shortcut:` hook (`photometry_done` at 0x409108f0 in `kp-stub-capture.c`, `tests/test_qemu_ae.py`). Before: power hold 1 (it is on from the boot, so also at idle), 0x4104e6e7 = 0, AE 0x24 set (byte 0x23 = 0x20), 0x23 clear, Tv/Av boxes empty in P. After: 1, 1, byte 0x23 = 0x30, boxes show `1/125` and `F2.8`; at the power hold timeout the firmware clears photometry done and 0x23 (0x24 stays), the boxes go and come back with the next half press. Bit 0x20 needed no forcing. Needs `lens=kaf`: without a lens P shows as Av with `F--`.
- [x] Scene EV knob: QOM `/machine scene-ev` (int, EV at ISO 100, default 10 = Bv 5 = today's 1/125 F2.8), a `shortcut:` hook that hands the AE program the photometry's Bv (below); `tests/test_qemu_ae.py` checks EV 15 vs EV 5. Python twin `--set scene_ev=EV` (`emu/soc/stubs/capture.py`).
- [ ] Model the AE sensor itself (valid = 1, AFE VD and PPU interrupts, PRO DMA done, wave-detect data from the scene) when the metering pattern or the light's colour matters

How the viewfinder Bv reaches the AE program (read in the pseudo-C, checked in QEMU 2026-11-28):
- The photometry's result is AE id 0x2b (data byte 0x2a): Bv in 1/32 EV + 0x140 (Bv 0 = 0x140, Bv 5 = 0x1e0; 0 = none). `FUN_409d71a4` writes it from the photometry object's +0x18c, the same `(x >> 3) + 0x140` that `FUN_409d62cc` computes.
- `FUN_40911f48` (AE program inputs, in `FUN_4091323c`) copies AE id 0x2b into calc+0x5a when calc+0x49 is set; calc+0x49 is `FUN_40936f24(AeSensorControl)`, which is 1 when the sensor is not valid (QEMU's case), else the sensor's ready flag.
- `FUN_4090f3f8` makes program+0x7a = adjust block 0 (0x41363800)+8 + (calc+0x58 == 1 ? program+0x58 : calc+0x5a); `FUN_4090f2c8` puts it into the exposure object (calc+0x160)+0x6a, the program diagram's Bv input (live view instead uses program+0x5a when +0x84 is set). With 0 it keeps the 0x1e0 it was built with: the "AE defaults" above.
- Shortcut: `ae_bv` at 0x40912184 (just after the `bl` that reads id 0x2b in `FUN_40911f48`) sets r0 = 0x140 + 32 * (scene-ev - 5). Live view is not affected (it takes program+0x5a). Measured in P, ISO AUTO, `lens=kaf`: EV 15 -> Tv 128 Av 128 (`1/180 F14`), EV 10 -> 124/92 (`1/125 F2.8`, the old screen, so `test_qemu_status` still matches), EV 5 -> Tv 121 Sv 48 (`1/100 F2.8`, the program raises ISO rather than slow the shutter).

## Risks

- **Hook volume.** About 70 hook sites, many in the middle of functions, and many need device state. A TCG plugin alone cannot reach devices. The Q1 prototype decides.
- **MTTCG races.** The single-thread Python emulator ran CPU0 before CPU1 in each quantum and hid races; real parallel cores may show new boot orders. The single-thread mode stays for regression runs.
- **Stricter hardware models.** QEMU's GIC is stricter about levels, MMIO access sizes matter (USIO is read bytewise), and the PL310 dummy registers may differ.
- **Timing.** In real-time mode guest time follows the host clock, so a slow host stretches nothing but may drop frames; deterministic tests need icount or thread=single.
- **QEMU updates.** Our patches must be small so that moving to each new stable release stays cheap.

## Agents

At most 2 at once, on the cheaper models (decision #25). Sonnet for ports with a Python reference, Opus for the hook mechanism in Q1. Small integration edits in the main session. Commits with explicit file lists.
