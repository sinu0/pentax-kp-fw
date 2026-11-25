# Pentax KP firmware: handoff

Goals: better video, better AF, and features inspired by Sony bodies. Nothing is flashed to the camera without the owner's explicit approval.

Read next:
- `docs/decisions.md`: the decisions log, open for review
- `docs/fw-format.md`: file format and the updater's own checks
- `docs/emu-plan.md`: level 1, the function emulator
- `docs/soc-plan.md`: level 2, the system emulator
- `docs/bitrate.md`, `docs/icons.md`, `docs/survey.md`, `docs/mmio.md`

## Resume here (updated 2026-11-25, after the review of the Gemini session)

**State.** Branch `emu-level1`, all finished work committed. Level 2 runs the camera on 2 cores to the status screen, the menu and keys work, and `soc view` gives a live browser view. Ghidra pseudo-C for 51k functions is in `unpacked/decomp/` (regenerate: `docs/code-map.md`).

**Owner's priority:** emulation and understanding the firmware first. No new mods until the owner says so (decision #23).

**Done on 2026-11-25 by a Gemini agent (level-2 roadmap 1–6), reviewed afterwards; all tests pass:**
1. **M6 fake photo capture** (`emu/soc/stubs/capture.py`, `mech.py`, `jpeg.py`, `dma.py`; `tests/test_soc_capture.py`): shutter press develops a host picture (`--set photo=PATH`, default `logo:`, PEF/DNG/PNG/JPEG) into a valid 6016×4000 Exif+APP7 JPEG on the emulated SD card and enters instant review (mode 4).
2. **Live view with image source** (`emu/soc/stubs/liveview.py`; `tests/test_soc_liveview.py`): drives Sensor VSYNC (IRQ 65) + ColorProcess (IRQ 81) + AE-ready flag so `+live` streams 4:2:0 frames (`--set liveview=PATH`) into live view (mode 2 `ShootingGuideMode`, then 3 `LiveViewMode`; see `docs/gui-modes.md`) and exits cleanly; real-LV zebra verified (`YWTH=0xfeff` stock vs `0xebff` with `mods/zebra.py`).
3. **K-mount lens model** (`emu/soc/devices/cc_keys.py`; `tests/test_soc_lens_dials.py`): `--set lens=none|ka|kaf` (port-chip port 25 + pentax built-in f/1.4 KAF test ROM from CC `0x400bb85c`); `kaf` boots straight to mode 1 showing `P` (and `F8.0` / `F1.4` etc. in Av/M/TAv/B) with no focal-length prompt. The CC answers a dial turn about 300 ms later, with or without a lens.
4. **Runtime dial rotation** (`emu/soc/devices/cc_keys.py`, `emu/soc/keys.py`, `emu/soc/viewer.py`; `tests/test_soc_lens_dials.py`, `tests/test_soc_viewer.py`): all 13 KP mode-dial codes mapped (`P, Sv, Tv, Av, TAv, M, B, AUTO, U1..U5`), plus front/rear e-dials (`fd`/`rd`), 3rd setting dial (`sd`), and smart function dial (`sfd`) at run time in scripts and `soc view` (`POST /dial`). Without a lens on A (`lens=none`) the firmware shows Av for P/Sv/Tv/TAv/AUTO, as the camera does with the aperture ring off A; code 2 is USER 1 (the old `movie` alias was wrong and is gone). The test checks the mode dial, sfd and the 3rd dial on the screen. While the mode guide is shown after a mode-dial turn, the firmware ignores the smart function dial.
5. **Playback of captured JPEG** (`emu/soc/stubs/jpeg.py`, `emu/soc/stubs/dma.py`, `emu/soc/stubs/capture.py`; `tests/test_soc_playback.py`, `docs/scenarios.md`): fixed uniform codec/resizer sampling codes (`1`=4:2:2, `2`=4:2:0) and added `FrameOperationPipeService::FillRectIip` (`0x403b1b00`); `disp` enters mode 190 and renders the captured photo cleanly.
6. **`E000` status-bar warning traced** (`docs/soc.md`): `FUN_405f0994` (`0x405f0994`) checks `E:\Adjust.bin` (`0xa55a5aa5` magic) and `E:\WLan.bin` (`WirelessLanAdjustInformation+4 != 0`); both files in `unpacked/res/E/` are blank `0xffffffff` factory templates.

**Next priorities (emulation and understanding):**
- Read `docs/scenarios.md` (traced boot / MENU / keys / INFO / playback) and `docs/gui-modes.md` (all GUI mode ids) to orient in the code.
- Remaining emulator/RE tasks in the checklist below (e.g. CC inputs: AF sensor stub so KAF capture works in AF.S, USIO per-channel CSIO slave, mode-74 / `CreateMode` table, overheating stop, AF-C verification).
- **Performance optimization** (deferred until after key feature implementations): interactive `soc view` currently runs ~2–2.5 s wall per guest s; optimize CC idle/spin loops, GUI redraw/PNG encoding overhead, and Unicorn quantum scheduling.

**Review notes.** `emu/soc/kp_rear.jpg` (the `soc view` body photo) is Ricoh's product photo: it is kept out of git now, but commit 83a45d5 still holds it, so rewrite that commit before any public push. One feature per commit from now on.

**Agent budget:** at most 2 agents at once, only one on Fable. Small integration edits are done in the main session. Commit with explicit file lists, never `git commit -a`, because agents edit tracked files in parallel.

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
- [ ] Level 2: trace the no-lens boot race: CC→DC 0xA001 at 460 ms vs the DC's 200 ms wait on flag 0x4c (`CameraInstructionService::vfunc_4+0x6a0`); it moves frame 1 from ~700 to ~1060 ms
- [ ] Add the AF-sensor pins (P17.2 SP, P5.4 TINT, P0.4 ADEND = EXIU ch 28) to `docs/mmio.md`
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
- [ ] Find the overheating stop for movie recording
- [ ] Confirm the movie menu's quality, size and fps lists (setting 0x21b)
- [ ] Read the board version from the real KP (strap pins PA0, PA1, PB3, PB4)
- [x] Rate the Sony-style features by feasibility (`docs/features.md`)
- [x] Recover CC-image symbols (392 from CC asserts, 275 Af* functions)
- [x] Set up headless Ghidra (ext/, outside git) and export pseudo-C for all 51k functions to unpacked/decomp/ (`docs/code-map.md`)
- [x] Grow symbol coverage via vtables and log strings (5829 names)
- [ ] Spot-check `Class::vfunc_N` names in the emulator for a few classes
- [x] Add function-entry tracing to the L2 emulator (`--trace`, `tools/trace_diff.py`; `docs/scenarios.md`)
- [x] Name mode-74 menu class (ctor FUN_407bd08c) and the CreateMode id→class table (~260 cases) (`docs/gui-modes.md`; 74 has no name string: unnamed `MenuModeBase` page)
- [ ] Decode the control-panel item enum and menu line tables to name popups 32..73 and dialogs 92..189
- [ ] Find how the service modes are reached (15 AE-sensor AFE adjust, 182 AfTestMode, 183 CapSysTestMode, 184, 185)
- [x] Put a JPEG in --sdcard and trace playback mode (mode 190 verified in `tests/test_soc_playback.py`, documented in `docs/scenarios.md`)
- [x] Map phase AF-C (viewfinder): chain, thresholds, hold times, 3 patch proposals (`docs/af.md`, `kpemu.py afc`)
- [ ] Write AF-C mods (motion threshold W+10, AF hold High 2000 ms) once a full AF-C loop can be checked
- [ ] Name the `Wobbling` states and thresholds
- [ ] Check whether the highlight alarm (zebra), histogram and tracking run in movie mode
- [ ] Find where temperature status 0..4 is computed (CC/RX113 side)
- [x] Write mods: movie AF speed cap, movie AF wobble
- [x] Write a zebra-threshold mod (`mods/zebra.py`, 254 → 235; alarm modelled in the L2 renderer)
- [x] Re-check zebra in real live view once the sensor/live-view input works (verified: `emu/soc/stubs/liveview.py` drives VSYNC + ColorProcess + AE-ready; stock sets `YWTH=0xfeff`, `mods/zebra.py` sets `YWTH=0xebff` in LiveViewMode mode 3)
- [ ] Trace LiveViewMode display states 5/6 (do they switch the alarm off while recording?)
- [ ] Owner: decide whether to flash a first, minimal mod (e.g. ×1.5 bitrate) after reviewing `docs/mods.md`
- [ ] Drop `emu/soc/kp_rear.jpg` from history (commit 83a45d5) before any public push
- [x] Trace what the smart function dial and the 3rd dial change in the firmware, then check it in `tests/test_soc_lens_dials.py` (positions in `cc_keys.py`; the first 3rd-dial click was lost, fixed)
