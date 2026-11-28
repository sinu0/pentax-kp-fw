# Pentax KP firmware: handoff

Goals: better video, better AF, and features inspired by Sony bodies. Nothing is flashed to the camera without the owner's explicit approval.

Read next:
- `docs/kp-studio-plan.md`: **active roadmap** for KP Studio (Stage 0 -> Stage 6: `0x9F0A KPHB_FRAME` fast feed, Rust backend, unified Studio WebGL2 UI, visual mockups in `docs/mockups/`)
- `docs/usb-live.md`: live USB PTP implementation (`AGENT.KPHB` + `tools/kp_usb.py`)
- `docs/decisions.md`: the decisions log, open for review
- `docs/fw-format.md`: file format and the updater's own checks
- `docs/emu-plan.md`: level 1, the function emulator
- `docs/soc-plan.md`: level 2, the system emulator
- `docs/movie-qemu-plan.md`: plan for movie recording in QEMU
- `docs/ptp-vendor-ops.md`: Pentax PTP vendor operations
- `docs/temperature.md`: temperature status, overheat shutdown and its limits
- `docs/bitrate.md`, `docs/icons.md`, `docs/survey.md`, `docs/mmio.md`

## Resume here (updated 2026-11-25 evening: the QEMU emulator is the main tool)

**Emulator now (decision #27, `docs/qemu-plan.md`).** QEMU 11.1.3 with our board and devices in C (`qemu/`, built by `tools/qemu/build.sh` into `ext/qemu`). Real time on 2 cores (MTTCG), deterministic with `-icount`. Works: boot, status screen (pixel-identical to Python), keys and dials, auto power-off and wake, SD card, capture, playback, live view from a camera/video/picture source, SD Writer + NAND + boot from NAND, AF.S to focus OK (Q7, `docs/af-loop-model.md`). All 43 tests passed on 2026-11-25; on 2026-11-27 the full suite has 70 tests (47 on QEMU), see the Tests line below.
- Run: `./kp setup` once, then `./kp view` (http://127.0.0.1:8765/), `./kp app doom`, `./kp test`; `./kp help` and `README.md`. Underneath: `tools/kpemu.py qemu view|run`, `tests/backend.py` (`KP_BACKEND=qemu`) runs scenario tests on QEMU.
- Doom/homebrew: `./kp app doom` runs it zero-flash on the stock firmware (card from `tools/zeroflash_sd.py` in `ext/kp-app/doom/sd`, SCRIPT_EN_MODE forced on in RAM since QEMU has no CAMERA_MODE flash). **Zero-flash sideload works on the real KP (owner, 2026-11-26):** debug mode runs `C:\script\startup.ttl` and loads anything from the card without flashing; `./kp card SD_DIR --mode ...` makes the card.
- AF sweep done (`docs/af-loop-model.md` section 8, `tools/af_sweep.py`, QOM `poke` on `/machine/kp-af`): gains are small (2–14 %) because ~90 % of the drive already runs at full power; the ceiling is the motor. Proposed MODS.INI lines (to check on the camera first: I-cache on the CC, overshoot, clutch, repeatability): `patch32=0x4006E97C,0xE30051F4,0xE3005064` (level 1 off 500→100 µs, best), `patch32=0x4006E9B4,0xE30053E8,0xE30051F4` + `patch32=0x4006EA04,0xE30057D0,0xE30053E8` (levels 2/3), optional `patch32=0x4006E3F8,0xE3500010,0xE3500008` (slow down at 12 pulses).
- Playback zoom (rear dial in mode 190 -> 191) used to hang the DC: ResizePipeService's rectangle op (message 0x708003, `FUN_403b51c0`) calls `ResolutionConvertService::ConvertResolution` and waits for a resizer interrupt nobody raised. `kp-stub-capture.c` `zoom_convert` (hook on the call at 0x403b5428) scales the window itself; the unused wait at 0x403be020 is skipped. `tests/test_qemu_playback_zoom.py`. Not modelled: the navigator thumbnail in the corner stays grey/black; the Python emulator hangs the same way (not fixed). Test: zoom from the viewer with `/dial rd 1`.
- The LCD going dark on a half press is the firmware's own doing (`UiService::DoSwitch` sets FDOEN and clears OSD0/1 AREN after ~195 ms); Python does the same; QEMU matches it.
- Browser lag fixed (2026-11-25): Chrome paints a multipart part only when the next part's headers arrive, so a still picture showed up with the 1 s repeat (key to paint ~1100 ms). `/stream.mjpg` now sends the boundary and headers of the next part right after each JPEG: key to paint 83–149 ms. What is left is the firmware itself (key to new LCD frame 57–165 ms: the DC's switch scan every 85–130 ms; key to CC switch block 6–50 ms, what Doom polls); our path adds ~10 ms (run loop 10 ms sleep, ffmpeg ~5 ms).
- Next: Q6 switch-over (QEMU as default), AF calibration against the real camera (R_max), smoother Doom (~20 fps ceiling now).
- The Python/Unicorn emulator (`soc run`/`soc view`) stays as the reference.
- Tests (2026-11-27): `./kp test quick` (boot, launcher, agent, hostlink, patcher, mods: ~20 s) before a card goes to the camera; `./kp test qemu` runs the QEMU suite (51 tests); `./kp test` runs all 75 in ~12 min at -j 3 (76/76 at 08:06 on 2026-11-27; the suite needs about 1.5 GB free in `/tmp`, a tmpfs here: with less, tests fail with `Errno 28`). Tests that drive guest timing loops (shutter, staraf, lv_capture, lv_af, movie_start, af) run under icount, because MTTCG on a busy host starves the guest. Under -j 4, `test_qemu_liveview` (frame drops), `test_qemu_astro3` (calibration over 15 s) and `test_qemu_sdwriter_entry` can still fail from load alone: rerun them with `-j 1` before looking for a bug; the table is in `ext/test-report.txt`. `tests/test_qemu_mods.py` boots every MODS.INI key on and off; screen checks cover the DebugMode label, the LV histogram box and the launcher menu. Known emulator issues: RX113 buttons lose about 1 press in 100 after the IPCU ack wait (`press_until`); the Log-task Data Abort was a firmware log-ring race, worked around in `kp.c` (`cc-log-stall`).

**State.** Branch `emu-level1`, all finished work committed. Level 2 runs the camera on 2 cores to the status screen, the menu and keys work, and `soc view` gives a live browser view. Ghidra pseudo-C for 51k functions is in `unpacked/decomp/` (regenerate: `docs/code-map.md`).

**Owner's priority:** emulation and understanding the firmware first. No new mods until the owner says so (decision #23).

**Done on 2026-11-25 by a Gemini agent (level-2 roadmap 1–6), reviewed afterwards; all tests pass:**
1. **M6 fake photo capture** (`emu/soc/stubs/capture.py`, `mech.py`, `jpeg.py`, `dma.py`; `tests/test_soc_capture.py`): shutter press develops a host picture (`--set photo=PATH`, default `logo:`, PEF/DNG/PNG/JPEG) into a valid 6016×4000 Exif+APP7 JPEG on the emulated SD card and enters instant review (mode 4).
2. **Live view with image source** (`emu/soc/stubs/liveview.py`; `tests/test_soc_liveview.py`): drives Sensor VSYNC (IRQ 65) + ColorProcess (IRQ 81) + AE-ready flag so `+live` streams 4:2:0 frames (`--set liveview=PATH`) into live view (mode 2 `ShootingGuideMode`, then 3 `LiveViewMode`; see `docs/gui-modes.md`) and exits cleanly; real-LV zebra verified (`YWTH=0xfeff` stock vs `0xebff` with `mods/zebra.py`).
3. **K-mount lens model** (`emu/soc/devices/cc_keys.py`; `tests/test_soc_lens_dials.py`): `--set lens=none|ka|kaf` (port-chip port 25 + pentax built-in f/1.4 KAF test ROM from CC `0x400bb85c`); `kaf` boots straight to mode 1 showing `P` (and `F8.0` / `F1.4` etc. in Av/M/TAv/B) with no focal-length prompt. The CC answers a dial turn about 300 ms later, with or without a lens.
4. **Runtime dial rotation** (`emu/soc/devices/cc_keys.py`, `emu/soc/keys.py`, `emu/soc/viewer.py`; `tests/test_soc_lens_dials.py`, `tests/test_soc_viewer.py`): all 13 KP mode-dial codes mapped (`P, Sv, Tv, Av, TAv, M, B, AUTO, U1..U5`), plus front/rear e-dials (`fd`/`rd`), 3rd setting dial (`sd`), and smart function dial (`sfd`) at run time in scripts and `soc view` (`POST /dial`). Without a lens on A (`lens=none`) the firmware shows Av for P/Sv/Tv/TAv/AUTO, as the camera does with the aperture ring off A; code 2 is USER 1 (the old `movie` alias was wrong and is gone). The test checks the mode dial, sfd and the 3rd dial on the screen. While the mode guide is shown after a mode-dial turn, the firmware ignores the smart function dial.
5. **Playback of captured JPEG** (`emu/soc/stubs/jpeg.py`, `emu/soc/stubs/dma.py`, `emu/soc/stubs/capture.py`; `tests/test_soc_playback.py`, `docs/scenarios.md`): fixed uniform codec/resizer sampling codes (`1`=4:2:2, `2`=4:2:0) and added `FrameOperationPipeService::FillRectIip` (`0x403b1b00`); `disp` enters mode 190 and renders the captured photo cleanly.
6. **`E000` status-bar warning traced** (`docs/soc.md`): `FUN_405f0994` (`0x405f0994`) checks `E:\Adjust.bin` (`0xa55a5aa5` magic) and `E:\WLan.bin` (`WirelessLanAdjustInformation+4 != 0`); both files in `unpacked/res/E/` are blank `0xffffffff` factory templates.

**Next priorities: a recovery path first (decision #24).** Nothing is flashed until one is verified. The full staged plan with acceptance tests and risks is `docs/recovery-plan.md`; start there (stage 1 formats and stage 3 can run in parallel).
**Safety (stage 1, `docs/sdwriter.md`):** one SD Writer error does not stop the flow. With a card that holds `NAND.PAR` + `DATA.BIN`, a bad `SDRAM.PAR` still led to the full NAND write including block 0 (emulator harness). `DATA.BIN` has no header or checksum. Never let the owner enter the SD Writer with such a card. A no-card run hangs after `ShutDown` and never reaches the writer.

**Stage 1 formats: done** (`docs/sdwriter.md`). Both the SD Writer and the user updater write from physical block 1; NAND block 0 holds a `FUJITSU!` header with both PAR files (page 0) and two block tables (pages 1, 2). The boot ROM most likely reads block 0 itself; the PAR contents exist only on the camera (stage 4 dump). ShutDown = bit 3 of 0xd0004000 (power off).

**No-card safety is in the code, not only in our model:** `FUN_40006adc` starts the tick timer once (`FUN_40001888(0x1a6)`, control 0x81b); `FUN_400018fc` in ShutDown reuses the same timer as a one-shot and then writes 0 to its control. After the first error with no card, the retry `FUN_40002d84(0)` waits on the frozen tick, so it can never reach the reads or `FUN_400012c8`.

**Stage 2: done except the owner's check** (`docs/mmio.md` Board version, `docs/recovery-plan.md` Stage 2 results, `tests/test_soc_sdwriter_entry.py`). P0.5 = shutter full press, PD.1 = AF/AE-L, P9.1 = card door switch (board versions > 1), P9.2 = green card-access LED (two blinks before the SD Writer). Production board most likely version 0xF (straps with pull-ups, no resistors; inference only). Owner's check, when they choose to: no card, hold shutter + AF/AE-L while switching on, once with the card door open and once closed; report the LED. Exit by removing the battery.

**Stage 1: done** (`docs/sdwriter.md`, `tests/test_soc_sdwriter.py`). `--sdcard` gives a real SDHC card, `--nand FILE` a raw NAND, `pfw.py sdwriter` builds the three files (PAR values and sram code are placeholders), `--set boot=nand` boots from NAND like our model of the ROM. The SD Writer writes a damaged `DATA.BIN` and says `complete!`; only a host-side check can catch it.

**Card files (2026-11-25, small Sonnet tasks after Opus was stopped):** `SYSPARAM.TXT` sets about 60 debug/factory keys in RAM at capture setup; `Debug.txt`, `FTest*.txt` and `SDPTBL.bin` are debug-shell or self-test paths with no callers; `NANDFS.IMG` is written by `DebugService::SaveNandFsImage` (0x405ecd94) from the `SAVE_NANDFS` token of a mode-set text file `C:\%08ld.%03ld` read by `ModeSetOperation::AnalyzeModeSetFile`: a raw NAND sector dump to the card, no NAND write seen. If that path is reachable on a stock camera, it could replace the stage 4 dump mod for the NAND part.

**Done outside this project's Claude sessions (owner, 2026-11-25):** recovery-plan stages 4 (dump mod) and 6 (homebrew loader + Doom), and the service/debug-mode and card-trigger topics, are worked on with another tool. Claude sessions here do not start them; they work on the emulator (QEMU, `docs/qemu-plan.md`), tests and docs.

**Next (2026-11-25):** stage 4 (dump mod) needs the stage 1+2 go/no-go items and the owner's button check. Real PAR values: compare Samsung M7MU `sdram_param`/`nand_param` and stubby's "[M7M]" generator (`docs/milbeaut-related.md`). Opus safeguards stopped the card-file tracing agent in this phase, as Fable's did before; expect the same for the dump mod and plan around it with the owner.

1. **SD Writer** (`main.bin` +0, entered by `main` when P0.5 shutter full press, PD.1 AF/AE-L and, on board versions > 1, P9.1 read low; `--set boot_pins=0` boots it). Strings: `NANDFlashWriterMain`, "writing code... remain", "write sdram code and make lut", files `SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`. Decode the three file formats and what it writes where in NAND; run it in the emulator with an SD card; build those files from the official update.
2. **P9.1:** what drives it on a production board (button, test pad?) and the production board version (open task: read the straps on the real KP).
3. **RX113 boot handshake: done, hypothesis rejected** (`docs/rx113-boot.md`). The RX113 drives no boot strap and does not retry; after a failed handshake it keeps the DSP powered until RX P1.0 toggles, then resets itself. A ROM SD start would have to come from the SoC mode pins (`[0xd0000000]&7`, bit 2 a guess). Open: what RX P1.0 is, which of RX PB.6/PB.7 is the M-7M reset, the mode pins.
4. Then, with the owner's OK: a read-only dump mod as the first flash (bootloader / NAND start / boot ROM to the SD card).
5. **Own code, homebrew style, with Doom as the first app** (owner's request, after the recovery path; decision #26): a small loader patched into the firmware once loads apps from the SD card into RAM and starts them as tasks, with a small API for apps (OSD drawing, keys, files, time, memory); the binary is doomgeneric (draw into an OSD layer, keys from the CC switch block, WAD and files on the SD card, the 1 ms tick). Built and played in the emulator (`soc view`) first; it proves code injection, display, keys, files and timing for later features.
6. After that: emulator work resumes (AF motor pulses for AF.S, the 0x4c/0xA001 boot race, performance).

Space for code: the update file is a fixed 0x1201610 bytes; the main stream slot is 16 MB (file+0x200..0x1000200, NAND blocks 1..0xbe) and the compressed main uses about 6.2 MB, so about 9.8 MB of compressed room. Unknown: whether the boot loader limits the decoded size (main.bin decodes to 19.9 MB), the camera's RAM size, and which RAM is free at run time. Code loaded from the SD card needs only a few hundred bytes in the firmware.

No USB DFU or USB update exists in the firmware (no strings; `UdcDriver` is the normal USB device). The first-stage loader that puts `main.bin` into RAM is not in the update file and has not been seen.

**Review notes.** `emu/soc/kp_rear.jpg` (the `soc view` body photo) is Ricoh's product photo: it is kept out of git now, but commit 83a45d5 still holds it, so rewrite that commit before any public push. One feature per commit from now on.

**Agent budget:** at most 2 agents at once, on the cheaper models; Fable only for small, key pieces (decision #25). Small integration edits are done in the main session. Commit with explicit file lists, never `git commit -a`, because agents edit tracked files in parallel.

## Related projects (looked up 2026-11-25, not yet read in depth)

- **FujiMod** (fujimod.com, github.com/justjake/fujimod): Fujifilm bodies boot from the SD card through the boot ROM ("SD dual-boot"), entered by a button combination held at power-on, and recover bricked bodies that way (fujimod.com/recovery). The ROM reads the first 4 KiB of the card itself. They also asked for boot ROM dumps. Whether X-Processor 4 shares a boot ROM with the M-7M is unknown; their card layout and entry are the best model for the stage 3 question "can the SoC ROM start from the card".
- **qemu-expeed** (github.com/abaeyens/qemu-expeed, arnebaeyens.com/blog/2026/doom-on-nikon-z6ii/): a QEMU machine for the Nikon Z6 II's two EXPEED 6 SoCs (Milbeaut-based) and a Doom port that runs as a T-Kernel task, loaded over USB PTP. The same goal as stage 6. EXPEED 6 peripherals resemble GoPro GP1/GP2, whose Linux kernel patches are public.
- **Mainline Linux Milbeaut M10V (SC2000)**: drivers for USIO serial, timer, SDHCI, clocks; useful to check our register models.
- **Pentax community**: PHDK (K-30, loads user modules from the SD card; github.com/i-am-shodan/PentaxFirmwareTool), pfwtool (npm), the K-3 III / GR III threads on PentaxForums (SC2000, the same RELC compression), github.com/hhornbacher/gr3x-fw-hack. Older bodies had a debug menu enabled by a card file (`DEVELOP.MOD`).
- **Card files in KP fw 1.31 not yet traced**: `C:\SYSPARAM.TXT` (a "DEBUG INFO OFFERER" reads it), `C:\Debug.txt`, `C:\FTest*.txt`, `C:\NANDFS.IMG`, `C:\SDPTBL.bin`, `C:\REC1.dat`, plus "Development Menu1/2". A NAND image or debug menu reached from the card would be a read-only way to learn things from the real KP without flashing.

**Research result (`docs/milbeaut-related.md`):** a ROM SD start very probably exists on the M-7M family (sibling chips only, no KP proof). `hypoxic/stubby` is an open SD-boot kit for Milbeaut M8M/GP1/SC2000 using the same `SDRAM.PAR`/`NAND.PAR`/`DATA.BIN` text files; its generator is headed "[M7M] parameter file generator". On M8M the ROM enters SD flashing by a hardware switch and runs `SD.DAT` from a plain FAT card (no partition table). Samsung NX mini/NX3000 (Fujitsu M7MU) update files carry a 36-word `sdram_param` and a `nand_param`, a likely source of real values for our placeholder PAR files. The entry on the KP is most likely a mode pin or pad sampled at power-up (`[0xd0000000]&7`), so board photos of the KP's main board would help.

## Findings (fw 1.31, `fwdc232b.bin`, sha256 6c3cb030…734bb3)

**File format**
- The file is not encrypted. It is LZ-compressed (RELC); the header is described in `docs/fw-format.md`.
- The update file holds three regions:
  - `main.bin`: SD Writer + CC image (CPU1) + DC image (CPU0), loaded at 0x40000000;
  - `subcpu.bin`: the firmware of the Renesas RX113 MCU;
  - resources: A:\ files.
- The camera's updater checks:
  - the file size;
  - the project id 0x245;
  - the magic words;
  - the LE word sum of the whole file;
  - the sub-CPU image's own checks.
- The updater never reads header 0x38 and never decodes the main stream. Its validation routine, run in the emulator, accepts a rebuilt file with changed code.

**Platform**
- Milbeaut M-7M SoC, a dual Cortex-A9.
- RTOS: SOFTUNE REALOS (µITRON 4.0).
- The RTOS tick is the A9 watchdog on IRQ 30.

**Tools**
- `unpacked/symbols.txt`: 4668 function names (DC + CC), generated by `tools/kpsyms.py`.

**Video**
- 1080p30 ★★★ records at 21 / 23.3 Mbit/s (target / max).
- Clips end at the 4 GB limit or at 25 min.
- The patch addresses are in `docs/bitrate.md`. A ×1.5 patch is verified in the emulator.

**Icons**
- All 1239 icons decode and re-encode byte-identically. The palette has 12 themes.
- A rebuilt Icon.bin must fit the original buffer.

## Limits to keep in mind

- 4K is out of reach: no PRIME IV body has it, so it is most likely limited by the hardware.
- Phase AF: only the SAFOX 12 sensor is hardware. AF-C prediction and tracking are firmware in the CC image (CPU1); movie AF is contrast AF in the DC image (`docs/af.md`). Firmware can tune them, but cannot add AF points.
- Sony code cannot be ported. Only the ideas can be reimplemented.
- There is no known unbrick path. A broken main stream would pass the updater's checks and then fail at boot.

## Tasks
- [x] Merge fw-backport (K-3 III / K-1 II / KF backports) into emu-level1; full suite after the merge: 65 of 68 ok, launcher test fixed (it counted 9 mods), wake_liveview runs alone (frame drops under load)
- [x] Find why tests/test_soc_homebrew.py fails (Doom does not exit on ERASE in the Python soc emulator): a 150 ms tap fell between Doom's per-frame key polls; the test holds ERASE now; it already failed before the fw-backport merge (5d9fb6a)
- [ ] Try the backport mods and apps on the real KP one at a time (start with Custom Image looks and crop; AF, SR and astro last)
- [x] Patcher: truncate `C:\KPHB\PATCHER.LOG` on write (a shorter log keeps the tail of the previous one): deleted before the write, as other apps do; `ASTRO3.CSV` too
- [ ] KP: boot with the new `patcher.kphb` and check `C:\KPHB\PATCHER.LOG` ends with the `TOTAL` line (no tail of an older log)
- [x] Model the contrast-AF statistics (0x20042400 + 0x80i) and lens drive in QEMU, replacing the in-focus shortcut in `kp-stub-liveview.c` (`docs/af-loop-model.md` 4.1, `tests/test_qemu_lv_af.py`)
- [ ] Find why counting UDC ch 3 in the CC's phase-AF drives stops the CC from ending its drive (QEMU counts ch 3 only in DC drives)
- [ ] Check what `MicromotionFocus` from the viewfinder does on the camera (the DC drives without its interrupts; QEMU ignores it)
- [ ] Decode the AF unit's high-pass filter and noise table (`FUN_40917174`, `DAT_40917370`) to replace the guessed x 32 gain of the QEMU AF values

- [x] Download fw 1.31 and identify the container format
- [x] Write the unpacker `tools/pfw.py` with header self-checks
- [x] Confirm the load base 0x40000000 from `cmd_dc.txt`
- [x] Recover symbols (`tools/kpsyms.py`, 4275 names) instead of a Ghidra project
- [x] Build the level-1 function emulator (`tools/kpemu.py`: core, iTRON stubs, survey, bitrate, icon, bootprobe)
- [x] Find the bitrate tables behind `GetMaxBitRate`/`GetTargetBitRate`
- [x] Find the movie size/time limits (4 GB / 25 min) and the fps tables
- [x] Decode partition 0x7e0200 (RX113 sub-CPU) and the header sums
- [x] Write a matching LZ compressor and prove the round-trip
- [x] Check how the camera validates the file before flashing
- [x] Decode, re-encode and rebuild Icon.bin, with the palette
- [x] Build the mod pipeline `tools/kpmod.py` with the first mods (block-reusing packer)
- [x] Build the level-2 system emulator core (M1: reset to RTOS idle)
- [x] Level 2 M2: all init stages, NAND/file stubs, UART log, real CC core via IPCU
- [x] Level 2 M3: first GUI frame as PNG (`docs/img/l2-gui-first.png`, with 3 settings patches)
- [x] Level 2: SD card, JPEG decode and default settings so the normal status screen draws without patches
- [x] Level 2: finish RX113/SRIC/PPU/I2C stubs (no error lines, no busy loop)
- [x] Level 2: speed up 2-core runs (~2x; block hooks, timer spin yield, USIO FIFO)
- [ ] Level 2: further performance optimization for interactive `soc view` (after key implementations: CC spin loops, LCD PNG encode/polling overhead, quantum tuning)
- [ ] Level 2: find why the CC needs 947 ms to answer command 0x7100 (today's boots never send 0x7100; 0x7304 is answered in 390–430 ms)
- [x] Level 2: CC AF sensor (M100) start-up OK, no AF asserts (`emu/soc/stubs/afsensor.py`, timer32 TMR strictly moving; `docs/soc.md` "CC AF sensor")
- [ ] Level 2: CC inputs left (PPU comm, 0xD0004008 switch poll, accelerometer)
- [ ] Level 2: AF.S focus OK: AF motor encoder pulses (`AfMotor::OnInterrupt`; the CC spins in `AfMotor::SetStartPwmDrive`) and AF-sensor pixel data with a converging phase difference
- [ ] QEMU viewfinder metering: find the status screen's gate for the Tv/Av boxes in P (forcing the AE info flags changed nothing; `docs/qemu-plan.md` Q8)
- [ ] QEMU viewfinder metering: model the AE sensor (or a documented shortcut at the photometry, `FUN_409d62cc`), add a scene EV knob and `tests/test_qemu_ae.py` (Q8)
- [ ] Level 2: trace the no-lens boot race: CC→DC 0xA001 at 460 ms vs the DC's 200 ms wait on flag 0x4c (`CameraInstructionService::vfunc_4+0x6a0`); it moved frame 1 from ~700 to ~1060 ms (measured before the real-wait change; frame 1 is now at 1506 ms)
- [x] Add the AF-sensor pins (P17.2 SP, P5.4 TINT, P0.4 ADEND = EXIU ch 28) to `docs/mmio.md`
- [x] Level 2 M4: key injection changes the frame (`--keys`, `emu/soc/keys.py`; menu in docs/img/l2-m4-menu.png)
- [x] Trace the E000 camera warning shown in the status bar (`FUN_405f0994`: unadjusted `0xffffffff` `E:\Adjust.bin` / `E:\WLan.bin` templates vs `0xa55a5aa5` magic; see `docs/soc.md`)
- [x] Model e-dial / smart-function-dial / mode-dial rotation at run time (`cc_keys.py`, `keys.py`, `viewer.py`; `tests/test_soc_lens_dials.py`)
- [x] Model a lens (contacts on port-chip port 25) so the status screen shows P and an aperture (`--set lens=none|ka|kaf` in `cc_keys.py`)
- [ ] Give USIO a per-channel CSIO slave hook and turn the CC port chip into a real slave
- [x] Refresh docs/soc.md and docs/mmio.md after M4/M5
- [x] Level 2 M5: live viewer (`soc view`, http://127.0.0.1:8765/) with keyboard → camera buttons
- [x] Mode-dial changes at run time in keys.py/cc_keys.py (viewer dial selector, `POST /dial`)
- [x] Level 2 M6: fake photo — shutter/mirror/AF report OK, sensor read-out serves a host image, host JPEG encode, file lands on the emulated SD card (`emu/soc/stubs/capture.py`, `mech.py`, `jpeg.py`, `dma.py`; `tests/test_soc_capture.py`)
- [x] Map the contrast/movie AF parameters (`docs/af.md`; 3 patch proposals verified in the emulator)
- [x] Find the overheating stop for movie recording (`docs/temperature.md`: no movie-specific stop; status 4 or a hot card / Wi-Fi module shuts the camera down, cause 6)
- [x] Confirm the movie menu's quality list (setting 0x21b): no menu line or writer exists; default is 0 (3 stars), only reader is `FUN_4070b674`; see `docs/bitrate.md`
- [ ] Confirm on a real KP that the movie menu has no star-quality line (photo of menu or settings dump, array index 0x6d)
- [x] Read the board version from the real KP (`board=0xf`, confirmed via `KPHB_INFO` over live USB PTP, 2026-11-26)
- [x] Rate the Sony-style features by feasibility (`docs/features.md`)
- [x] Recover CC-image symbols (392 from CC asserts, 275 Af* functions)
- [x] Set up headless Ghidra (ext/, outside git) and export pseudo-C for all 51k functions to unpacked/decomp/ (`docs/code-map.md`)
- [x] Grow symbol coverage via vtables and log strings (5829 names)
- [ ] Spot-check `Class::vfunc_N` names in the emulator for a few classes
- [x] Add function-entry tracing to the L2 emulator (`--trace`, `tools/trace_diff.py`; `docs/scenarios.md`)
- [x] Name mode-74 menu class (ctor FUN_407bd08c) and the CreateMode id→class table (~260 cases) (`docs/gui-modes.md`; 74 has no name string: unnamed `MenuModeBase` page)
- [ ] Decode the control-panel item enum and menu line tables to name popups 32..73 and dialogs 92..189
- [x] Find how the service modes are reached (15 AE-sensor AFE adjust, 182 AfTestMode, 183 CapSysTestMode, 184, 185): 182..185 via hidden MENU tab 4 (Mode 91) when `DEBUG_MODE` is on; 15 has no caller (`docs/developers-mode.md`, Summary)
- [x] Put a JPEG in --sdcard and trace playback mode (mode 190 verified in `tests/test_soc_playback.py`, documented in `docs/scenarios.md`)
- [x] Map phase AF-C (viewfinder): chain, thresholds, hold times, 3 patch proposals (`docs/af.md`, `kpemu.py afc`)
- [ ] Write AF-C mods (motion threshold W+10, AF hold High 2000 ms) once a full AF-C loop can be checked
- [ ] Name the `Wobbling` states and thresholds
- [x] Check whether the highlight alarm (zebra), histogram and tracking run in movie mode (static: yes, each by its own movie setting 0x1c7 / 0x1c6 / 0x1bc; `docs/features.md`, "Movie standby and recording")
- [x] Find where temperature status 0..4 is computed (CC/RX113 side): on the DC, `FUN_4063057c` (`docs/temperature.md`); the CC only samples the thermistors
- [x] Find who produces temperature statuses 2 and 3 (`FUN_4063057c` makes only 0, 1, 4; `docs/temperature.md` open questions): nobody; `+0x889e` is the card level
- [x] Write mods: movie AF speed cap, movie AF wobble
- [x] Write a zebra-threshold mod (`mods/zebra.py`, 254 → 235; alarm modelled in the L2 renderer)
- [x] Re-check zebra in real live view once the sensor/live-view input works (verified: `emu/soc/stubs/liveview.py` drives VSYNC + ColorProcess + AE-ready; stock sets `YWTH=0xfeff`, `mods/zebra.py` sets `YWTH=0xebff` in LiveViewMode mode 3)
- [x] Trace LiveViewMode display states 5/6 (they are "live view not shown" states set by 0x40522a44 and switch the alarm off, but nothing in the REC path enters them; static only)
- [ ] Owner: decide whether to flash a first, minimal mod (e.g. ×1.5 bitrate) after reviewing `docs/mods.md` (after a recovery path, decision #24)
- [x] Decode the SD Writer file formats (`SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`) (`docs/sdwriter.md`)
- [x] Run the SD Writer in the emulator with a modelled SD card and raw NAND (stage 1 model; `tests/test_soc_sdwriter.py`)
- [x] Add a host-side hash check to `pfw.py sdwriter` (the SD Writer accepts a damaged `DATA.BIN`)
- [ ] Trace the card files (`SYSPARAM.TXT`, `NANDFS.IMG`, ...): the agent was stopped by Opus safeguards on 2026-11-25; owner decides how to continue
- [ ] Search other Milbeaut projects (FujiMod etc.) for the `FUJITSU!` NAND boot header
- [x] Find what drives P9.1 (third SD Writer condition) on a production board (card door switch)
- [x] Trace the RX113 boot handshake and its "SD BOOT mode" path (`docs/rx113-boot.md`: no SD-start strap, only a powered hold)
- [x] Write a read-only dump mod (bootloader / NAND start to SD); flash only with the owner's OK (zero-flash `startup.ttl`, real camera dump in local `camera-backup/DUMP/`)
- [x] Find free RAM at run time (allocator pools, unused regions) and the RAM size (`docs/stage4-stage6.md` free-RAM proof in QEMU; the real KP's L1 table maps 1 GB of DRAM, `docs/mmio.md`)
- [ ] Owner: decide whether to build movie recording in QEMU (`docs/movie-qemu-plan.md`: a `kp-h264` device at 0xD0010000 plus an x264 stream source; stages S0..S7, about 10–14 agent-days; the MOV muxer and file writes already run as firmware code); S0 and S1a done on 2026-11-27 (REC reaches BootH264Codec), the next step is the codec model
- [x] Movie in QEMU S0: find the REC key path and the codec IRQ, probe what the movie pipeline waits for (`docs/movie-qemu-plan.md`): REC = `swr` in movie mode, codec IRQ GIC 194/195; REC does not start yet (open items in the plan)
- [ ] QEMU: find which movie-standby blocks the emulator never frees, so LV after movie allocates over the KPHB slots 0x48000000..0x49C00000 and hangs (`docs/stage4-stage6.md`; the real KP is fine, 4 cycles checked)
- [ ] Reserve the KPHB slots in Pool 0 at boot (hardening: nothing keeps the firmware from handing them out under heavy pool use)
- [ ] Measure the lowest IMAGE-pool address during movie recording in QEMU (the free-RAM proof covers live view and stills only; KPHB app slots are 0x48000000..0x49C00000); REC start measured 2026-11-27: lowest 0x5B6E9800 (`docs/stage4-stage6.md`); remeasure once the encoder runs (S1 step 3)
- [x] Write an SD-card code loader mod (load a binary into RAM, start it as a task); test in the emulator (`mods/assets/kphb/loader.c`, zero-flash)
- [x] Live-view histogram overlay (`lvhist.kphb`, background app from the menu, OSD0 under the GUI; QEMU only)
- [x] Check the histogram on the KP: works in photo live view (owner, 2026-11-26); movie live view drew nothing (the GUI keeps its own OSD0 buffer there) -> now drawn into that buffer
- [ ] Owner: find what resets the camera / loses the shot after changing a setting in P-mode live view (bisect: histogram off, Mods off one by one, startup.ttl off = debug mode only)
- [ ] Add waveform, false colour, focus peaking to the overlay
- [x] Doom sound effects: `doom/kp_sound.c` mixes 8 channels into the AudioService PCM queue (QEMU: format accepted, 6 buffers queued, state 3 playing; no audio model, so not heard)
- [x] Doom sound on the KP was silent: one buffer played, then the DMA stopped (SOUND.LOG done=1). Fix: start with one buffer, queue the rest while playing, as `PlaybackMovService::_Play` does (driver "next" slot drv+0x84 is cleared by the start handler 0x406e5ab4); stall watchdog
- [x] Owner: listen to Doom on the KP: sound works (2026-11-26); SOUND.LOG: 16 restarts in 53 s (the play IRQ came before the next buffer was set)
- [ ] Check on the KP: Doom with 43 ms buffers and the DMA kick (0x4055f584) has no gaps (SOUND.LOG kicks/stalls)
- [ ] Doom music (MUS -> OPL) if wanted
- [ ] QEMU audio: hook 0x4055ee40 (source r1, bytes r2), play through a QEMU voice, raise the DMA-done IRQ (GIC 145?) so the queue drains (record side done at function level in `kp-stub-audio.c`: GIC 147 = HDMAC0 ch 4; playback id 0x91 is GIC 145 by the same rule)
- [ ] Owner earlier: "mods stopped working" after a Mods-tab save (the card's files boot fine on QEMU: patcher 22 ok) and no histogram in live view (it must be started from the menu after every power-on); recheck
- [x] Eye AF side choice: `eye_af_side=1|2` (stock already does eye AF in LV face detection; docs/features.md 6)
- [ ] Test eye AF on the KP: AF area = face detection in live view, `eye_af_side` 1 and 2, which physical eye is which
- [ ] Eye frame on the LCD and "always the eye" with a guard (code cave or app); eye AF in movie AF-C
- [ ] Focus bracketing / scripts tab in the launcher (`camctl_drivefocus`, `rlsdrv_rls` and other shell commands from `C:\script\*.TTL`)
- [ ] Owner: pick a launcher hotkey the stock GUI ignores (GREEN+INFO opens the control panel; candidates AF/AE-L, AF, AF-mode button)
- [ ] Check on the KP: menu Info tab no longer flickers, `[MENU] close (OSD1 taken back N times)`, Mods tab save + restart
- [ ] Owner: take one JPEG/PEF per lens on the KP (lens ROM is in MakerNote tag 0x207, `LensInfo5` from byte 20; checked on QEMU)
- [ ] KP: check the lens ROM offset on a real photo: copy one JPEG from the card, run `.venv/bin/python -I -c "from emu.soc.devices.cc_keys import photo_lens_rom; print(photo_lens_rom('IMGP0001.JPG').hex())"` and compare with `exiftool -LensInfo5 -b`; QEMU shots have the ROM at byte 16 of tag 0x207, not 20
- [x] Add `--lens file:PHOTO` (ROM from tag 0x207) to `cc_keys.py` and `kp-keys.c` (QOM `lens=kaf:HEX`); `tests/test_lens_file.py`; round trip kaf shot -> file: shot gives the same tag 0x207 ROM; the ROM is tag bytes 16..34 (`lens_arg`, `photo_lens_rom`)
- [ ] Serve KAF2/3 bytes 0x13..0x2d: no CC read of them found (`FUN_400bac2c` only clears this+0xf7..); find who reads them, then extend `KAF_ROM_READ` stub
- Warning: never press OK on Development Menu5 `LENS CPU FWUP` (flashes the lens CPU, no product check); DAT SD/CAMERA lines are empty in fw 1.31
- [ ] Use the real `NAND_B0.BIN` (62/64 pages, rc=-7) for the recovery plan: PAR values and the first-stage loader
- [x] Port doomgeneric (OSD layer output, CC switch block input, SD files, 1 ms tick) and play it in `soc view`
- [ ] Owner: decide whether to flash the Doom build after the recovery path is verified
- [x] Read FujiMod's SD-boot entry, card layout and recovery flow; compare with the M-7M (stage 3) (`docs/milbeaut-related.md`)
- [ ] Compare Samsung NX mini (M7MU) `sdram_param`/`nand_param` with our PAR layouts
- [ ] Read stubby's `SD.DAT` format and what the M8M ROM loads from the card
- [ ] Read qemu-expeed and the Z6 II Doom loader; reuse what fits stage 6 and the L2 emulator
- [x] Check our USIO/SDHCI/timer models against the mainline Linux Milbeaut M10V drivers (`docs/linux-m10v-compare.md`)
- [x] Check whether the KP firmware reads SD PRESENT_STATE bit 19 (Linux: write-protect is inverted on this controller; our model returns bit 19 = 1)
- [x] Run a card boot with the bus report and see if the firmware touches SD +0x100..+0x230 (F_SDH30 and bridge words) or +0x158; add rows if it does
- [ ] Model USIO SCR.TBIE (bit 2) in the TX irq and UPCL / FCR FCL2 clearing the RX FIFO count if a driver needs them (Python and QEMU)
- [ ] Map GIC ids for USIO channels 0..4 if the firmware uses interrupt-driven output there
- [x] Trace who reads `C:\SYSPARAM.TXT`, `Debug.txt`, `FTest*.txt`, `NANDFS.IMG`, `SDPTBL.bin` and what each does (`docs/sysparam.md`, `debug-txt.md`, `ftest-txt.md`, `sdptbl.md`, `nandfs-img.md`)
- [ ] Find how the mode-set file `C:\%08ld.%03ld` is read and the Developers menu entered (`SAVE_NANDFS` dumps NAND sectors to `C:\NANDFS.IMG`: a possible stock read-only dump path)
- [x] Find how the "Development Menu1/2" is reached: card files + door open, or `SW_DEBUG_MENU` + OK/Playback at power-on, then Playback x2, INFO, MENU (`docs/developers-mode.md`, Summary; Menu1 to Menu2 key not traced)
- [ ] Plan the QEMU + Rust level-2 emulator (decision #27) from a recon of qemu-expeed and QEMU's Rust device support
- [x] Feed the laptop webcam (`/dev/video0` via ffmpeg) into live view and capture
- [x] Fix docs/af-loop-model.md sections 2.3 and 5.1: table 0x40103a3a is the slow-down distance (100/200/300 pulses), not a brake time (section 8 is right)
- [ ] Drop `emu/soc/kp_rear.jpg` from history (commit 83a45d5) before any public push
- [x] Trace what the smart function dial and the 3rd dial change in the firmware, then check it in `tests/test_soc_lens_dials.py` (positions in `cc_keys.py`; the first 3rd-dial click was lost, fixed)

### Emulator as a test tool (plan 2026-11-26)

Goal: check a mod or app on QEMU before it goes on the card, with the camera's own data instead of guesses.
Reads from the camera go through zero-flash KPHB apps that only read RAM/registers and write `C:\KPHB\*.LOG`/`.BIN`.

- [ ] Owner: shoot the test set with stock functions (files go to `camera-backup/shots/`, never committed): per lens 1 JPEG+PEF (zooms at both ends, aperture wide and stopped down, near and far focus); a face in LV face AF (`eye_af_side` 1 and 2); a 10-20 s LV movie with a face, a bright window and fine detail, with sound; phone photos of the LCD with the histogram, the menu and the debug dot
- [ ] USB PTP read-only client: decode the Pentax vendor opcodes (`PtpPackageBuilder::CreatePtpOperations` 0x40a088ac) and use `GetAllCondition` (state + lens), `GetLiveViewFrameData` (LV frames for `kp-framesrc`), later `FocusControl`/`InitiatePentaxCapture` for scripted KP runs; never send FormatStore, DeleteObject, SendObject, SetDevicePropValue, PentaxShutdown, InvokeCameraTask or PtpGeneralCommand before they are decoded
- [x] Boot the emulators with the camera's own factory calibration from `camera-backup/` (`--adjust`, default in `qemu view`; the red E000 is gone; `docs/soc.md`)
- [ ] Compare AE and AWB of a QEMU shot and of live view with and without `--adjust` (code that reads the calibration)
- [ ] Add `B:\Mode.bin` and flash record 0x70 from `KBnnn.ADJ` to `--adjust` if a test needs them
- [x] `./kp usb` (stock PTP file transfer, opcode whitelist) and the test agent `agent.kphb` (launcher cards: polls `KPHB/AGENT.IN`, writes `AGENT.OUT`; keys through the firmware key emulation 0x40a57538, QEMU: emulated MENU opens mode 74)
- [x] Check on the KP over USB (2026-11-26): PTP ("PC DEBUG" in debug mode) works without root but shows only `DCIM/`, so the agent's files are out of reach there; gvfsd-gphoto2 grabs the camera (`gio mount -u gphoto2://...` frees it). MSC (Setup menu, USB connection = MSC) mounts the whole card; `udisksctl unmount` + `power-off` lets the camera go
- [x] Find why a cable on the running KP does nothing: USB runs as the ExtComApp application, started only at power-on (StartupMode USB, GuiApp off); AUTO_TEST_MODE gives "PC DEBUG"
- [x] Agent `usbstart` (menu: Apps -> USB connect): ExtComApp's PTP session loop 0x40559fb4 on the agent's own task, GuiApp keeps running (QEMU ok up to mwusb_initialize)
- [x] Check on the KP: USB connect starts USB on the running camera and the camera keeps working (2026-11-26; came up as MSC with orders 0x18 and 0x17, so the class is +0x92)
- [x] Solved MSC-vs-PTP root cause & implemented full USB PTP control (`docs/usb-live.md`): `ExtComApp` order `0x19` (`BuildSubOrderPrinter`) sets `+0x93 = 2` (PTP), allocates the 16 MB `PtpExtendBuffer`, sets `UsbDeviceService+0x44 = 2` -> `UsbDeviceDriver+0x30 = 2` -> `mwusb` class `3` (PID `0x017f`) even when Setup menu `0x2c3` is MSC; `agent.c` now auto-starts PTP on cable plug (`sw_usb` 0x409c2b4c) and cleanly tears down on unplug (`FUN_40559ba4` + `FUN_40559dac`)
- [x] Agent: 10 custom KPHB PTP opcodes registered in RAM (`0x9F00..0x9F09` in `PtpInstanceHolder` `*(0x4104cfdc+4)`) for full `C:\` filesystem (ls/read/write/rm/mkdir/stat, refusing `FWDC*`), RAM peek/poke with MMU RW window, synchronous command RPC (keys, dials `fd`/`rd`/`md`/`sfd`, settings by ID, `run`/`spawn`, zero-patch firmware debug `shell <cmd>` with captured stdout), live LCD screen grab (`./kp usb screen`), and zero-patch live `Log()` ring streaming (`./kp usb fwlog`); verified end-to-end on QEMU (`tests/test_qemu_agent.py`)
- [x] `./kp usb`: full CLI (`info`, `ls`, `get`, `put`, `rm`, `mkdir`, `sync`, `logs`, `fwlog`, `do`, `key`, `dial`, `shell`, `setting`, `run`, `spawn`, `peek`, `poke`, `screen`, `remote`, `condition`, `shoot`, `focus`, `msc-sync`, `msc-logs`)
- [x] Verified on the real KP (2026-11-26): plugging USB into the running camera auto-connected as PTP `25fb:017f` (`board=0xf`, `send_buf=8192 KB`); verified `./kp usb info`, `ls C:\KPHB`, `logs`, `fwlog`, `shell USB_status` (`---- [USBDet] 1`), `key menu` (mode 1 <-> 74), `sync` (all 8 files over PTP), `put`/`get`/`rm` with read-back, and pixel-accurate 720x480 live LCD `screen` capture while the camera stayed fully operational
- [x] Agent and `kp_usb`: the FWDC* guard checks every path component, so a trailing separator no longer gets past it
- [x] Agent: KPHB_FRAME `0x9F0A` (proto v2): LV NV12 + OSD0/OSD1 in one transfer with OSD hash cache and RLE; `kp_usb` `frame`, `screen` via KPHB_FRAME, `bench-feed`; QEMU test (`docs/usb-live.md`, "KPHB_FRAME")
- [x] Emulator link: `kp-hostlink` mailbox in QEMU (0x3BFF0000, chardev `hostlink`), the agent serves the same PTP containers over it (QEMU marker + `C:\KPHB\HOSTLINK.ON`), `./kp usb --emu SOCKET`, `./kp emu-link`, `tests/test_qemu_hostlink.py` (`docs/usb-live.md`, "Emulator link")
- [x] Emulator link: multi-chunk data-in (stock `GetObject` larger than the 8 MB send buffer gets 0x2002 now): `PtpGetObject` vt[6] blocks after the background read (`FUN_40a0d3d0`); 20 MB in `test_qemu_hostlink`
- [x] KP Studio server: a unix-socket transport next to nusb, so the Rust server runs against `./kp emu-link`
- [ ] Stage 1: sync the proto v2 agent to the KP, power-cycle, run `./kp usb bench-feed` (flags 0x1, 0xf) and compare with stock `GetLiveViewFrameData` 0x9006; record the numbers in `docs/usb-live.md`
- [x] Find the live-view JPEG producer behind `GetLiveViewFrameData` 0x9006 and run it in QEMU, with and without vendor mode (`docs/usb-live.md`, "Live view JPEG"; `tests/test_qemu_lvjpeg.py`)
- [x] Fix `kp usb remote on|off`: SetPentaxVendorMode needs (0xD, 78380, on, 0, 0); (0, 0, on, 0, 0) gets 0x201D (off also runs `camctl_setcammode 0`; not run on the KP)
- [ ] KP: `shell camctl_setcammode 6`, then `0`; check GUI mode 14 and back to 1, and note what the LCD shows in mode 14
- [ ] Agent: JPEG live-view op (store on, `camctl_setcammode 6`, read `FUN_409ec18c`/`FUN_409ec1a0`, release `FUN_409ec1b4`), then measure FPS and frame size on the KP (on hold: in QEMU mode 14 turns the LCD's LV layer off and ignores MENU/INFO, so the camera is not usable meanwhile)
- [x] Check whether lever LV (mode 3) can run the hardware JPEG encode as data only: no, its recipe type 0 has no JPEG buffer (step 0x800) or encode step (0x8); +0x94ba = 1 encodes nothing (`docs/usb-live.md`, "Lever live view cannot run the encode")
- [x] Agent: half size raw LV in KPHB_FRAME (P1 0x20, flags_out 0x80, 360x240 = 129,600 B); `kp usb screen --half`, `bench-feed --half`; Studio `LV ½` (key 4), `State.lv`; QEMU tests
- [ ] KP: `./kp usb bench-feed --flags 0x1` and `--flags 0x1 --half` in live view, and with 0xf; record FPS and ms/frame in `docs/usb-live.md`
- [ ] Studio: make `LV ½` the default on USB if the KP numbers show it faster
- [x] KP: LV JPEG feed at 60 FPS while panning (was ~35): `ExtTransferSvc` (bulk-IN sender, prio 22) boosted to 15 with `ExtOprationSvc` (18 -> 15) on the first KPHB_FRAME (`docs/usb-live.md`)
- [ ] Decide whether to put ExtTransferSvc/ExtOprationSvc back to 22/18 when the feed stops (now 15 until power-off; stock PTP downloads then also run above the GUI)
- [ ] KP: watch for back-LCD stutter or GUI lag while Studio streams with the boosted PTP tasks
- [x] Studio: pace frame polls without LV at ~25/s (back-to-back ~316/s held a LV shot in mode 259 for 15+ s on the KP)
- [ ] Research: an agent encode job through the LV JPEG queue (`FUN_4067145c(lvs, 4, ...)`) with its own reply object, encoding the LCD's LV plane; first check how it shares the codec with a still capture
- [x] Decode the values of `camctl_rlvresoS`/`camctl_rlvfpsS` (remote-LV size and fps): JPEG size class 0/1/2 (70/30/10 KB) at a fixed 720x480, fps byte 1 = every 2nd frame; nothing above the defaults (`docs/usb-live.md` "Remote live view size and fps")
- [ ] KP: check whether the GUI comes back after vendor mode off without `camctl_setcammode 0` (in QEMU it stays in mode 0)
- [ ] Check on the KP that OSD layers are cleared to `0x01000000` as in QEMU (else KPHB_FRAME RLE falls back to raw)
- [x] Agent: KPHB_POKE validates the whole range up front and stops all later chunks after a denied one (`poke_write_chunk`; `tests/test_qemu_agent_ctl.py`)
- [ ] Agent: `shell` capture without moving the shared UART ring counters (printf hook or own buffer), so serial logs from other tasks are not lost (no clean way without a hook found; needs the ring's TX drain traced, `docs/usb-live.md` "Agent guards")
- [x] Agent: close a leftover `g_fs_write_h` at the next FS_WRITE and at session end (cable pulled during `put`)
- [x] Agent: run `usbstop`/`usbstart` sent over PTP after the reply, so the session can end (`ok deferred`, 500 ms later)
- [x] Agent: own result buffer for PTP KPHB_CMD, separate from AGENT.IN
- [x] Agent: drain the firmware Log() ring from one task only (the agent loop)
- [ ] `kp_usb`: stock-PTP `get`/`put` fallback accepts `C:\KPHB\...` paths
- [x] `kp_usb`: decode the parameters of `focus` and `shoot --tether` before trusting them (now guessed): `docs/ptp-vendor-ops.md`; `focus` was right (P1 steps, P2 direction, 0 = near), `--tether` uses only P2 on the simple path
- [ ] KP: try `shoot --tether` on the full path (`remote on` with P4 = 1, `InitiatePentaxCapture (0, 2, 0, 0)`, then always `TerminatePentaxCapture (1)`), as `docs/ptp-vendor-ops.md` suggests; then change `kp_usb`
- [ ] Name the GetAllCondition words by diffing dumps taken while turning one dial at a time (`./kp usb condition -o`)
- [x] Agent: decode the PTP vendor ops' parameters (`InitiatePentaxCapture`, `FocusControl`, `GetAllCondition` layout) for `./kp usb` camera control without the agent (`docs/ptp-vendor-ops.md`: 23 ops, checks and paths; most GetAllCondition words still guesses)
- [ ] Write a `fwlog` KPHB app: copy the firmware's `Log()` output (ring buffer or a hook) to `C:\KPHB\FW.LOG`, so KP runs can be diffed against QEMU logs (also the way to catch the P-mode live-view reset)
- [ ] Write a `snap` KPHB app: on a key, save the task list, LCD/OSD layer registers, AudioDriver/AudioService structs and GIC enable/pending bits to the card; compare with QEMU in the same state
- [ ] Dump the lens ROM from RAM on the KP for every lens (no photo needed), then `--lens file:DUMP` in QEMU (with the tag 0x207 path as a fallback)
- [ ] Record the CC<->lens exchange during AF and aperture moves on the KP, for a lens model that answers like the real lens
- [ ] Save real live-view luma/chroma frames (main layer 0x200C4210) to the card and feed them to `kp-framesrc` (histogram, peaking, eye AF on real content; faces for the detector)
- [ ] Save the camera's settings block so QEMU boots with the owner's settings (P mode, ISO, custom functions) to reproduce bugs
- [ ] Add `./kp app --card DIR` (boot QEMU with an exact copy of the owner's SD card) and a check that prints PATCHER.LOG/SOUND.LOG side by side
- [ ] Model audio in QEMU: start on 0x4055ee40, raise play IRQ 0x91 after bytes/192000 s, play through a QEMU audio backend (use `snap` for the IRQ number)
- [x] Add screenshot checks to the tests (histogram box, menu, banner pixels) so overlay changes are caught without the camera (`test_qemu_lvhist`, `test_qemu_launcher`, `test_qemu_mods`)
- [x] Add a per-mod test: each MODS.INI key applied in QEMU, the patched words read back and the camera still reaches mode 1 / live view / a shot (`tests/test_qemu_mods.py`, on and off; zebra checked in the LCD alarm register YWTH)
- [x] Make the QEMU suite fast and trustworthy: `tests/run.py` behind `./kp test` (parallel `-j`, `quick`, report table), guest-time `Session.wait`, DC lines split by a `[CT]` line joined again
- [x] Find where QEMU loses about 1 RX113 button press in 15: the DC's CoreCommunicationService task sent its next IPCU message into mailbox 0 before the CC read the first (the SRC claim succeeds again for the same unit, the data words are overwritten); `kp-ipcu.c` SEND now waits (MTTCG, 5 ms at most) for the receiver's acknowledge. Loss 19/300 -> 3/300 presses (disp, 200 ms)
- [ ] Find the remaining ~1% lost RX113 presses: the DC sends 0x2a00 for both messages and the CC acks, but block byte 12 (0x41300020, written by the CC scan `FUN_400d2220`) stays 0xe4, or the release is lost (key stuck down, the next press has no edge); then drop `Session.press_until`
- [x] Find the DC Data Abort in the Log task under single-thread TCG (about 1 boot in 20): `strcmp(NULL, "OVF")` at 0x4074867c from `FUN_40741e30(entry+8)` in `FUN_407432d4`, a log entry with no task name; the icount runs of the suite can hit it (the Log task read a CC entry the CC was still writing; hook at 0x40743524 in `kp.c`, `tests/test_qemu_log_ring.py`, `docs/qemu-plan.md`)
- [ ] Test `usb_normal` and `eye_af_side` by behaviour, not only the patched words (needs AUTO_TEST_MODE and a cable plug in QEMU, and faces in live view)
- [x] Speed up the suite with turbo: `-M kp,turbo=K` / `qom-set /machine turbo` runs guest time K times faster (`qemu/patches/virtual-clock-scale.patch`), `Session.run/wait(..., turbo=True)` for waits on firmware timers, `TURBO` in `tests/run.py` (power-off waits K=8, post-boot settle K=10); full suite -j 4 607 s -> ~430 s
- [ ] Run `./kp test --no-turbo` before a merge and at least weekly (turbo starves the firmware a little and can hide or cause timing bugs)
- [x] Find the DC Data Abort in `tests/test_qemu_afhv.py` (2 runs in 8 at -j 4, DFAR 0x0430xxxx; same on QEMU without the turbo patch) and in `tests/test_qemu_launcher.py` (Mods tab, DFAR 0; once in the baseline run and once with turbo); probably the Log-ring race fixed 2026-11-27 (a stale pointer in a half-written CC entry; `cc-log-stall` aborts under MTTCG too): re-run afhv 8 times at -j 4 on the rebuilt QEMU to confirm, and the sdwriter_entry boot that went quiet after `Recipe Attached Buffer` (a dead Log task silences the UART) — confirmed 2026-11-27: afhv 8/8 and launcher 8/8 at 4 in parallel on the rebuilt QEMU, no abort
- [x] Find why `tests/test_qemu_af.py` (icount) once failed in the -j 4 suite on 2026-11-27: target +400, "key seen 0.4" (normally 5.5), first decision 0.4, no integration and no drive, final error -400; 4/4 in parallel and every run alone passed. Cause: a test race: the subject (`target`) moved at the press, and when the CC's last idle measurement was older than the move (its 1 ms tick sometimes stalls ~5 guest ms just then) the AF.S pass decided focus OK on it; the test now moves the subject 30 ms before the press (5/32 -> 0/42 runs, docs/af-loop-model.md 7)
- [x] Find why the CC misses its 1 ms PowerHoldService tick (`cc_service` tap) for ~5 guest ms under icount, often right after QMP calls (no idle AF measurement then; with level-2 taps it does not show). Cause: firmware, not QEMU or QMP: `WaitFlashCom` (flash exchange, ~every 128 ms) disables every CC IRQ but GIC 27 for its 4.5 ms global-timer wait (same guest times with or without QMP, level 2 too); `flash_com` tap, `tests/test_qemu_cc_tick.py`, docs/af-loop-model.md 7
- [x] Find why `tests/test_qemu_focstack.py` gets 2 of 3 photos under -j 4 load (K=1 too; passes alone) — runs under icount now, like the other LV shot tests (MTTCG starves the guest under load); 4/4 in parallel with 12 CPU burners, 2026-11-27
- [x] Find why `tests/test_qemu_shutter.py` once saw two captures from one QEMU-key shot (modes 259, 1, 259, 4, 1; with turbo, then 12 of 12 passed) — not seen again since the test runs under icount (8/8 at 4 in parallel with turbo 10, 2026-11-27); cause not found, reopen if it comes back
- [x] Make `tests/test_qemu_wake_liveview.py` wake with `press_until` (at K=1 it once did not boot again after `info`; info is a CC key, not an RX113 one, so the lost wake press is still unexplained)
- [ ] Find why the movie lever right after a live-view session in QEMU (release `live`, hold `movie`) gives GUI mode 2, not movie standby (mode 3), so a full press does not record; from a fresh boot the movie lever gives mode 3 (`tests/test_qemu_movie_start.py`)
- [x] Turbo the host-time waits of the kpemu/backend tests (`test_qemu_sdwriter`: 15 s hang check and 20 s no-boot check; `test_qemu_status`) via guest time — `backend.sdwriter/boot_nand` and `test_qemu_status` now use `Session` (guest time); the hang check settles with `turbo=True`, a no-boot check runs its first 8 s at real time and the rest turbo; both tests are in TURBO (K=10); sdwriter 67 s -> 43 s, status 33 s -> 23 s
- [x] Turbo for the icount compute runs (capture/playback `run(1200/1500)` after a shot) if a log line can replace the fixed wait — no UART line marks a written shot, so capture/playback poll the card for a JPEG ending in EOI (`Session.wait_jpeg`) and playback waits for the last `resized ... -> 720x480 (4:2:0)` stub line (`wait(stub=True)`); capture 29 s -> 22 s, playback 46 s -> 30 s; the other `run(1500)` tests were not touched

### KP Studio web (`studio/web`, Stage 2 of `docs/kp-studio-plan.md`)

Plain ES modules, no build step. `python3 studio/preview.py` then http://127.0.0.1:8787/?demo runs the whole UI on `demo.js` (KFRM feed plus every v2 call); `node --test studio/web/*.test.mjs` (Node 24 no longer takes the folder) checks the KFRM parser, RLE codec and the pure logic in `logic.js` (sharpness, histograms, job validation and estimates, easing, paths). `app.js` = boot + Studio, one module per other tab (`gallery.js`, `auto.js`, `body.js`, `dev.js`), shared helpers in `core.js`.

- [x] Studio: after auto power-off the camera is off and only a button on the camera wakes it (agent keys cannot, on the KP the agent is off too; QEMU cuts the supply the same way and wakes on a key in its view). Studio now says so after 3 s in mode 0 (with the QEMU view link under `--emu`); the demo no longer wakes on a lever release (2026-11-27)
- [x] Fix the Studio feed freezing after a shot from live view (QEMU, 2026-11-27): Studio resumes KPHB_FRAME after 5 s even if the camera is still in the capture (GUI 259/4); the agent's LV HW JPEG encode then took the codec from the capture, the camera hung in WaitProcessMode (7) with no file. The agent now encodes only in GUI mode 3; `tests/test_qemu_lv_shot_feed.py`
- [x] Deploy the new `AGENT.KPHB` and `PATCHER.KPHB` to the KP (2026-11-27, `./kp usb sync`): HW-JPEG LV feed at 56 FPS, 51 KB/frame (measured in GUI 12, composition adjustment, which shows the LV picture); `PATCHER.LOG` without the old tail
- [x] KP: with the new `AGENT.KPHB`, shoot 5 times from live view in Studio with LV JPG on; each shot must write a file and live view must come back (the old agent could hang the camera in mode 7 this way) (2026-11-27: 6 RAW DNG shots in a row with MF, each wrote a file, live view came back; no [CRASH])
- [ ] Studio `--emu`: live-view contrast AF often ends out of focus under MTTCG (the DC's lens-drive loop starves; tests use icount), so focus priority drops the shot; run the emu-link QEMU under icount or make the drive loop robust
- [ ] Gallery: the `P` key badge inside the green Pick button is hard to see when Pick is on (2026-11-27 demo screenshot)
- [x] Restyle the web UI after `docs/mockups/studio-main.jpg`: one top bar on all 5 tabs, amber/green accents only; Gallery, Automation, KP Body, Dev are shells
- [x] WebGL2 live view from `/ws/feed`: KFRM parser + OSD RLE decoder (`kfrm.js`), NV12 -> RGB shader, LV+OSD / Clean / OSD only, last OSD kept on a cache hit, peaking and zebra (`gl.js`)
- [x] Wire `/api/state` and `/ws/events` to the top bar, Dev log and filmstrip; keys, dials, AF, focus steps, shutter; `{"ok": false}` errors as a toast and in the log
- [x] `?demo` feed (`demo.js`): real KFRM messages from a test pattern, OSD hash cache, raw OSD0 + RLE OSD1, defocus blur for peaking
- [ ] Run the web UI against `studio/server --demo` and then the real KP (frame parse, OSD cache, input latency)
- [x] Contract: add battery % to `State`, a 3rd e-dial to `/api/dial`, and say whether `{"pause": false}` resumes the feed (battery and pause were already in `docs/kp-studio-api.md`; the 3rd e-dial has no CC `SW_` command, so it cannot be emulated: written down there)
- [x] Stage 3 in the shader: peaking colours and threshold (`uPeakColor`, `uPeakThr`)
- [x] Stage 3 Studio: false colour + IRE legend, loupe 2x/4x with click-pan, flip, onion skin and split A|B against a filmstrip/gallery image, exposure read-out from `/api/exposure`, RGB histogram, centre sharpness, focus Set A/B + Pull A->B job, keyboard shortcuts with `<kbd>` hints, shutter busy until `/api/shoot` answers and its file in the filmstrip
- [x] Gallery & Tether: folders/files, lazy thumbnails, split compare A|B with amber divider and browser-side sharpness score, 1:1 loupe, pick/reject/stars via `/api/rate`, download/save, tether + auto-download, file events, send as onion-skin
- [x] Automation: stack/pull/interval forms with validation, time and SD space estimates, easing curve, job list with progress from `job` events and cancel; HDR and presets disabled with the reason
- [x] KP Body: 17 hotspots from `emu/soc/viewer.py`, press-and-hold via `/api/key` down/up (pointer capture; released on pointerup/cancel, blur, hidden tab, tab switch, keepalive on pagehide), dials by wheel/drag/click/arrows, live LCD on a second WebGL renderer
- [x] Dev: log filter and pause, shell + raw agent lines with refusals shown, `C:\` `A:\` `E:\` browser with downloads, KPHB sync and spawn buttons
- [x] `?demo` answers every v2 call; all five tabs clicked through in headless Chromium with no console errors, and against `kp-studio --demo`
- [x] Show the server's focus position from `State.focus_pos` (and the `pos` answer of `/api/focus`) instead of counting steps since page load
- [ ] Show ratings and EXIF (aperture, shutter, ISO, focus position) in Gallery once `/api/gallery` returns them
- [x] Peaking colour/threshold controls, onion-skin opacity (under Peak and Onion while they are on)
- [x] Keyboard rating in Gallery (1-5, 0, P, X)
- [ ] Check KP Body key hold and the shutter progress on the real KP (and QEMU via `--emu`)
- [x] HUD is live view only: outside LV Studio shows the camera OSD (OSD button lit, HUD dashed) and goes back to HUD in LV
- [ ] Draw Studio's own status screen outside LV from the camera's exposure/settings read-out instead of the camera OSD (a base for an own on-camera UI later)

### KP Studio server (`studio/server`, Stage 2 of `docs/kp-studio-plan.md`)

Rust (axum + nusb). `./kp studio --demo` runs without a camera, `./kp studio` with the KP; `cargo test --manifest-path studio/server/Cargo.toml`. "Run" in Stage 2 of the plan lists what it does.

- [x] PTP over nusb behind a `Transport` trait, session, KPHB ops incl. `KPHB_FRAME`, host-side guards and the settings journal (`src/ptp.rs`)
- [x] One USB worker: commands ahead of frame polls, 1 s status, logs, reconnect, gvfs hint (`src/worker.rs`)
- [x] API v1 of `docs/kp-studio-api.md` except the `file` event, `/ws/feed` with drop-stale and per-client OSD splice (`src/http.rs`, `src/frame.rs`)
- [x] `--demo` from `ext/kp_live_*.png` and `./kp studio`; checked with the web client's `kfrm.js` over `/ws/feed` (30 fps, OSD sent once, pause)
- [ ] Live test on the KP: `./kp studio`, feed on the proto v1 agent (INFO+PEEK) and on proto v2, unplug/replug, gvfs message, key/dial/focus latency while streaming
- [x] Fill `State.battery` once its source is decoded (BatteryCheckInformationService: percent or `"DC"`, `docs/usb-live.md` "Exposure and battery")
- [x] Stage 4: `file` event on `/ws/events` after a shot
- [x] Add `--emu SOCKET` with a `UnixTransport` once the QEMU hostlink device exists
- [x] `./kp studio --emu` starts `./kp emu-link` and the server
- [x] Shot after the v2 rule: no polling around it, async keys, resume on a resting GUI mode (agent `ping`) or after 5 s, file once its size settles (`docs/usb-live.md`, "Shutter over PTP")
- [x] Reliability: per-transfer timeouts, 503 at once on a stuck camera, held keys released (last client, job end, SIGINT/SIGTERM), fuzzed parsers, 16 MB data cap
- [x] v2: key down/up, gallery, thumb (DNG/PEF embedded JPEG), download, rate, tether, jobs (stack, pull, interval with bulb), sync
- [x] `tests/test_studio_emu.py`: the server against QEMU, incl. hung and killed QEMU
- [ ] Shoot with `./kp studio` on the KP, from live view and from the status screen; note file, uptime and GUI modes (the reboot of `7825f62`, `docs/usb-live.md`)
- [x] Find why a shot by agent keys leaves the GUI on mode 259 (QEMU and the KP): the agent sent 1 for down and 0 for up and never ended the CC's key emulation, so `release swr` held P0.5 low for ever; now down 0, up 1 then end 0xFF (`docs/usb-live.md`, "Shutter over PTP"; `tests/test_qemu_shutter.py`)
- [ ] Deploy the fixed `AGENT.KPHB`, shoot on the KP with `./kp studio --allow-shoot` (status screen, then live view); check mode 259 -> 4 -> 1, the file, and that the camera's own buttons work after
- [ ] Remove the `--allow-shoot` (server) and `--force` (`./kp usb shoot`) gate once the KP shot is clean
- [x] End `dial md` emulation with 0xFF too: md and sfd are held until the physical dial moves (the agent watches the CC's raw matrix rows), then 0xFF (`docs/usb-live.md`, "Keys, levers and dials")
- [x] KP: the key fix works (two Studio shots from the status screen, `IMGP4427.DNG`/`IMGP4428.DNG`, 259 -> 4 -> 1 in ~2.3 s, MENU by agent and by hand after)
- [x] Find what `live` (id 6) is: a position of the still / LV / movie lever (a level), as `movie` (id 13); composition adjust (setting 0x98) opens mode 12 first (`docs/usb-live.md`, "Keys, levers and dials")
- [ ] Check on the KP: `./kp usb do "hold live"` -> 12 (adjust on) -> OK -> 3 stays; `release live` -> 1; then the physical lever works
- [x] Studio: LV and Movie as `hold`/`release` of `live`/`movie` (not `press`), and keep the camera awake in LV (auto power-off ends LV after 60 s in QEMU); done as exclusive toggles that follow `State.held`; auto power-off is not defeated (owner): the toggle goes off with a note
- [x] Studio: `body.js` `MODES` sends 4-bit dial codes; `dial md` takes `SW_md` indexes (1 P, 2 Sv, 3 Tv, 4 Av, 5 TAv, 6 M, 7 B, 0 Green, 9..13 U1..U5); now `logic.js` `MD_MODES`, the dial follows `/api/exposure`; sfd sends function numbers 0..9
- [x] Studio: composition adjustment overlay in GUI mode 12 (click/drag/arrow keys -> one arrow press each through the ordered key queue, Confirm = OK, Cancel = MENU, no auto confirm); `State.held`; `?demo&compose&apo=S` models it; `tests/test_studio_emu.py` checks live held 10 s and `dial md 4` -> Av
- [ ] Check on the KP: Studio LV toggle with composition adjust on -> overlay; measure the step per arrow press, the range and which way an arrow moves the picture; set `FRAMING_STEPS_PER_PX`/`FRAMING_MAX_STEPS` in `studio/web/logic.js`
- [ ] Check on the KP which GUI mode is reported during composition adjustment (QEMU says 0 after 12), and that the Studio LV toggle does not switch off there
- [ ] Check on the KP: auto power-off with Studio LV held -> the toggle goes off with the note, and LV on again works
- [ ] Check `dial md 0` (Green/AUTO) on the KP: QEMU turns index 0 into dial code 9 (U4), not AUTO's 3
- [ ] Check on the KP: `dial md 4` -> Av, then turning the physical mode dial takes over (log `dial 0x0e: physical dial moved`); same for `dial sfd 5`
- [ ] Check on the KP: `./kp usb do framebench` (OSD1 / LV Y reads, words vs bursts) and `bench-feed` (flags 0x6, 0x1, 0xf) with the burst + phase-hash agent; record in `docs/usb-live.md`
- [ ] Check on the KP after a shot: `./kp usb do osdstat` on the status screen, to find the layer and rows that make KPHB_FRAME resend ~500 KB every frame
- [x] Shoot from live view on the KP with the new agent (status screen is done; LV shot with Studio streaming OK on 2026-11-26 after the no-LV poll pacing)
- [x] Make LV capture write a file in QEMU (`dwBufferAddress` asserts on DspCore), so Studio shots from live view can be tested: the cause was contrast AF never in focus (no AF statistics model); `tests/test_qemu_lv_capture.py`
- [x] Model lens backlash in QEMU (the contrast-AF search stopped 80..100 pulses past the subject): not backlash, the AF values were one frame too fresh; fixed in 8da0b8b
- [ ] KP: shoot from live view in dim light through Studio and count dropped shots: the server holds the half press only 400 ms (`jobs.rs` `SHOT`) and the full press 150 ms, while QEMU's contrast-AF search takes ~950 ms and focus priority drops an early full press; if the KP drops shots too, hold `swr` until the file or GUI mode 259 appears
- [x] Decode exposure (shutter, aperture, ISO, EV, mode) from a source checked against the screen: AeInformationService + ModeInformationService by `KPHB_PEEK`, cached with the status tick; `./kp usb exposure`; `tests/test_studio_exposure.py`
- [ ] Check `./kp usb exposure` and the Studio read-out against the KP's status screen and battery icon (battery levels never seen in QEMU, which runs on DC IN)
- [x] Keep the camera log on disk in Studio (`ext/studio-session/<date>/camera.log`), so a hang leaves the lines up to it
- [x] Catch faults in tasks without hanging the camera: agent exception catcher parks the task, `[CRASH]` record, `CRASH.TXT`, blue screen in the menu (`docs/usb-live.md` "Exception catcher"; QEMU `test_qemu_exc_catch`)
- [x] KP: deploy the catcher (`./kp usb sync`, restart), run `crashtest` and `crashtest fw` once, check the blue screen, `CRASH.TXT` and that the camera keeps working (2026-11-27: both caught, blue screen shown, agent answered, `CRASH.TXT` written)
- [x] KP: repeat the Studio LV shot that hung the camera (2026-11-27, first shot, RAW DNG, MF) with the catcher and the log on disk: 6 shots fine on a full battery; the hang came right after the battery read 66% -> 33%, so a battery sag is the likely cause
- [x] Add `./kp e2e`: KP checks with the owner at milestones, through Studio; one runtime mod at a time (`docs/kp-e2e.md`); QEMU twin `tests/test_qemu_mods_each.py` (17 mods alone, all pass)
- [x] KP: deploy the agent with app_main back at the load address, then `./kp e2e smoke` (2026-11-27: all pass, exposure read-out matches the screen)
- [x] KP: `./kp e2e levers feed` (2026-11-27: LV/movie through the agent, physical lever and MENU after, 60 FPS 31 KB/frame, HUD in LV and OSD outside)
- [ ] KP: `./kp e2e shoot launcher catcher` and record the report (levers only on the owner's request from now on)
- [ ] KP: `./kp e2e mods`, one mod at a time turned on live (no power cycle); note which ones do nothing live (read at boot) or lag (I-cache); each bug found goes KP -> QEMU repro -> fix (`docs/kp-e2e.md`)
- [ ] KP: Studio did not reconnect after it was stopped mid-transfer (kernel resets the device every ~18 s, PTP times out); find whether the agent's PTP session needs a reset op, and stop Studio cleanly
- [x] Keep feed flags and pause per WebSocket client: today the last tab wins (`http.rs` `feed_loop`), so a hidden second Studio tab pauses the feed for all
- [ ] Find what program 3 and the U modes' ISO AUTO look like on the KP (`docs/usb-live.md` "Exposure and battery", not checked)
- [x] Trim the thumb cache (`ext/studio-session/thumbs`): oldest files go above 512 MB (`files.rs` `trim`)
- [ ] Tether: the camera's own shots are found by listing DCIM every 2 s while the GUI rests; check on the KP that this listing never overlaps a card write

### Mod daemon (plan 2026-11-27, owner's idea; RAM and card files only, no NAND)
One small resident task that alone writes firmware RAM for the mods, so mods turn on and off without a restart and a
failure is traced to a mod. A low-priority µITRON task blocked on a mailbox / event flag (no polling; one wake a second
at most for the health check), a few KB of code and stack in its own region; the agent, the menu and the boot
(MODS.INI) are its clients. Each mod is a list of words (address, stock, mod value, data or code, read at boot only),
checked before the write and read back after, as `./kp e2e mods` does from the host today.
- [ ] Measure on the KP which mods work live (`./kp e2e mods`): it decides how many mods the daemon can switch without a restart
- [x] KP live: `custom_image_mono` (data words) takes at once both ways without a restart: Muted (PL "Blady") shot mean saturation 0.42 with the mod, 4.9 without (2026-11-27)
- [x] KP live: `custom_image_radiant` (satobi, data words) takes at once: Studio A/B shots on Radiant (PL "Nasycone"), DNG previews: with the mod saturation 7.2, U/V 123/133 (soft, cool), without 18.9, 112/137 (stock vivid); `./kp e2e` measures it (2026-11-27)
- [x] KP live: `debug_banner` shows no change live (off live: no 'DebugMode' box after INFO panel and MENU round trip; words read back fine); boot-only in `./kp e2e`
- [x] KP live: zebra_high / zebra_low in one live view entry: Focus Peaking (setting 0x90) off and Highlight Alert (0x8e) on first; read the LCD alarm registers (0x200c4310: stock high 0xfeff, mod 0xebff) with the mod off and on, an INFO press in between to make live view program them again
  - Result 2026-11-27: Focus Peaking off and Highlight Alert on set from the menus over Studio. The card's MODS.INI already turns zebra on at boot, so LV started with 0x200c4310 = 0xebff / 0x1000 (high 235, low 16). Live off, then INFO until LV programmed the alarm again: 0xfeff / 0x0000 (stock 254 / 0). The control panel (mode 28) and some INFO display variants write 0xffff / 0x0000 (alarm off). The zebra mods were put back on in RAM afterwards.
- [ ] KP live: check the zebra mods' off → on direction in the next LV entry (this run only went on → off, since MODS.INI had them on at boot)
- [ ] Make `./kp e2e mods` note which mods MODS.INI on the card turns on at boot (most of them on the owner's KP), so on/off A/B results are read right
- [x] Fix the KPHB menu crash on the KP: opened from movie mode (MovieControlPanel 29 → 3, 2026-11-27 ~11:30 uptime 690 s), task 129 took a prefetch abort at 0 with lr 0x48a00787 (`menu_session`, just after `api->camera_pause(1)` and the `[MENU] open` printf), was parked; stock tasks stayed paused, the feed went wrong and the menu key combination stopped working until a power cycle. Repro in QEMU first
  - Cause (reproduced on the KP the same day, GREEN+INFO held over Studio in movie standby): the firmware's movie buffers overwrite the fixed KPHB slots (stripes from 0x489fac80 to past 0x48c00480, pitch 1920; `docs/stage4-stage6.md`)
- [x] Load resident KPHB modules into memory the firmware cannot reuse (allocate the slot range from the pool at boot, or build the apps position-independent and load them into a pool block): relocated into pool blocks, loader included (`tests/test_qemu_kphb_reloc.py`)
- [x] KP: copy the new LOADER.BIN and all .kphb to the card, power-cycle, check `kphb` puts LOADER/AGENT/MENU outside 0x48000000..0x49C00000, then GREEN+INFO in movie standby (one lever switch) and `./kp e2e` smoke
  - Result 2026-11-28: the modules at 0x7d5c0000 / 0x7d5b0000 / 0x729c0000 / 0x729a0000, catcher and code found, patcher 44 OK; GREEN+INFO worked in movie mode (also while the camera UI hung, below)
- [ ] KP 1080 movie fails since 2026-11-28 (720p records): `Frame Drop by Process`, `Index Of Bank ERROR! %d %d` (MovieService `FUN_408e9b24`: the next of the 9 YCC banks is still busy, the encoder fell behind; stop bit 0x10), `[FDS] FD ERROR! (-6)`, `FAIL STOP`; the camera UI stops answering keys, the KPHB menu combination still works. Not a Pool 0 allocation failure (that logs `[MS] Fail Alocate Movie Buffer!` in SetupMovieMain first). Suspect `movie_progressive=1` (only 1080 at 50/60 fps: progressive doubles the YCC lines per frame). A/B on the KP: note the frame rate, then 1080 with `movie_progressive` off, then with no movie mods in MODS.INI (rules out the KPHB pool blocks)
- [ ] Loader (uncommitted reload staging, `loader.c` `slot_matches_sum`/`slot_record`): refuse a load again when the 24-entry slot table is full; today a changed binary is then copied in place over old code (stale I-cache)
- [ ] Loader: keep pool blocks off the RAM loader's old copy at 0x48F00000..+0x4000 (that memory was never allocated and held executed code; no I-cache invalidate after the jump), or find a firmware SVC that invalidates the I-cache
- [ ] Loader: stop leaking Pool 0: `pool_block` keeps size+64 KB per module for alignment, a failed relocatable load and every grown reload abandon their block, resident bases are never released
- [ ] Loader: the self-copy relies on `return f(base)` compiling to a tail call (clang -Os: `pop; bx r1`); make the jump not return into the old copy
- [ ] Check in QEMU whether settings read without `FW_SETTING_SYNC` (agent, fxhold, Studio peek of svc+0x18) lag a change made in the camera menu; if so fxhold restores a stale value on release
- [x] Docs: `no_25min_limit` is now 0x7FFFFFFF (~5.96 h) in code, still 0xFFFFFFFF / 11.9 h in `docs/bitrate.md`, `docs/mods.md`, `docs/stage4-stage6.md`; the wrap at 0x408e73d8 cannot be reached on the KP (4 GB cap first), so it is not a bug fix; `loader_ram.bin` is 12288 B, not 8192 (`docs/stage4-stage6.md`); `build.py` `SLOTS` comment; `exposure.rs:13` user mode 0..6
- [ ] build.py `relocate()`/`link_relocs`: reject odd offsets as the C loader does, so such a build fails at build time
- [ ] Review what each mod gives on the KP: `custom_image_mono` only reweights Muted into B&W while the KP has its own Monochrome with filters (drop it, or move it onto Monochrome?)
- [ ] Review the KPHB apps the same way: `lvhist` (live view histogram box) repeats the KP's own histogram (owner, 2026-11-27: not needed); zebra only changes the stock Highlight Alert threshold
- [ ] `crop_43_mode`: the KP's still menu has no aspect ratio (only JPEG L/M/S/XS), so the 4:3 L entry it patches is never used when shooting; check whether playback Crop (4:3 choice) reads the same table; then drop or rework the mod
- [ ] KP hang 2026-11-27 ~20:00 during `./kp e2e` mono A/B (Studio shots, DNG only, mono words on): two shots fine, the third: firmware log `PH OFF->ON` (keys woke it), no `New Mode Id 259`, `PH ON->OFF` 9 s later, then nothing; USB link lost; battery pull needed; CRASH.TXT unchanged (no caught fault). Same shape as the first Studio LV hang (`docs/usb-live.md`: idle `PH ON->OFF`, then a shot). Find in QEMU what a shutter key sequence does when it lands on a PowerHold transition
- [ ] Find what the second number of the firmware's `[DRAM] 0: 649863168(N)` line is: it fell with each Studio shot in a session (531 -> 414 MB, 211 -> 168 MB); a leak would explain hangs after a few shots
- [x] Studio's camera.log kept up to the hang (last line 19:59, the hang was at 19:59-20:00 by the kernel log): nothing lost
- [x] Give the AI a cheaper way to see the camera screen: `GET /api/screen.png` (LV + OSD composed on the server)
- [ ] Map the camera menu pages (tabs, lines, key paths) so an agent can drive menus through `/api/key` + `/api/screen.png`
- [ ] Generate the per-mod word table from one source (today the values live in `patcher.c`; `tools/mods_patches.json` is read back from QEMU boots)
- [ ] Write the daemon task with its mailbox (on, off, state, all off) in QEMU; the patcher becomes its boot client
- [ ] Make the menu's Mods tab and Studio (through the agent) clients: a change takes at once, MODS.INI only remembers it for the next boot
- [ ] Add a safe mode: a BOOTING mark on the card at start, cleared after a stable start; found at boot -> start without mods
- [ ] Show the mods that were on in the blue screen and CRASH.TXT; name the mod whose words hold the faulting PC (the catcher only sets a flag; the daemon acts)
- [ ] Invalidate the I-cache after a code word changes, from the exception handler's privileged mode (user mode cannot ICIALLU)
- [ ] Measure the daemon's CPU cost in QEMU (instructions per second while idle) and the KP's LV frame rate with it running
