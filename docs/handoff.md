# Pentax KP firmware: handoff

Goals: better video, better AF, and features inspired by Sony bodies, as RAM-only additions to the stock fw 1.31. Nothing is flashed to the camera without the owner's explicit approval. Rules for agents: `CLAUDE.md`.

Read next: `README.md` (commands), `docs/index.md` (every doc in one line), `docs/decisions.md`, `docs/findings.md` (stable facts and limits).

## State (2026-11-28)

- **Emulator:** QEMU 11.1.3 with our KP board in C (`qemu/`, `docs/qemu-plan.md`) is the main tool: boot, keys and dials, SD card, capture, playback, live view from a picture/video source, AF.S and AF.C, movie REC up to the codec (`docs/movie-qemu-plan.md`). The Python level-2 emulator (`emu/soc`, `soc run`/`soc view`) was retired (decision #38, branch `retire-pysoc`); what QEMU and Studio still use from it is in `emu/kp/`.
- **On the KP (zero-flash):** debug mode loads the KPHB loader from the card; the loader relocates itself and every app into firmware pool blocks (`docs/stage4-stage6.md`). Apps: launcher menu (GREEN+INFO), patcher (MODS.INI mods in RAM, `docs/mods.md`), agent (USB vendor ops for Studio, exception catcher with blue screen and `CRASH.TXT`), Doom and others.
- **KP Studio** (`studio/`, `docs/kp-studio-plan.md`, `docs/kp-studio-api.md`): Rust server + WebGL UI; live feed (HW JPEG LV up to 56 fps), keys/dials/focus, shoot, gallery and tether. `./kp studio --demo` and `--emu` run without the camera. `./kp e2e` runs KP checks with the owner (`docs/kp-e2e.md`).
- **Tests:** `./kp test quick` (~50 s) before a card goes to the camera; `./kp test qemu`; `./kp test` (84 tests, ~19 min at -j 3, needs ~1.5 GB free in `/tmp`). Timing-heavy tests run under icount; under -j 4 `test_qemu_liveview`, `test_qemu_astro3`, `test_qemu_sdwriter_entry`, `test_qemu_lv_af` (seen at -j 3, 2026-11-30) can fail from load: `./kp test` now reruns a parallel failure alone (`ok*` = passed only alone). Run `./kp test --no-turbo` before a merge and weekly.
- **Known emulator issues:** on a very busy host (24 busy loops) lever LV sometimes does not start within 8 s (cause open; the CC's `AfSensor.cpp:360` lost-answer assertion and the RX113 presses are fixed, `docs/qemu-plan.md`); the Log-task Data Abort is a firmware log-ring race worked around in `kp.c`.
- **Owner's priority:** emulation, understanding the firmware and better tools; no new firmware mods until the owner says so (decision #23).

## Next KP session (owner present), in this order

1. emu-level1 as is (no card change): Studio shot from meter sleep (readiness poll), Camera Control after a change on the camera / a battery swap, AF/metering chips, the INFO toast, the camera's own shot in Recent.
2. Branch `safe-mode` (sync the card from it): 3 boots, see its task line below. Lowest risk first: it only adds a mark file.
3. `movie_progressive` retired (merged): PATCHER.LOG `retired, ignored`, menu without "Movie 1080p60", 1080i records.
4. Branch `lv-af-shot` (branch `lv-af-shot-stress` = it merged onto emu-level1 of 2026-11-30 + test_qemu_lv_af_shot under MTTCG + `--emu` stress counts: LV shots 14/20 -> 20/20, status screen 20/20; merge that one after this check): Studio shots in LV with an AF lens (AF.S off focus, flat wall, MF switch, AF.C); also a first shot right after entering LV (waits at most 3 s, `LV_AF_FRESH`: a longer search there gets the full press early) and a shot from meter sleep in LV.
5. Branch `ptp-pri-restore`: PTP priorities back to stock when the feed is idle and when the USB session ends (see its task line).
6. MJPEG (`docs/mjpeg-video.md`; KP-proven 2026-11-30: still LV slot 0, real 99.5 fps when the LV AE keeps svr=0). One card, `MJPEG.KPHB` from branch `mjpeg-slots` (it carries everything on emu-level1 plus rotating slots, JPEG quality up to 1000 and an AE hint on the HUD; `./kp usb put .worktrees/mjpeg-slots/mods/assets/kphb/mjpeg.kphb 'C:\KPHB\APPS\MJPEG.KPHB'`, Studio's sync copies emu-level1's build):
   a. Preset 5, 10 s: frame sizes near target now (MB/s ~ 10), `enc=`, `drop=`, `wmax=`, picture vs an older clip.
   b. Preset 6 in the dim room, ISO 3200: `lv_cap=0` (HUD `AE 2 frames`, 50 fps), then `lv_cap=1` (expect 100 fps, `svr=0`).
   c. Preset 7 (150 Hz) with `lv_cap=1`; preset 8 (200 Hz) with `lv_cap=1`: `rot 1`, `pink=0`, `cpw=` small with `to0`, distinct frames.
   d. Preset 4 (1080p50 True): `rot 1`, `pink=0`.
   e. Movie lever position (movie standby LV), one clip: `rot 1`, no duplicate frames, no tear on a pan.
   f. Studio: MJPEG folder thumbnails, a clip over 256 MB plays (loading %) and downloads.
Between card syncs: `./kp e2e smoke`. Decisions waiting: #39 (safe mode retry and its 10 s window: options a/b/c), which movie_progressive retirement to keep, the AF-C mods.

## Day 2026-11-30: Studio + emulator reliability pass (owner away, camera untouched)

Two reviews (server, web UI) and a live run of `./kp studio --emu`, then fixes on emu-level1:
- Server: a key press is in `held` before it is sent (a dropped request left it pressed and unreleasable); a failed `release_all` keeps the keys; camera apply/undo/preset load run as their own task; a shot clears `sws`/`swr` from `held`; thumb cache keeps whole images only (rename); odd NV12 sizes no panic; SmartSave recopies a file changed mid-copy; export temp cleanup; HDR EV steps under the shot lock; a download of a known camera path with another size gets a new name; clearer errors (missing card file, key/ms, dial ranges, 503 with the reason for exposure/jobs); LV feed capped at 125 fps (QEMU gave ~300).
- Web: AF toggle follows `State.held`, no double AF/Undo/Load; jobs and export re-read after the events socket reconnects; export poll survives a blip; ratings of one photo serialized.
- Emulator: emu-link exits when QEMU dies (`--exit-with-qemu`), no BrokenPipe spam; viewer's QEMU temp dir goes with it; harness: QMP timeout and clear errors (QEMU start failure, busy port, socket path too long, a second emu-link refused), Session/run cleanup; `./kp studio --emu` waits for the link and says why it did not come up.
- QEMU: shots stay in one DCIM folder (stub file dates = the RTC's start day; the firmware reuses a date-named folder only on the clock's day); HW JPEG LV feed 11 -> 46 fps (the encode completes at `EncodeProcess`'s return, libjpeg in-process; the shared QEMU now needs libjpeg to build). Raw LV ~340 fps is the agent not pacing raw LV, not a clock bug (docs/usb-live.md).
- Studio: `--demo` shot writes a demo file; stuck camera call -> `connected:false` after 6 s; LAN client fixes (decision #40 open); parser robustness tests (robust.rs, robust.test.mjs) found and fixed an XMP panic, a 4 GB RLE pre-allocation and unbounded OSD layers.
- Tests: `./kp test` reruns a parallel failure alone (`ok*`), gives each test its own TMPDIR; the SmartSave Rust test cleans up.
- Not done on purpose: tether `seen` forgetting vanished paths (a transient empty DCIM listing would re-download the whole card); fetch timeouts in the web UI (long downloads/exports).
- `--emu` LV shots without a file (6/20) were all the 400 ms half press vs contrast AF (focus priority), fixed on `lv-af-shot`; the OSD+JPEG feed flags (79) were not a cause, although merge 59121aa says so (its UI fix is still right: the feed now follows the frame's GUI mode).
- Note: the running Studio on 8732 serves `studio/web` from disk; restart it to get the matching server (else the AF badge can come back on after a shot with AF held).

- [ ] Owner: remove old test leftovers in /tmp (~420 MB RAM): `kp-sess-ss-*`, `kpemu-files-*`, `kpemu-media-*`, old `kp-agent-*`/`kp-modeach-*` (only when no test runs)
- [x] Studio: `/api/state` stays `connected` for up to 20 s while a stopped (SIGSTOP) QEMU or hung camera times out the first call (now `connected:false` after 6 s)
- [x] Studio: the thumb cache key is the camera path only (now the listed size is part of the URL and key)
- [x] QEMU: `camctl_drivefocus` (Studio `/api/focus`, Precision Focus, +5 buttons) logs "drivefocus complete" but `/machine/kp-af pos` never moves (not a QEMU gap: the firmware drives only in live view and only |steps| >= 17 with lens=kaf; `docs/af-loop-model.md` 4.1, check in `tests/test_qemu_lv_af.py`)
- [x] Studio: `/api/focus` outside live view answers `moved:false` + note and leaves `focus_pos` (2026-11-30)
- [x] Studio: focus jobs (stack, pull) outside live view and steps below ~17 (kaf) still do nothing silently: refuse at job start (test_studio_emu's pull runs on the status screen: move it into LV first)
- [ ] QEMU: the `subject` knob (+-2000) cannot reach a lens AF drove to the +-4000 end stop; the AF search then gives up and an LV shot fails
- [x] Studio: a drive the firmware refuses as too small (`result : 1`, below ~17 steps on kaf) still counts in `focus_pos`; a slow focus pull sends such steps every tick and the lens never moves. Check whether the agent's `shell` output carries the `result :` line (else accumulate pull steps to a lens-dependent minimum)
- [ ] QEMU: rerun `test_qemu_liveview` / `test_qemu_wake_liveview` on an idle host at the new 60 Hz VSYNC and note the drop counts (decision #41)
- [x] QEMU: the sensor VSYNC follows the SG the firmware programs (still LV 59.98 Hz as on the KP, was a fixed 30 Hz; `docs/qemu-plan.md` "Sensor VSYNC rate")
- [ ] Run `test_qemu_liveview` and `test_qemu_wake_liveview` on an idle host with the 60 Hz VSYNC (under load average 4-7 MTTCG they fail on 1-4 `Frame Drop by Process` per run; at 30 Hz they also failed, less often; icount: none); if they stay flaky, decide between a lower rate for those tests and a drop tolerance

## Night run 2026-11-30 (owner away, camera unplugged)

- MJPEG: `lv_cap=1` (LV AE max exposure = one VD, also the 200 Hz mode); branch `mjpeg-slots` (rotating Ch0 slots for movie/remote LV and drive modes 0x10..0x17, CP-idle wait, `cpw=`), KP test pending.
- QEMU: the LV stub drops a session's recipes at LV stop (it fed freed buffers: rel_mpl data abort), feeds only bank 0 in still LV like the KP; framesrc replaces the least recently asked frame size; test_qemu_mjpeg checks every frame's content (proven to fail on the old slot guess).
- Studio: MJPEG.KPHB in the card sync, Range reads of any size, AVI player in 8 MB ranges with progress, streamed downloads (clips > 256 MB), AVI first-frame thumbnails, compare skips clips.
- Full suite 84/84 after the QEMU changes.

## Night run 2026-11-29 (owner away, camera unplugged)

- Day 2026-11-29 (owner back): Python level-2 emulator retired (decision #38, shared pieces in `emu/kp/`), IPCU mutual SEND wait fixed, an outside review of the night's work: 4 QEMU, 5 Studio, 3 lv-af-shot, 2 ptp-pri, 3 safe-mode findings fixed or documented; `test_qemu_lvtrack` pressed one MENU too many (lost before the RX113 fix). Then: QEMU tests for B: storage, service modes, timer32, AF-sensor start-up; test_zeroflash on 100% stock main.bin; lvjpeg race fixed; the CC's AF control wait flag set in SoC order (no AF_PWM_OFF_ERROR under host load). Full suite at the end: **84/84** (-j 3).

- Full suite 94/95 at the start (`test_qemu_afhv` was stale since the accelerometer model; fixed). Studio tests after all changes: `test_studio_emu`, `test_qemu_shutter`, `test_qemu_ptp_capture`, unit 77/77, web 76/76.
- Studio: AF/metering from settings 0xa0/0xda (read every 2 s while LV streams); INFO-blink toast; Camera Control re-reads after a reconnect or the camera's own menu; camera.log only for a real camera; SmartSave requeue after restart (same-size images skipped); re-Collect refreshes only our own .json sidecar; RAW+JPEG pair = one annotation record; playback = OSD only.
- An independent review of the day's Studio changes found 9 issues, all fixed (shots run as their own task so a dropped request cannot leave the half press held; 400 ms minimum half press with the readiness wait; Lightroom-edited .xmp in Selects left alone; ...).
- `movie_progressive`: cause found (`docs/movie-progressive.md`); retired on branch `retire-progressive` (KP check below); `./kp e2e mods` skips it on emu-level1.
- All memory pools: stock `shell SYS_mplt` through the agent (no new op).
- QEMU temp dirs no longer leak when a QEMU is killed.
- QEMU answers the CC thermistors from a `temp-c` knob (Studio `--emu` slider); only the thermistor channels, battery detect untouched.
- Viewfinder AF-C runs and tracks in QEMU (branch `qemu-afc`, `tests/test_qemu_afc.py`, `docs/af-loop-model.md` 9); `docs/af-loop-model.md` sections 5..8, dropped by mistake in c03c4ac, are back.
- Lost RX113 presses fixed in the QEMU stub (press held until the DC reads it, lost switch change resent; `press_until` gone). Full suite after that merge: **97/97**.
- Viewfinder AF-C in QEMU (merged qemu-afc): tracks a moving subject (`/machine/kp-af target-speed`), AF hold Off/Low/High measured; both planned AF-C mods checkable by a runtime poke (commands in the AF-C tasks). Full suite after that: **98/98**.
- Full suite after all merges (backlash, review fixes): 97/98 at -j 3, the one (`test_qemu_lv_af`) passes alone 2/2 (load).
- AF.S in QEMU: the drift since e10ba9a is the thermistor's AF temperature term (25 °C now zeroes it; the old A/D 0 read as -39 °C); the hunting after it was the motor model's missing backlash (the CC adds 40 pulses on a reversal): QOM `backlash` 40, +400 now 2 drives -9 (was 4 drives -55), test_qemu_af tolerance 30.
- `./kp` no longer rebuilds the shared QEMU from a worktree whose `ext/` is a link (a worktree test run had swapped another agent's QEMU mid-run).
- `./kp test --no-turbo` at the end: 93/97; the 4 were test bugs, all fixed and rerun green: the KPHB menu tests matched an older `[MENU] open` line and released GREEN+INFO early (9 tests fixed), `test_qemu_log_ring` relied on the CC's `AD-Code 0` error spam; `test_qemu_lvjpeg` passes alone (load).

## Done 2026-11-28 (unattended run)
- [x] Port the AF sensor PH ON->OFF reset to the Python emulator (`emu/soc/stubs/afsensor.py`: SP low at 0x400CE010; pending ADEND edges not cancelled); test_soc_afsensor, lens_dials, liveview pass
- [x] test_qemu_agent and test_qemu_mods run under icount (failed in the full suite under MTTCG on a busy host; 28 CPU hogs reproduced mods; 3 loaded runs of both pass)
- [x] Keep feed flags and pause per WebSocket client (the last tab no longer wins)
- [x] Give the AI a cheaper way to see the camera screen: `GET /api/screen.png` (LV + OSD composed on the server)
- [x] Docs: `no_25min_limit` is 0x7FFFFFFF (~5.96 h), `loader_ram.bin` is 12288 B, `exposure.rs` user mode comment
- [x] Loader hardening (QEMU only): a full slot table refuses loads that need a new block; pool blocks never land on the loader's first copy at 0x48F00000; a failed relocatable load frees its block; the self-copy jumps with `musttail`; build.py rejects odd or out-of-image relocations and a `loader_ram.bin` over 0x3FD0 B (a longer one crashed the boot). Kept by design: 64 KB alignment slack, blocks where code ran
- [x] Studio: luma waveform card (GPU Assist "Wave", key W; NV12 only, empty with LV JPG on)
- [x] FW_SETTING_SYNC: the setter writes both copies, so svc+0x18 readers (fxhold, Studio) do not lag a menu change (`docs/sysparam.md`)
- [x] `qemu view` removes its temp dir and stops QEMU when killed (506 leftover dirs had filled the /tmp tmpfs)
- [x] QEMU movie lever after LV: not a bug, mode 2 is the firmware's ~3 s shooting guide, then movie standby; `test_qemu_movie_start.py` covers both paths
- [x] `[DRAM] 0: A(B)` is Pool 0 free total (A) and largest free block (B): A stays constant across Studio shots, so fragmentation, not a leak (`docs/kp-shots.md`)
- [x] Studio Gallery Exif line (`GET /api/exif`); `kp_usb` stock-PTP fallback takes `C:\KPHB\...` paths
- [x] Studio `--emu`: live-view AF ends in focus (6/6): emu-link runs QEMU single-thread with `-icount shift=auto,sleep=on`, still real time (`docs/af-loop-model.md` 4.1)
- [x] QEMU `LiveViewSvc` data abort at 0x403D907C: the PPU SPI stub skipped the listener's done callback, so PDSP write buffers leaked the 128 KB PPU pool until an allocation gave NULL; fixed in `kp-stub-ppu.c`, `tests/test_qemu_ppu_pool.py` (an emulator bug, not a KP path)
- [x] Camera menu map in QEMU: `docs/menu-map.md`, `tools/menu_walk.py` (17 pages); loader slot-full test `tests/test_qemu_kphb_slots.py`
- [x] KP hang on a PowerHold transition: not reproduced in QEMU at any offset tried (`docs/kp-shots.md`); next is a KP test with the owner (below)
- [x] QEMU: viewer compose ≤ ~30 Hz host time; the AF sensor resets at PH ON->OFF; `test_qemu_viewer_kp` waits on the GUI mode (it raced on the last log line)
- [x] Studio: Gallery shows focus mode / AF point mode / AF defocus from the Pentax MakerNote; own status screen outside LV (HUD layer, GUI mode 1)
- [x] Docs: `usb-live.md` split into `kp-shots.md` (shots, hangs, `[DRAM]`) and `lv-jpeg.md`
- [x] `test_soc_playback`, `test_soc_sdwriter_entry`: since f13976c (real-length timer waits) the CC reads keys from ~1500 ms guest time; disp went in at ~1070 ms and the switch-block check held pins from 1200 ms, so both now wait past 1500 ms
- [x] QEMU status screen shows Tv/Av in P: the gate is power hold + photometry done (0x4104e6e7) + AE ids 0x23/0x24; a `shortcut:` hook at the AE write-out sets photometry done (`docs/qemu-plan.md` Q8, `tests/test_qemu_ae.py`)
- [x] QEMU serves KAF lens ROM bytes 0x13..0x2d (46-byte `kaf:HEX`, `docs/soc.md` "KAF lens ROM", `tests/test_qemu_lens_rom.py`)
- [x] Docs: `Wobbling` states and thresholds (`docs/af.md`), contrast-AF noise floor and the AF unit's FIR (`af-loop-model.md` 4.2), LV AE gain cap and statistics unit (4.3, 4.4); FIR-based H model held back (decision 36)
- [x] Studio `--emu` end to end on MTTCG: feed ~370 fps, AF 6/6, shot OK; full suite 85/86 (mods_each flake under load, below)
- [x] QEMU UART (kp-usio) showed TDRE to a write's first status read too late under MTTCG: the DC spun forever mid-printf (the `--emu` drivefocus hang); `tests/test_qemu_usio.py`
- [x] QEMU live-view AE statistics: the AE settles at ~2x instead of the 256x cap, contrast-AF noise floor ~0.35 % of Y, AF faster and closer (`af-loop-model.md` 4.3, 4.4)
- [x] Python emulator: the DC Log task waits while the CC holds the log-ring lock (the known 0x4074867c data abort, as kp.c)
- [x] `SAVE_NANDFS` runs in the Python emulator: no NAND write before power-off, power-off writes equal a normal one (`docs/developers-mode.md`; owner decides on a KP try)
- [x] No movie-standby pool leak in QEMU: Pool 0 free total constant over LV/movie cycles; the walk into the KPHB slots is the firmware's first-fit pool (`tests/test_qemu_pool_cycles.py`)
- [x] QEMU audio playback at function level (GIC 145 done IRQ, `KP_AUDIODEV` for a real backend); `test_qemu_mods_each` and `test_qemu_status` stable (icount; no turbo)
- [x] Python emulator boot: a timer32 park woken by an interrupt polls again; no `DPU Com Timeout`, mode 1 at 414 ms (was 863), frame 1 at 652 ms (`docs/soc.md`)
- [x] Viewfinder metering follows `/machine scene-ev` (EV 15 -> 1/180 F14 in P); CC accelerometer answered in both emulators, live-view level gauge follows `/machine level` (`tests/test_qemu_level.py`)
- [x] Studio `--emu`: "Emulator scene" card and `POST /api/emu/knob` (scene EV, roll, AF subject) over a second QMP socket of `./kp emu-link`
- [x] Studio UX: toasts for every action, `?` key help from one key table, UI prefs in localStorage (Reset UI in Dev), connection banner with backoff, confirm before KPHB sync and destructive agent commands; status panel like the KP's, fits 1280 px
- [x] Studio: Focus sweep ("Find range" in the stack card): drives `/api/focus` +-range in strides (cap 60 positions), reads the live-view focus map per position, proposes start/step/frames from per-cell peaks (`sweepPlan` in `logic.js`), chart, Cancel returns the focus; demo `?demo&depth` or a running sweep makes the picture's sharpness depend on focus per half (-300 / +200); `ext/screenshots/studio-focus-sweep.png`
- [ ] KP check (owner): Find range on a real macro scene (settle time, step vs the focus map; the feed is kept on while sweeping from the Automation tab)
- [ ] KP check (night run 2026-11-29): Camera Control values follow a change made on the camera's own control panel or menu, and after a battery swap; the INFO toast shows on a metering/AF/drive change; AF/metering chips match the status screen, also in LV
- [ ] Studio: compare the new status panel with the KP's own status screen (owner); read the real shots-left count instead of the ~28 MB estimate
  - Lead (2026-11-29, QEMU): `RemainCounterInformationService` (vtable 0x40e30578, `GetInformation` 0x404f00f4: id 0..1, 4 bytes each at +4 / +8, big-endian) is reached from the static registry: `*(0x41049d84+0x5c)` = a factory (vtable 0x40e2b744), its `+8` = the counter. QEMU: id 0 = 0x23 (35), but the QEMU status screen shows `E000`, so the meaning is unconfirmed. KP check (status screen showing e.g. 1165): `curl -s -X POST -d '{"lines":["peek 0x41049de0"]}' http://127.0.0.1:8732/api/cmd` -> F; `peek F+8` -> C; `peek C+4` -> 4 bytes: does big-endian give the shown count? Then Studio reads it in the status tick
- [x] Studio: HUD (dashed) and OSD (solid) layer buttons both show amber in the left rail (fixed in 12d9929: only the shown layer is amber, HUD waiting for LV has a dot)
- [x] Studio HDR bracketing job and Automation card: exposure compensation is setting 0x2d (Xv code, 64 = 0 EV; `docs/sysparam.md`), set by EV button + rear dial because a setter write does not reach the AE; QEMU 3 frames -2/0/+2 EV in Exif, value restored
- [ ] KP check (owner): Studio HDR job on the real camera (EV button + rear dial path, restore after cancel), and whether the dial needs other timings there
- [x] Studio Gallery: grid and filmstrip tiles use the Pentax MakerNote preview (720x480, ~55 KB instead of 3-12 MB); RAW view develops PEF/DNG on the host (`dcraw_emu`, ~0.4 s)
- [ ] KP: open the Gallery with the new tiles and time it against the old build; try the RAW view on a PEF
- [x] Studio: the RAW view and downloads cache by file name only (`session/NAME`): IMGP0001.PEF from two folders collide (2026-11-28: downloads keyed by the camera path in the session index, session.rs)
- [x] Studio host aids: vectorscope (V), RGB parade (R), focus map (M) and focus peak-hold sparkline; spot meter (U, 2 spots = EV difference), framing guides and aspect masks (G menu), look preview with .cube LUT (K); motion / lightning trap (T, disarmed at load, cooldown, shot limit) and live average ND preview (N)
- [ ] KP check (owner): the host aids on the real live view; trap latency (host + LV transport + release lag) and the shot limit; spot EV against the camera's meter
- [x] Studio: the left rail grew past 1000 px high; tool options in popovers (chevron or right-click), two-column groups, fits 1280x800; status panel 5 columns; trap ROI and live average follow loupe and mirror; test that Studio keys are unique and in the ? help
- [x] Studio: live composite (Lighten) on the live average card with Reset; Gallery side-by-side compare (S) with synced wheel zoom/pan on large previews, rating filter (persisted), arrow keys; left rail: only the shown layer is amber, HUD waiting for live view gets a dot
- [ ] Check the Lighten composite and side-by-side compare on the real camera feed (owner present)
- [ ] Read settings from the shared master `*(svc+0x10)` instead of factory+4's svc+0x18 cache in agent, fxhold and Studio `/api/setting` (6 UserDataService instances, `docs/sysparam.md`); KPHB app change, KP check with the owner
- [x] kp-disp `shm_thread`: wait before reset can lose a wakeup when there is no VSYNC (review note; harmless with VSYNC) (checked 2026-11-29: no lost frame; a kick between the wait's return and the reset is dropped, but the compose runs after the reset and reads the newer registers, and a kick after the reset keeps the event set)
- [x] Studio temperatures: `State.temps` / `temp_level` from the 7 thermistor AD codes (one 14-byte `KPHB_PEEK` every 2 s, `studio/server/src/temp.rs`), top-bar chip coloured by level with a popover, Temp on the status screen, demo temps that rise; Gallery Exif shows the per-shot CameraTemperature (MakerNote 0x0047)
- [ ] KP check (owner, read-only): Studio's temperature chip against the camera's thermometer icon; are the AD codes 10-bit and do they change while idle (CC sampling, `docs/temperature.md`)
- [x] QEMU/Python emulator: answer the CC thermistor A/D (channels 0x12, 2, 3 with DPU mux, 4) from a QOM knob `temp-c` (default 25) so `--emu` shows temperatures; add it to `knob.rs` and the Emulator card (today the CC logs `Temperature AD-Code 0`, Studio shows n/a)

## Tasks
- [ ] Try the backport mods and apps on the real KP one at a time (start with Custom Image looks and crop; AF, SR and astro last)
- [x] KP: boot with the new `patcher.kphb` and check `C:\KPHB\PATCHER.LOG` ends with the `TOTAL` line (no tail of an older log) (2026-11-29 smoke: TOTAL ok=44 err=0)
- [ ] Find why counting UDC ch 3 in the CC's phase-AF drives stops the CC from ending its drive (QEMU counts ch 3 only in DC drives)
- [ ] Check what `MicromotionFocus` from the viewfinder does on the camera (the DC drives without its interrupts; QEMU ignores it)
- [x] Decode the AF unit's high-pass filter and noise table (`FUN_40917174`, `DAT_40917370`) to replace the guessed x 32 gain of the QEMU AF values (`docs/af-loop-model.md` 4.2: shot-noise floor formula and table, FIR taps 16 32 0 -32 -16, 12-bit luma)
- [ ] Review and apply `ext/af-hpf.patch` (AF values through the decoded FIR, x 8 per pixel instead of x 32; both AF tests pass, 8/8 in focus)
- [ ] Decode the AF unit's IIR registers (`AFIIRHBA/B` 0x3921 / 0xe978, `AFIIRVB`) and `AFHSCTL` = 1, and the FIR taps' fixed-point scale, to settle the remaining [G] of the H and V scale
- [x] Find why QEMU live view runs at AF gain 0x200000 (256x, `ContrastAfService+0x3ed4`), which puts the contrast noise floor at ~4 % of Y (`docs/af-loop-model.md` 4.3: LV AE gain cap; no PrePro AE statistics in QEMU)
- [x] Check in QEMU that `AutoExposureService::vfunc_5` runs and its AE grid (`+0xc10`) meters dark, and log `LVAeAfAwb+0x6870` per frame (`docs/af-loop-model.md` 4.4: runs every 5..6 frames, gain at the cap from frame 20)
- [x] Feed the PW6 AE/AWB buffer (`recipe+0x54`, 5 w u32 per row: Y sums, then {N, R, G, B} per cell) with exposure-scaled luma from `kp-stub-liveview.c` `ae_stats()` and rerun the AF tests; fallback the `shortcut:` gain 1x hook at `FUN_409b311c` (`docs/af-loop-model.md` 4.4: buffer of LVA+0x6ac8 at `FUN_4057e72c`, LV gain settles at 2.07x, `on_display` force removed, LV AF -6/+6 pulses after 1.8/1.5 s)
- [ ] Calibrate `ae_stats` K (`ae-k`) against a KP live-view gain for a known scene (with the owner), and give the cells colour (R, G, B from the frame) if AWB matters

- [x] Level 2: further performance optimization for interactive `soc view` (after key implementations: CC spin loops, LCD PNG encode/polling overhead, quantum tuning) (retired with the Python emulator, decision #38)
- [x] Level 2: find why the CC needs 947 ms to answer command 0x7100: obsolete, no 0x7100 (or 0x7304) in today's no-lens or KAF boots; the slow answers now are 0x7C00/0x7E00 (`docs/soc.md` "Boot IPCU timeline")
- [x] Level 2: CC inputs left (PPU comm, 0xD0004008 switch poll, accelerometer): analysed, split below (`docs/soc.md` "CC inputs left")
- [x] Level 2: answer the CC accelerometer (MMA8452Q, I2C 0x1C) in Python and QEMU, gravity knob `level`, tests `test_soc_level` / `test_qemu_level`; the live-view level gauge follows the knob (`docs/soc.md` "Accelerometer: model")
- [ ] Level 2: trace the DC path from CC block 10 (0x413009C0) to the level gauge and the source of the CC's 45 degree sensor rotation (`docs/soc.md` "Accelerometer: model") (on QEMU now: the Python emulator was retired, decision #38)
- [ ] Level 2: CC PPU comm: AF rows from PPU 0x110000 / 0x128000 (protocol done in both, data zero; part of the AF.S pixel-data task below) (on QEMU now: the Python emulator was retired, decision #38)
- [ ] Level 2: 0xD0004008 bits 2..4 (`FUN_4003fac4` ch 2..0): find their meaning (low value; bits 0/1 done in both) (on QEMU now: the Python emulator was retired, decision #38)
- [ ] Level 2: AF.S focus OK: AF motor encoder pulses (`AfMotor::OnInterrupt`; the CC spins in `AfMotor::SetStartPwmDrive`) and AF-sensor pixel data with a converging phase difference (on QEMU now: the Python emulator was retired, decision #38)
- [x] QEMU viewfinder metering: find the status screen's gate for the Tv/Av boxes in P (forcing the AE info flags changed nothing; `docs/qemu-plan.md` Q8)
- [x] QEMU viewfinder metering: check power hold, photometry-done byte 0x4104e6e7 and AE bits after a half press in P, then add the 0x409108f0 `shortcut:` hook (`docs/qemu-plan.md` Q8)
- [x] QEMU status screen in P shows Tv/Av: `shortcut:` hook at 0x409108f0 sets photometry done in power hold, `tests/test_qemu_ae.py` (Q8)
- [x] QEMU viewfinder metering: scene EV knob (QOM `/machine scene-ev`, default 10) so Bv follows the scene: `shortcut:` at the AE program's read of the photometry Bv, AE id 0x2b (Q8, `tests/test_qemu_ae.py`)
- [ ] QEMU viewfinder metering: model the AE sensor itself (pattern, light colour) when needed (Q8)
- [x] Level 2: trace the no-lens boot race (0xA001 vs the 200 ms wait on flag 0x4c): gone, the wait (`FUN_406cfab0`, data 0x2600) ends within 0.4 ms, 0xA001 comes after mode 1; frame 1 is at 1268 ms (`docs/soc.md` "Boot IPCU timeline")
- [x] Level 2: let a core woken from a `timer32` park by an interrupt re-check its loop (reset `spins`), so the CC's ack wait `FUN_400af08c` ends at the IPCU ack; removes 4-5 `DPU Com Timeout`s, ~500 ms of the no-lens boot (`docs/soc.md` "Boot IPCU timeline"); done: no timeouts, mode 1 at 414 ms and frame 1 at 652 ms with and without a lens
- [ ] Give USIO a per-channel CSIO slave hook and turn the CC port chip into a real slave
- [ ] Confirm on a real KP that the movie menu has no star-quality line (photo of menu or settings dump, array index 0x6d)
- [x] Spot-check `Class::vfunc_N` names in the emulator for a few classes
- [x] Decode the control-panel item enum and menu line tables to name popups 32..73 and dialogs 92..189 (`docs/gui-modes.md`: all but 127)
- [x] Read the run-time custom-menu line table (`0x41023914`, 25 x 0x20) to map the Custom 1..4 lines to 186/187/189 arguments
- [x] QEMU: make the viewfinder AF-C loop checkable: `tests/test_qemu_afc.py` (AF.C and Hold AF Status 0xa9 through the agent, subject `target-speed`, motor pulses in the moving-object drive, line data latched per integration; `docs/af-loop-model.md` 9)
- [ ] Write AF-C mods (motion threshold W+10, AF hold High 2000 ms): needs the owner (decision #23); the QEMU check of each is below
  - W+10: `.venv/bin/python -I tests/test_qemu_afc.py --poke 40085404:e283500f:e283500a` (`docs/af.md` patch 1): "smallest step with most blocks moving" goes 55 -> 50 pulses (+50: 4 % -> 100 %); the ramps must stay inside the stock limits (mean <= 80, max <= 250 pulses; measured 31.5 / 39.0 and 177 / 186). On the KP: the burst test of `docs/af.md`.
  - High 2000 ms: `--poke 40085114:030014b0:030017d0` (patch 2): level 3 waits ~2019 ms before the first drive (stock ~1215, field 2000), levels 0 and 1 unchanged (~10, ~415 ms).
- [x] Re-run `tools/af_sweep.py` and the AF.S profile table (2026-11-29, `docs/af-loop-model.md` 7 and 8 refreshed at temp-c 25). The drift (+400: +10 after 1 drive -> -55 after 4) is from e10ba9a, the temp-c hook after all: not through the A/D channels of AF but through the thermistor's AF temperature term (`FUN_40098358`, zero at 25 °C); the old A/D code 0 read as -39 °C. Kept: 25 °C is the faithful input.
- [x] Find why AF.S at 25 °C hunts on +100 / +400 pulses (first drive on the stub's zero, then -49, +12, -55; 4 drives): an emulator artefact, the model had no lens play while the CC adds a 40-pulse backlash term to every reversal drive (`AfPulse+0xf8`); `kp-af` `backlash` 40 now: +400 in 2 drives, -9 pulses, 241 ms (`docs/af-loop-model.md` 7)
- [ ] QEMU: give the AF sensor stub a per-block shift factor: the selected block 12 converts at twice the defocus per shift near focus (+400: first drive planned at 777 pulses), trace its block modes first (`docs/af-loop-model.md` 7, "Second model gap")
- [ ] QEMU AF-C: a subject in one block (per-block shift in `kp-stub-afsensor.c`) to exercise the block selection and the hold to another block
- [ ] Find the per-block factor that puts the AF-C motion flip at ~37 units (1.6 x the threshold 23, `docs/af-loop-model.md` 9)
- [ ] KP (owner): EV button state (docs/sysparam.md "Exposure compensation"): in Tv press EV + front dial, release, then turn the rear dial alone: does EV move, and is the next EV + rear dial press ignored, as in QEMU?
- [ ] KP (owner): measure the body AF motor speed (pulses/s at full duty) to set `rmax`; it sets the overshoot of the AF-C moving-object drive in QEMU
- [x] Name the `Wobbling` states and thresholds (from code only, `docs/af.md` "`Wobbling` states and thresholds")
- [x] Trace where the `Wobbling` engine bit (0x820b bit 2) comes from: the lens's own reply, screw-drive lenses always classic (`docs/soc.md` "KAF lens ROM")
- [ ] Find which in-lens-motor lenses set 0x820b bit 2 (PLM / newer DC likely): needs the 0x8205/0x8223/0x820b replies of real lenses
- [x] Note in `docs/mods.md` that `movie_af_wobble` (1275.0) only affects classic-wobble lenses; the scan-engine step is 0.012 at 0x40921cc4
- [ ] QEMU: run movie AF-C with a scan-engine lens and log +0x1ad, +0xed4 and +0xd0/+0xda per frame to check the state table (needs `kp-afcaf` contrast values)
- [ ] QEMU: break on 0x40922d70 and 0x40922874 during movie AF to confirm they are dead code
- [x] Explain the scan-engine +0xde = 12: a speed factor (12 × 40.0 = 480 minimum fast-drive speed), not a step cap; the 0.012 × F × K step is uncapped
- [ ] Owner: decide whether to flash a first, minimal mod (e.g. ×1.5 bitrate) after reviewing `docs/mods.md` (after a recovery path, decision #24)
- [ ] Trace the card files (`SYSPARAM.TXT`, `NANDFS.IMG`, ...): the agent was stopped by Opus safeguards on 2026-11-25; owner decides how to continue
- [ ] Search other Milbeaut projects (FujiMod etc.) for the `FUJITSU!` NAND boot header
- [ ] Owner: decide whether to build movie recording in QEMU (`docs/movie-qemu-plan.md`: a `kp-h264` device at 0xD0010000 plus an x264 stream source; stages S0..S7, about 10–14 agent-days; the MOV muxer and file writes already run as firmware code); S0 and S1a done on 2026-11-27 (REC reaches BootH264Codec), the next step is the codec model
- [x] QEMU: find which movie-standby blocks the emulator never frees, so LV after movie allocates over the KPHB slots 0x48000000..0x49C00000 and hangs (`docs/stage4-stage6.md`; the real KP is fine, 4 cycles checked). None: Pool 0 free total is constant over LV/movie cycles; the walk down is the firmware's first-fit pool (seen with agent lever holds, matches the KP overwrite), `tests/test_qemu_pool_cycles.py`
- [ ] Reserve the KPHB slots in Pool 0 at boot (hardening: nothing keeps the firmware from handing them out under heavy pool use)
- [ ] Measure the lowest IMAGE-pool address during movie recording in QEMU (the free-RAM proof covers live view and stills only; KPHB app slots are 0x48000000..0x49C00000); REC start measured 2026-11-27: lowest 0x5B6E9800, re-confirmed 2026-11-28 with the fixed probe (`docs/stage4-stage6.md`); remeasure once the encoder runs (S1 step 3)
- [ ] Owner: find what resets the camera / loses the shot after changing a setting in P-mode live view (bisect: histogram off, Mods off one by one, startup.ttl off = debug mode only)
- [ ] Check on the KP: Doom with 43 ms buffers and the DMA kick (0x4055f584) has no gaps (SOUND.LOG kicks/stalls); QEMU now gives starts=1 kicks=0 stalls=0 with done ~= play ms / 43, so any KP kicks or stalls are a real IRQ-vs-next-buffer race (the KP stall had next set and drv+0x5e 1), not the emulator's
- [ ] Doom music (MUS -> OPL) if wanted
- [x] QEMU audio play: `kp-stub-audio.c` hooks 0x4055ee40 (src r1, bytes r2), writes a QEMU voice (`-audiodev none,id=kp` by default, `KP_AUDIODEV=pipewire|pa|alsa` to hear it), raises GIC 145 (0x91) after bytes/192000 s; `test_qemu_launcher.py` checks Doom plays and the queue drains (done counter). Open: `- [ ]` below
- [x] Find why Doom stalls ~400 ms after every 4 buffers in QEMU: the HDMAC stop status read 0 (unimplemented), and `AudioDriver::OnInterrupt` ignores a play IRQ without 0x50000, so only Doom's kick and watchdog moved the queue. `kp-stub-audio.c` taps 0x4036df48 with "normal end"; SOUND.LOG now done=41 starts=1 kicks=0 stalls=0, asserted in `test_qemu_launcher.py` (`docs/movie-qemu-plan.md` Blocker 1)
- [ ] Owner earlier: "mods stopped working" after a Mods-tab save (the card's files boot fine on QEMU: patcher 22 ok) and no histogram in live view (it must be started from the menu after every power-on); recheck
- [ ] Test eye AF on the KP: AF area = face detection in live view, `eye_af_side` 1 and 2, which physical eye is which
- [ ] Eye frame on the LCD and "always the eye" with a guard (code cave or app); eye AF in movie AF-C
- [ ] Focus bracketing / scripts tab in the launcher (`camctl_drivefocus`, `rlsdrv_rls` and other shell commands from `C:\script\*.TTL`)
- [ ] Owner: pick a launcher hotkey the stock GUI ignores (GREEN+INFO opens the control panel; candidates AF/AE-L, AF, AF-mode button)
- [ ] Check on the KP: menu Info tab no longer flickers, `[MENU] close (OSD1 taken back N times)`, Mods tab save + restart
- [ ] Owner: take one JPEG/PEF per lens on the KP (lens ROM is in MakerNote tag 0x207 from byte 16, 0x00..0x2d; soc.md "KAF lens ROM")
- [x] KP: check the lens ROM offset on a real photo (two KP photos in `ext/`: byte 16, the id 0x13 at byte 35 matches `LensType`): copy one JPEG from the card, run `.venv/bin/python -I -c "from emu.kp.keys import photo_lens_rom; print(photo_lens_rom('IMGP0001.JPG').hex())"` and compare with `exiftool -LensInfo5 -b`; QEMU shots have the ROM at byte 16 of tag 0x207, not 20
- [x] Find who reads KAF2/3 lens ROM bytes 0x13..0x2d: CC `FUN_400bae7c` via `FUN_400ba930`/`FUN_400ba904` (soc.md "KAF lens ROM")
- [x] Serve lens ROM 0x13..0x2d: hook `FUN_400ba864`, 46-byte `kaf:HEX` from tag 0x207 bytes 16..61 (soc.md "KAF lens ROM", `tests/test_qemu_lens_rom.py`)
- [ ] Serve lens ROM tag bytes 64..127 (the `this+0x114` block, `FUN_400ba5cc`) and check the lens-motor path (command 0x8922) with a state 0x3018 lens
- Warning: never press OK on Development Menu5 `LENS CPU FWUP` (flashes the lens CPU, no product check); DAT SD/CAMERA lines are empty in fw 1.31
- [ ] Use the real `NAND_B0.BIN` (62/64 pages, rc=-7) for the recovery plan: PAR values and the first-stage loader
- [ ] Owner: decide whether to flash the Doom build after the recovery path is verified
- [ ] Compare Samsung NX mini (M7MU) `sdram_param`/`nand_param` with our PAR layouts
- [ ] Read stubby's `SD.DAT` format and what the M8M ROM loads from the card
- [ ] Read qemu-expeed and the Z6 II Doom loader; reuse what fits stage 6 and the L2 emulator
- [ ] Model USIO SCR.TBIE (bit 2) in the TX irq and UPCL / FCR FCL2 clearing the RX FIFO count if a driver needs them (Python and QEMU)
- [ ] Map GIC ids for USIO channels 0..4 if the firmware uses interrupt-driven output there
- [x] Find how the mode-set file `C:\%08ld.%03ld` is read and the Developers menu entered (`SAVE_NANDFS` dumps NAND sectors to `C:\NANDFS.IMG`: a possible stock read-only dump path) (developers-mode.md: static read-only verdict, DANGEROUS list)
- [ ] Owner: decide whether to try a `[SAVE_NANDFS]`-only card on the KP (door-open cold boot; read-only by static check and in the emulator, not on hardware)
- [x] Fix the NAND geometry stub (+0x48 = sectors per page) so `SAVE_NANDFS` runs in the emulator (`tests/test_soc_save_nandfs.py`: no NAND write before the power-off, the power-off writes as a normal one; developers-mode.md)
- [x] Add a `door-open` property to `kp-keys.c` and port `test_soc_save_nandfs.py` to QEMU (`tests/test_qemu_save_nandfs.py`; `-machine kp,flash=FILE` added; developers-mode.md)
- [ ] Plan the QEMU + Rust level-2 emulator (decision #27) from a recon of qemu-expeed and QEMU's Rust device support
- [ ] Drop `emu/soc/kp_rear.jpg` from history (commit 83a45d5) before any public push
- [x] Move the local, git-ignored `emu/soc/kp_rear.jpg` to `emu/kp/kp_rear.jpg` in the main checkout (Studio's KP Body tab and `qemu view` look there now)
- [ ] QEMU test for the CC AF-sensor start-up: M100 found, no AF errors for 300 ms, no lens and KAF (was test_soc_afsensor; needs the CC's cc_Log lines on QEMU)
  - partly done: `tests/test_qemu_afsensor.py` (3 s): M100 start-up OK on both lens settings, no errors for 300 ms without a lens; with `kaf` QEMU logs AF_SENSOR_READ_ERROR + INT1 dump (~237 ms after M100 OK) and VMS_CHANGE_TIME_OVER_ERROR, which the Python model did not, so the strict check stays open until that is understood
- [x] QEMU test for the service modes: Debug tab Mode 91 and modes 182..185 after DEBUG_MODE via 00078380.581 + DEVELOP.MOD (was test_soc_service_modes) -> `tests/test_qemu_service_modes.py` (27 s)
- [x] QEMU test for `B:\` storage: a byte of res/B/Mode.bin (128 bytes) and of res/B/LogData.bin reaches the firmware (was test_soc_storage) -> `tests/test_qemu_storage.py` (3 s; the contents are found in guest RAM)
- [x] QEMU test for timer32: periodic IRQ, one-shot underflow without interrupt, the busy-wait skip (was test_soc_timer32; qtest on kp-timer32) -> `tests/test_qemu_timer32.py` (<1 s; a guest program, no qtest in the build; the busy-wait skip does not exist in QEMU)
- [x] test_zeroflash: enable SCRIPT_EN_MODE through DEVELOP.MOD and `-machine kp,flash=` instead of patching main.bin (was its Python step 1; done: stock main.bin, door open, CAMERA_MODE sector 0x1108; without that boot the loader does not run)
- [x] Find why `test_qemu_lvjpeg` fails about 1 run in 3 with the old and the new IPCU ("no frame without vendor mode", or the 0x1016 SetDevicePropValue answer), alone too: two causes. (1) Test race: a frame post (it resets the vendor flag over the emulator link) landed between the flag poke and the 0x1016 LV stop, answer 0x2017 (seen 1 in 19 stops); the test now waits until a frame is held (`PtpFileService`+0x318), when no post can come. (2) Host load (load average 30+ from other sessions, or 24 busy loops): the CC's 1 ms `AfSensor::WaitAfCpControl` wait times out (`AF_PWM_OFF_ERROR` + assertion), the mode change it was in stops, and remote LV never sends a frame (or lever LV never starts). Every "no frame" failure had that assertion; none at 12 busy loops on a quiet host. Not fixed: the test names it in its failure message (lv-jpeg.md)
- [x] Decide whether QEMU should stretch the CC's 1 ms `WaitAfCpControl` wait (0x4009966c) so that host load cannot abort a mode change: no stretch needed. The wait is 1000 ms; under load the DC's 0xa0/0x0f answer came before the CC set its wait flag (a send-then-set order) and was lost. `kp-stub-afsensor.c` sets the flag before the send (qemu-plan.md "CC AF control answer"); test_qemu_lvjpeg at 24 busy loops 5/8 failed before, 1/8 after, 0 timeouts
- [ ] Find why lever LV (`hold live`) sometimes does not start within 8 s in test_qemu_lvjpeg at 24 busy loops (1 of 8 runs on either build, no AF_PWM_OFF_ERROR in the log); 2026-11-30 after the LV stub recipe fix: still 1 of 12

- [x] MJPEG: write the measured capture fps into the AVI header, not the preset's target (KP clips play 2.4-4.8x slow; docs/mjpeg-video.md "First KP test") (branch `mjpeg-fast`; slow-mo keeps `slowmo_out_fps`, `cap=` in the log)
- [x] MJPEG: recording loop like the Studio feed: asynchronous `JpegCodecPipeService` jobs, SD writes in their own task with a frame ring (stalls up to 86 ms), wait on the frame instead of 1 ms polling; goal 60 fps at 720p (branch `mjpeg-fast`: writer task behind a 4-block ring, capture at priority 10, codec overlapped through `EncodeProcess`'s own callback; the mailbox job is the agent's slower 3-pass fallback, not used; still 1 ms vsync polling: docs/mjpeg-video.md "Throughput rework")
- [x] MJPEG: RAM burst for slow motion (`burst_s`, default 3 s on presets 6..9, IMAGE pool block with a 64 MB margin, then written with a progress HUD; branch `mjpeg-fast`)
- [x] KP (owner): `mjpeg-fast` test plan (docs/mjpeg-video.md "KP test plan for the rework"): 1080p60 and 720p streaming rates, `drop`/`fail`/`sub`/`max` fields, bursts with time, shutter and lever stops, a still shot after a big burst (passed 2026-11-29: docs/mjpeg-video.md "KP test of the rework")
- [x] MJPEG: preset 6 (720p100) runs at the sensor's 50 Hz on the KP (`vd/s*10=500`), not 100 Hz: find why the still-LV sync redirect does not reach 100 Hz (lv-sensor-modes) (2026-11-30: LV AE exposure over one frame, svr>=1; real 99.5 fps when svr=0)
- [x] MJPEG: keep 100/150 Hz in dim light: cap the LV exposure to one frame (`lv_cap=1`: LVA+0x6810 = one VD; QEMU only)
- [ ] QEMU: model the ColorProcess write unit (0x20061200: YWCTL, YWBANK, Ch0 banks) so rotating recipes can be tested: tried 2026-11-30 as plain storage plus feeding only YWBANK's Ch0 bank; QEMU's firmware never rewrites YWBANK per frame (stays 0x00000F11, the per-frame `FUN_409575D4` path does not run under the stub), so the model needs that path first; reverted
- [ ] KP (owner): branch `mjpeg-slots` (JPEG quality up to 1000 = IJG Q100 with the firmware's size model: frames near target, check `enc=`/`drop=`/`wmax=` and the picture; rotating Ch0 slots, docs/mjpeg-video.md "Rotating slots" on that branch): preset 4 (1080p50 True) and 8 (200 Hz) with `pink=0` and distinct frames, a movie-standby clip without duplicates or tears, `cpw=` small with `to0`; on emu-level1 presets 4 and 8 read slot 0 and are expected to give ~3/4 pink frames
- [ ] KP (owner): `lv_cap=1` on presets 6 and 7 in the dim room (svr, vd/s, cap=; docs/mjpeg-video.md "LV exposure cap"), then 200 Hz (preset 8)
- [x] MJPEG (blocker): many KP frames are pink (NV12 never written, all 0xFF) or noise, alternating with good ones in every clip since the first test: `get_lv_frame_src` takes slot (ring idx + 2) & 3 of lvbm+0x4C, an unverified guess (QEMU fills every slot, so it cannot catch it); find the buffer of the last completed frame (Studio's LCD_MAIN feed is always right). The 100 Hz clip MJP_0031 has no good frame sampled
- [x] KP (owner): MJPEG slot-0 fix: record presets 5 and 6 (still LV), expect `pink=0` and real pictures; read the `yw` line (Ch0 bank registers vs slots)
- [ ] QEMU: `kp-stub-liveview.c` fills all 4 ring banks; in still LV (recipe+0x440) fill only bank 0 like the KP, and let test_qemu_mjpeg check frame content, so a wrong slot shows up in QEMU (full suite after: movie tests read the banks too)
- [x] KP (owner): MJPEG 100 Hz E1: presets 5 and 6, each at ISO 3200 1/400 s and ISO 100 bright 1/2000 s; read the `lvae` lines (docs/mjpeg-video.md "Why still LV tops out at 50/s")
- [ ] Studio (owner): check the gallery's MJPEG folder and the .AVI/.MOV players in a browser on the real card (merged untested end to end)
- [x] Studio: clips over 256 MB (`MAX_FILE`) do not open; the AVI player fetches the whole file first (Range reads of any size now; the player reads 8 MB ranges with progress)
- [x] Studio: downloading a clip over 256 MB is still refused (`read_all`); stream it to the session file instead (16 MB pieces, the .part removed on error)
- [ ] KP (owner): Studio gallery: play a clip over 256 MB (1080p60 ~60 s) and watch the loading %; the MJPEG folder's tiles show each clip's first frame (`/api/thumb` reads 2 MB)
- [x] Merge `mjpeg-fast` into emu-level1 (KP test passed; mjpeg, kphb_build, quick green; launcher failed once at -j 4 under load waiting 5 s for "New Mode Id 1", green alone)
- [ ] MJPEG: wait on an LV vsync event instead of polling the counter with `sleep_ms(1)` (find the event flag the LV task sets per frame)
- [x] QEMU: `kp-stub-liveview.c` fills every recipe seen since boot, also those of ended LV sessions whose buffers the pool has handed out again (it overwrote the MJPEG ring); drop a recipe at LV stop, then let `test_qemu_mjpeg.py` run in one boot
- [ ] MJPEG: find why some clips encode at 75-89 ms/frame (4-6 fps) while others take 8-9 ms (candidates from the code and the new `enc/max/sub/fail` log fields: docs/mjpeg-video.md "Throughput rework"; read them in the KP test)
- [x] MJPEG: find where still LV picks the sensor drive mode (the 0x406795CC patch leaves the LV vsync at 59.8/s) and why eDebugLiveViewMode=6 does not give 3000x2000 on the KP
- [ ] KP (owner): run the 5 steps of mjpeg-video.md "Sensor drive modes in still LV" with the `lv-sensor-modes` MJPEG.KPHB and copy the `[MJPEG] sensor` lines of MJPEG.LOG into that doc
- [ ] If the KP diag shows `hd=540 vd=1334` but `vd/s*10` stays ~600: trace how the SG shadow (`ssd+0x90`, `FUN_409fceac`/`FUN_409fbc84`) reaches the hardware
- [ ] Find who sets `ssd+0x94` (SSD vfunc +0x34, the VD scale of sync 0xE..0x11) and compare with the KP's value
- [ ] If 100 Hz runs on the KP: check LV for "Frame Drop by Process" and whether AE lengthens the VD (`FUN_409fa27c`) at shutter times over 10 ms

### Emulator as a test tool (plan 2026-11-26)

Goal: check a mod or app on QEMU before it goes on the card, with the camera's own data instead of guesses.
Reads from the camera go through zero-flash KPHB apps that only read RAM/registers and write `C:\KPHB\*.LOG`/`.BIN`.

- [ ] Owner: shoot the test set with stock functions (files go to `camera-backup/shots/`, never committed): per lens 1 JPEG+PEF (zooms at both ends, aperture wide and stopped down, near and far focus); a face in LV face AF (`eye_af_side` 1 and 2); a 10-20 s LV movie with a face, a bright window and fine detail, with sound; phone photos of the LCD with the histogram, the menu and the debug dot
- [ ] USB PTP read-only client: decode the Pentax vendor opcodes (`PtpPackageBuilder::CreatePtpOperations` 0x40a088ac) and use `GetAllCondition` (state + lens), `GetLiveViewFrameData` (LV frames for `kp-framesrc`), later `FocusControl`/`InitiatePentaxCapture` for scripted KP runs; never send FormatStore, DeleteObject, SendObject, SetDevicePropValue, PentaxShutdown, InvokeCameraTask or PtpGeneralCommand before they are decoded
- [ ] Compare AE and AWB of a QEMU shot and of live view with and without `--adjust` (code that reads the calibration)
- [ ] Add `B:\Mode.bin` and flash record 0x70 from `KBnnn.ADJ` to `--adjust` if a test needs them
- [ ] Stage 1: sync the proto v2 agent to the KP, power-cycle, run `./kp usb bench-feed` (flags 0x1, 0xf) and compare with stock `GetLiveViewFrameData` 0x9006; record the numbers in `docs/usb-live.md`
- [ ] KP: `shell camctl_setcammode 6`, then `0`; check GUI mode 14 and back to 1, and note what the LCD shows in mode 14
- [x] Agent: JPEG live-view op (store on, `camctl_setcammode 6`, read `FUN_409ec18c`/`FUN_409ec1a0`, release `FUN_409ec1b4`), then measure FPS and frame size on the KP (on hold: in QEMU mode 14 turns the LCD's LV layer off and ignores MENU/INFO, so the camera is not usable meanwhile) (superseded 2026-11-26: the agent encodes LV with JpegCodecPipeService in lever LV, ~60 fps / 28 KB on the KP, `docs/lv-jpeg.md`)
- [x] KP: `./kp usb bench-feed --flags 0x1` and `--flags 0x1 --half` in live view, and with 0xf; record FPS and ms/frame in `docs/usb-live.md` (superseded: HW JPEG LV is the default, 60 fps measured on the KP 2026-11-29)
- [x] Studio: make `LV ½` the default on USB if the KP numbers show it faster (superseded: HW JPEG is the default)
- [x] Decide whether to put ExtTransferSvc/ExtOprationSvc back to 22/18 when the feed stops (now 15 until power-off; stock PTP downloads then also run above the GUI) (2026-11-30: yes, after 3 s without a frame; branch `ptp-pri-restore`, test_qemu_agent_diag/agent/studio_emu pass)
- [ ] KP (owner): branch `ptp-pri-restore`: Studio feed on, then switch to Library (feed paused): after 3 s `[AGENT] feed idle: PTP tasks back to stock priorities` in camera.log; a large RAW download then leaves the camera's own menu responsive; back to Capture: the feed reaches 60 fps again
- [ ] KP: watch for back-LCD stutter or GUI lag while Studio streams with the boosted PTP tasks
- [ ] Research: an agent encode job through the LV JPEG queue (`FUN_4067145c(lvs, 4, ...)`) with its own reply object, encoding the LCD's LV plane; first check how it shares the codec with a still capture
- [ ] KP: check whether the GUI comes back after vendor mode off without `camctl_setcammode 0` (in QEMU it stays in mode 0)
- [ ] Check on the KP that OSD layers are cleared to `0x01000000` as in QEMU (else KPHB_FRAME RLE falls back to raw)
- [ ] Agent: `shell` capture without moving the shared UART ring counters (printf hook or own buffer), so serial logs from other tasks are not lost (no clean way without a hook found; needs the ring's TX drain traced, `docs/usb-live.md` "Agent guards")
- [x] `kp_usb`: stock-PTP `get`/`put` fallback accepts `C:\KPHB\...` paths (`stock_key`; A:/E: are refused with a hint to start the agent)
- [x] KP: try `shoot --tether` on the full path (`remote on` with P4 = 1, `InitiatePentaxCapture (0, 2, 0, 0)`, then always `TerminatePentaxCapture (1)`), as `docs/ptp-vendor-ops.md` suggests; then change `kp_usb` (dropped 2026-11-29: QEMU shows 0x9001 vendor mode blanks the LCD, kills keys and leaves GUI mode 0; `docs/ptp-vendor-ops.md`)
- [ ] Name the GetAllCondition words by diffing dumps taken while turning one dial at a time (`./kp usb condition -o`)
- [ ] Write a `fwlog` KPHB app: copy the firmware's `Log()` output (ring buffer or a hook) to `C:\KPHB\FW.LOG`, so KP runs can be diffed against QEMU logs (also the way to catch the P-mode live-view reset)
- [ ] Write a `snap` KPHB app: on a key, save the task list, LCD/OSD layer registers, AudioDriver/AudioService structs and GIC enable/pending bits to the card; compare with QEMU in the same state
- [ ] Dump the lens ROM from RAM on the KP for every lens (no photo needed), then `--lens file:DUMP` in QEMU (with the tag 0x207 path as a fallback)
- [ ] Record the CC<->lens exchange during AF and aperture moves on the KP, for a lens model that answers like the real lens
- [ ] Save real live-view luma/chroma frames (main layer 0x200C4210) to the card and feed them to `kp-framesrc` (histogram, peaking, eye AF on real content; faces for the detector)
- [ ] Save the camera's settings block so QEMU boots with the owner's settings (P mode, ISO, custom functions) to reproduce bugs
- [ ] Add `./kp app --card DIR` (boot QEMU with an exact copy of the owner's SD card) and a check that prints PATCHER.LOG/SOUND.LOG side by side
- [x] Model audio in QEMU: play side done (0x4055ee40, GIC 145 confirmed by the driver chain running, QEMU audio voice)
- [x] Find the remaining ~1% lost RX113 presses: the DC sends 0x2a00 for both messages and the CC acks, but block byte 12 (0x41300020, written by the CC scan `FUN_400d2220`) stays 0xe4, or the release is lost (key stuck down, the next press has no edge); then drop `Session.press_until`: three host-speed causes (DC SwitchService did not read the block during the press; 0x2a00 lost after the 5 ms IPCU SEND wait; the DC's one-message CoreCommunicationService slot overwritten), fixed in `kp-stub-rx113.c` (hold until the DC reads it, resend a change the block lacks); 12 busy loops 1/300 -> 0/500; `press_until` dropped (`docs/qemu-plan.md` Q3)
- [x] Stop the IPCU SEND wait in `kp-ipcu.c` when the receiver is itself waiting in a SEND (DC and CC wait for each other for the full cap; seen with a 50 ms cap): the second sender does not wait, cap 5 -> 50 ms, no SEND timeouts under 16 busy loops, QOM counters on `/machine/kp-ipcu`, `tests/test_qemu_ipcu.py` (`docs/qemu-plan.md` "IPCU mutual SEND wait")
- [ ] Test `usb_normal` and `eye_af_side` by behaviour, not only the patched words (needs AUTO_TEST_MODE and a cable plug in QEMU, and faces in live view)
- [ ] Run `./kp test --no-turbo` before a merge and at least weekly (turbo starves the firmware a little and can hide or cause timing bugs)
- [x] Find why the movie lever right after a live-view session in QEMU (release `live`, hold `movie`) gives GUI mode 2, not movie standby (mode 3), so a full press does not record; from a fresh boot the movie lever gives mode 3 (`tests/test_qemu_movie_start.py`). Not a fault: mode 2 is the firmware's ~3 s ShootingGuideMode, then mode 3 comes and a full press records (also during the guide); the test now covers live view -> movie (docs/movie-qemu-plan.md, S1a)

### KP Studio web (`studio/web`, Stage 2 of `docs/kp-studio-plan.md`)

Plain ES modules, no build step. `python3 studio/preview.py` then http://127.0.0.1:8787/?demo runs the whole UI on `demo.js` (KFRM feed plus every v2 call); `node --test studio/web/*.test.mjs` (Node 24 no longer takes the folder) checks the KFRM parser, RLE codec and the pure logic in `logic.js` (sharpness, histograms, job validation and estimates, easing, paths). `app.js` = boot + Studio, one module per other tab (`gallery.js`, `auto.js`, `body.js`, `dev.js`), shared helpers in `core.js`.

- [x] Studio `--emu`: live-view contrast AF often ends out of focus under MTTCG (the DC's lens-drive loop starves; tests use icount), so focus priority drops the shot; run the emu-link QEMU under icount or make the drive loop robust (done: emu-link runs `-icount shift=auto,sleep=on`, `docs/af-loop-model.md` 4.1)
- [x] QEMU `kp-disp`: with `shm` set, every LCD vsync (60 Hz) composes the whole screen on the main loop and starves the lens-drive timers under MTTCG (`./kp view` AF ends out of focus); publish at most ~30 Hz or compose only when a layer changed, then measure AF in `./kp view`
- [x] Measure live-view AF in `./kp view` (MTTCG, shm) after the ~30 Hz compose cap (result: 0/10 in focus, emu-link stays icount, `af-loop-model.md` 4.1; the shm path still starves the drive, find why: the lens stops after ~20 pulses) (2026-11-28; `docs/af-loop-model.md` 4.1 has the method); if it ends in focus, `emu-link` could go back to MTTCG for a faster feed
- [x] Studio: hold the half press of `/api/shoot` in live view until contrast AF ends (the search takes 2 to 8 s in QEMU; the 400 ms one is dropped by focus priority); check the time on the real KP first (done on branch `lv-af-shot`, waits for the KP check)
- [x] QEMU: find why MTTCG + shm still starves the lens drive after the 30 Hz cap (0/10; no shm 2/2): each ~4.3 ms compose held the main loop and the BQL (a 4.3 ms busy wait there: 0/4; no compose: 4/4; 200 ms cap: 2/4); kp-disp now composes for shm on its own thread without the BQL: MTTCG + shm 10/10, `emu-link` back on MTTCG (`af-loop-model.md` 4.1)
- [x] Measure Studio `--emu` live-view AF and the feed rate now that emu-link runs MTTCG again: feed ~370 fps, AF 6/6, shot OK (`docs/af-loop-model.md` 4.1)
- [x] Catch a stuck `--emu` guest during `camctl_drivefocus` and dump it: the DC spun in the debug UART byte writer (0x40300ec8), a `kp-usio.c` TDRE race under MTTCG; fixed, `tests/test_qemu_usio.py` (`docs/af-loop-model.md` 4.1)
- [x] Catch a stuck `--emu` guest in mode 2 (ShootingGuide) with no LV and dump it (`pri`, QMP regs); may have been the same UART spin, check with the fixed build (2026-11-30: not reproduced with the `kp-usio.c` fix in 16 `emu-link` + Studio boots, 90 lever entries; taken as the UART spin, `docs/af-loop-model.md` 4.1)
- [x] Make `test_qemu_mods_each` hold under load: icount for its Sessions (decision 35); 4 alone + 2 beside test_qemu_lv_af all pass, ~290 s instead of ~93 s
- [x] QEMU: find the KPHB-caught data abort in `LiveViewSvc` at 0x403D907C (dfar 0, lr 0x4073D6F8), seen twice in Studio `--emu` live-view sessions with AF and `/api/shoot` (MTTCG and icount, the camera went to auto power-off during one). Emulator artefact: `kp-stub-ppu.c` skipped the SPI done callback that frees PDSP write buffers, the PPU pool (128 KB) ran empty after ~25 half presses and `FUN_403d9040` stored to a NULL Alloc_2 result; fixed, `tests/test_qemu_ppu_pool.py` (`docs/qemu-plan.md` Q4)
- [x] Python emulator: `emu/soc/stubs/ppu.py` has the same PPU shortcut (sets the flag, skips the listener callback), so it leaks the PPU pool too; call the callback as `kp-stub-ppu.c` does (tried 2026-11-28: setting r0-r3 from the tap and `blx r3` crashes `test_soc_liveview`, because a block tap is now and then not run, which the old flag-only patch survived; the call must be done in the patched ARM code itself: load slot, listener and vtable from r4)
- [ ] KP check (owner, optional, read-only `kphb_peek`): PPU pool free total (uITRON free list of MemoryPool pool 1, `tests/test_qemu_ppu_pool.py` `free_bytes`) before and after a few Studio LV shots, to rule out a PPU pool leak behind the LV hangs (`docs/usb-live.md`)
- [x] Gallery: the `P` key badge inside the green Pick button is hard to see when Pick is on (2026-11-27 demo screenshot)
- [ ] Run the web UI against `studio/server --demo` and then the real KP (frame parse, OSD cache, input latency)
- [x] Show ratings and EXIF in Gallery: ratings were there; `GET /api/exif` + an Exif box (shutter, aperture, ISO, focal length; read once per file)
- [x] Gallery: show the focus position (Pentax MakerNote) next to the Exif line: FocusMode, AFPointSelected, AFDefocus; AFPointsInFocus (bitfield elsewhere) and FocusRangeIndex (LensData) not decoded
- [ ] Check KP Body key hold and the shutter progress on the real KP (and QEMU via `--emu`)
- [x] Draw Studio's own status screen outside LV from the camera's exposure/settings read-out instead of the camera OSD (a base for an own on-camera UI later)
- [x] Redesign the Studio UI after the owner's reference (2026-11-28): tabs Capture / Library / Automations / Tools (KP Body and Developer as sidebar tabs), tool rail in the left sidebar, serif page headers, collapsible inspector cards and filmstrip tabs saved in the UI prefs, Exposure EV -/+ (steps the Camera card's EV comp); `ext/screenshots/redesign-*.png`
- [x] Studio redesign iteration 2 (owner + review): live view at least as large as before at 1024-1920 px, tools in inspector cards, sidebar as a section list that folds to icons, own logo, Library sections, dark KP Body backdrop, Grid toggle fix
- [x] Studio redesign: owner picks the logo (chose concept 05e, two blades; `studio/web/logo/prism-mark.svg`) and the name Prism Studio (`APP_NAME` in `studio/web/client-logic.js`)
- [x] Studio redesign iteration 4: live view refits on resize, filmstrip as tall as its rows, compact Camera card, review fixes
- [x] Studio redesign iteration 5 (polish): median frame interval for the LV dot, popovers follow scrolls, whole filmstrip rows with balanced spare height, Camera tools reachable when folded
- [x] Studio redesign iteration 3 (review fixes): two-way sidebar toggle, popovers placed by real size, keys open the tool's card, live view fills the height with the filmstrip below, notes in (i) popovers, tidy Library info
- [x] Studio redesign approved by the owner on the demo (2026-11-29), merged into emu-level1
- [ ] Studio redesign: owner check on the real KP feed (Studio on 8732, owner present)
- [x] KP session 2026-11-29: card synced (LOADER.BIN, AGENT, PATCHER updated, read back); Recent refills on reconnect (5a37f73); EV retries the dial (0b1430b, the KP dropped 2 clicks); ISO in Sv is setting 0x2e (cd877d6, found by a settings diff on the KP); LV picture only in live view and movie, raw LV at most 1/s elsewhere (cc93c82, 9cce97e: status screen moved ~20 MB/s); tether on by default (806530c); wake the meter before a shot (93d5fe3: a shot sent while PH was off only woke it)
- [x] Studio shot from meter sleep (PowerHold off): a shot ~1 s after the wake is ignored, ~2 s works; c1385a1 waits 1.5 s (a guess, untested on the KP); find the firmware's readiness signal or move shots to the stock PTP op 0x9011 InitiatePentaxCapture (never run; `docs/ptp-vendor-ops.md`), QEMU first
  - Done on branch `shot-readiness` (merged 2026-11-29): Studio holds the half press and polls the firmware's release gate (`StateInformationService` ph_on / cc_inhibit / lv_af + `ReleaseService`, `docs/kp-shots.md`); 0x9011 rejected (vendor mode blanks the LCD and kills keys, `docs/ptp-vendor-ops.md`)
- [ ] KP check (owner): Studio shot from meter sleep with the readiness poll, OVF with an AF lens (focus priority) and MF, and from LV; note `shot:` lines in `ext/studio-kp.log`
- [x] KP check 2026-11-29: ISO in Sv, EV large -> 0, status screen 100 % OSD cache hit (no LV transfer), the camera's own shot in Recent (the shot from meter sleep stays open above)
- [x] KP: `./kp e2e smoke` after the 2026-11-29 card sync: 6/6 (TOTAL ok=44 err=0, AGENT 0x729C0000, MENU 0x729A0000; exposure read-out confirmed by the owner)
- [x] Studio: say why INFO opens and closes when drive, AF or metering changes (the push; the owner took it for a fault) (a toast on change and the selectors' titles)
- [x] Studio `--demo`: the Library tether switch shows off while the demo tether is on (demo `state()` has no `tether`) (2026-11-29)
- [x] Studio redesign: rename the tabs in `docs/kp-studio-plan.md` and `docs/kp-studio-api.md` (Gallery & Tether = Library, Studio = Capture, KP Body / Dev = Tools)

### KP Studio server (`studio/server`, Stage 2 of `docs/kp-studio-plan.md`)

Rust (axum + nusb). `./kp studio --demo` runs without a camera, `./kp studio` with the KP; `cargo test --manifest-path studio/server/Cargo.toml`. "Run" in Stage 2 of the plan lists what it does.

- [ ] Live test on the KP: `./kp studio`, feed on the proto v1 agent (INFO+PEEK) and on proto v2, unplug/replug, gvfs message, key/dial/focus latency while streaming
- [ ] Shoot with `./kp studio` on the KP, from live view and from the status screen; note file, uptime and GUI modes (the reboot of `7825f62`, `docs/kp-shots.md`)
- [x] Deploy the fixed `AGENT.KPHB`, shoot on the KP with `./kp studio --allow-shoot` (status screen, then live view); check mode 259 -> 4 -> 1, the file, and that the camera's own buttons work after (done 2026-11-26, `docs/kp-shots.md`)
- [ ] Remove the `--allow-shoot` (server) and `--force` (`./kp usb shoot`) gate once the KP shot is clean
- [ ] Check on the KP: `./kp usb do "hold live"` -> 12 (adjust on) -> OK -> 3 stays; `release live` -> 1; then the physical lever works
- [ ] Check on the KP: Studio LV toggle with composition adjust on -> overlay; measure the step per arrow press, the range and which way an arrow moves the picture; set `FRAMING_STEPS_PER_PX`/`FRAMING_MAX_STEPS` in `studio/web/logic.js`
- [ ] Check on the KP which GUI mode is reported during composition adjustment (QEMU says 0 after 12), and that the Studio LV toggle does not switch off there
- [ ] Check on the KP: auto power-off with Studio LV held -> the toggle goes off with the note, and LV on again works
- [ ] Check `dial md 0` (Green/AUTO) on the KP: QEMU turns index 0 into dial code 9 (U4), not AUTO's 3
- [ ] Check on the KP: `dial md 4` -> Av, then turning the physical mode dial takes over (log `dial 0x0e: physical dial moved`); same for `dial sfd 5`
- [ ] Check on the KP: `./kp usb do framebench` (OSD1 / LV Y reads, words vs bursts) and `bench-feed` (flags 0x6, 0x1, 0xf) with the burst + phase-hash agent; record in `docs/usb-live.md`
- [ ] Check on the KP after a shot: `./kp usb do osdstat` on the status screen, to find the layer and rows that make KPHB_FRAME resend ~500 KB every frame
- [ ] KP: shoot from live view in dim light through Studio and count dropped shots: the server holds the half press only 400 ms (`jobs.rs` `SHOT`) and the full press 150 ms, while QEMU's contrast-AF search takes ~950 ms and focus priority drops an early full press; if the KP drops shots too, hold `swr` until the file or GUI mode 259 appears (with branch `lv-af-shot` the half press waits for the AF result: run this check with that branch)
- [x] Check `./kp usb exposure` and the Studio read-out against the KP's status screen and battery icon (battery levels never seen in QEMU, which runs on DC IN) (2026-11-29 smoke: read-out and battery 100 confirmed by the owner)
- [ ] KP: `./kp e2e shoot launcher catcher` and record the report (levers only on the owner's request from now on)
- [ ] KP: `./kp e2e mods`, one mod at a time turned on live (no power cycle); note which ones do nothing live (read at boot) or lag (I-cache); each bug found goes KP -> QEMU repro -> fix (`docs/kp-e2e.md`)
- [ ] KP check: Studio reconnects after it was stopped mid-transfer (likely covered since 4c8636f: 3 failed PTP opens -> USB port reset, 0x201e session-open accepted; reconnects after a battery swap worked on 2026-11-29): stop Studio during a large download, start it again, expect `camera connected` within ~30 s
- [ ] Find what program 3 and the U modes' ISO AUTO look like on the KP (`docs/usb-live.md` "Exposure and battery", not checked)
- [ ] Tether: the camera's own shots are found by listing DCIM every 2 s while the GUI rests; check on the KP that this listing never overlaps a card write

### KP Studio Pro (studio tethering roadmap, owner 2026-11-28)
Goal: turn KP Studio into a daily-driver tethered studio tool on par with Capture One / Hasselblad Phocus / Smart Shooter 5 for flash, portrait and product shoots (workable and testable in `--demo` and `--emu`, no camera needed unless marked `KP:`).

**Cleanup & correctness (do first):**
- [x] Studio temps: fix permuted thermistor names for ids 1/5/6 in `studio/server/src/temp.rs` and `docs/temperature.md`: `DebugService::GetThermistorData` (0x405eff20) reads info ids `7, 12, 9, 10, 11, 13, 8` (= ids `0, 5, 2, 3, 4, 6, 1`) into CSV order `Cis, Sd1, M100, J300, Wifi, Sd2, Ccd`, so `NAMES` for ids `0..6` is `["Cis", "Ccd", "M100", "J300", "Wifi", "Sd1", "Sd2"]` (also update `docs/kp-studio-api.md`)
- [x] Studio `/api/raw.jpg` (`studio/server/src/files.rs`): write to a unique temp file + atomic `rename` (two concurrent requests currently share one `.ppm` and write `out` in place), trim `ext/studio-session/raw/` with a cache cap like `thumbs/`, and guard `len > 0` on Pentax MakerNote previews
- [x] Studio web cleanup: validate `layer`/`tab` allowlists in `restorePrefs()` (`app.js`) so corrupt `localStorage` cannot throw in `querySelector`; guard `getRenderer()` null in `framing.js` `.cube` LUT loader; in `trigger.js` avoid calling `showShots()`/`drawRoi()` on every 60 Hz LV frame when disarmed and check `!avg.acc.count` in `#avg-save`

**P1 — Sessions, naming, XMP and flash-studio workflow:**
- [x] Studio Sessions (`studio/server/src/session.rs` + UI switcher): project-based session folders (`Captures/<sub?>/`, `Selects/`, `Output/`, `Trash/`) under `--sessions-dir` (default `ext/studio-session/`), replacing the flat date folder; fixes the `session/NAME` collision across DCIM folders
- [x] Studio Next Capture Naming: configurable filename token template (`{session}_{sub}_{seq:04}`, tokens `{session}`, `{sub}`, `{date}`, `{seq}`, `{orig}`, `{iso}`, `{lens}`) and quick Look/SKU subfolder switcher applied on tethered download (originals on the card stay untouched) (docs/kp-studio-api.md "Sessions")
- [x] Studio naming: `{lens}` is the focal length (`35mm`); map the Pentax MakerNote LensType code (0x003F) to a lens name (2026-11-30: LensType -> short name via exiftool's table, focal length as fallback)
- [x] Studio XMP sidecars, color tags & notes: write standard `.xmp` sidecars (`xmp:Rating`, `xmp:Label` with 5 colors, Pick/Reject, `dc:description` note) alongside downloaded RAW/JPEG files so Capture One / Lightroom / Darktable read studio culling directly; add color-tag buttons (`6-9`/`0`), per-shot note box and combined filters (stars, color, pick, text) in Gallery
- [x] Studio dual-destination backup / watch-folder (`SmartSave`, `smartsave.rs`, docs/kp-studio-api.md "Sessions"): optional secondary target directory in session settings where every downloaded capture is atomically copied in the background (e.g. external backup drive or Lightroom/Darktable watch folder)
- [x] SmartSave: persist the copy queue across Studio restarts (today it is in memory; re-set the target to re-queue) (2026-11-29: requeued on start and session switch instead of a queue file)
- [x] SmartSave: updated sidecars (`.json` annotations, later `.xmp`) replace their copy in the target atomically instead of getting a `-2` name (2026-11-28, with the Client viewer merge)
- [x] Studio Tether Review ("flash-first") mode + Audio Cues: toggle "Auto-show newest shot" so any new capture (including physical shutter release without LV) immediately opens full-stage with QC overlays; Web Audio cues (toggleable) for shot captured, transfer/AF error, temp warn/stop, and job finished

**P2 — Post-capture QC & Art-Director overlay:**
- [x] Studio Gallery Focus Mask (`F`) & Clipping Warning (`E`) on captured photos: green sharpness-mask overlay (adjustable threshold) and red/blue highlight/shadow clipping overlay rendered over the full preview / `raw.jpg`, plus Space / double-click 1:1 zoom centered on the clicked point
- [x] Studio Gallery Color Readout Pins (RGB + L\*a\*b\*): place 1–4 persistent sample pins on captured photos (carried across incoming shots at the same coordinates) showing `R G B`, `L* a* b*`, `ΔE` vs reference frame and white-background blow-out readout
- [x] Studio Art-Director Overlay: load a local PNG/SVG/JPG layout guide with opacity, scale, X/Y offset and rotation, persisted per session and rendered over both Live View and captured photos in Gallery / Tether Review (`overlay.js`, key `D`; saved in localStorage, `getAdSettings`/`setAdSettings` ready for per-session storage; Gallery side-by-side not covered)
- [x] Studio Next Capture Look & WB Eyedropper: automatically apply a non-destructive preview look (`.cube` LUT / EV / contrast / WB multipliers from a grey-card eyedropper click via `dcraw_emu -r` or WebGL2) to incoming captures and RAW view; preview-quality selector in Gallery (Fast 55 KB / Full Embedded / Host RAW)
- [x] Studio Gallery QC: focus/clipping masks and colour pins read the preview-look image when a look is on; measure the camera's image instead (or say so in the UI)

**P3 — Direct camera control, Client Viewer (`/client`) and exports:**
- [x] Studio direct Camera Control panel: selectors for ISO, WB (+ K1 Kelvin), EV comp, file format (JPEG/PEF/DNG/RAW+), metering, drive, AF mode, plus Camera Presets (`ext/camera-presets/*.json`) and undo (`camctl.rs`, `camera.js`; IDs and verdicts in `docs/sysparam.md` "Camera Control settings"); QEMU Exif checked except WB and RAW (emulator gaps); LV exposure simulation does not exist in fw 1.31
- [ ] KP (with the owner): Camera Control card on the status screen: ISO, WB + Kelvin, format PEF/DNG, metering, AF mode, drive, EV, a preset and undo; check each shot's Exif (WB and RAW are not checkable in QEMU) and that the INFO-twice push leaves the camera on the status screen
- [ ] Find why 3 of ~35 QEMU Studio shots hung the GUI after Camera Control writes (twice after file-format round trips; not reproduced on repeat, `docs/sysparam.md` "Camera Control settings"); until then treat format writes as the suspect on the KP
- [x] Re-check `exposure.rs` `af_mode` (ModeInformationService byte 2) and `metering` (byte 4): in QEMU they showed AF.A for AF.C and Center for Spot while the shots' Exif were right (2026-11-29: read from settings 0xa0/0xda instead; KP check: the Studio AF/metering chips against the status screen after a change on the camera's own control panel)
- [x] Studio Client Viewer (`/client`) & Second-Monitor window: `--listen 0.0.0.0:8732 --client-pin <PIN>`, LAN peers gated to `/client` by peer address (docs/kp-studio-api.md "Client viewer and LAN access"), QR + pop-out in the top bar's Client popover; shots, A|B, 1:1, stars, Pick/Reject, colour labels, comments live over WS, stored in `<file>.json` via `annotations::get/set` (screenshot `ext/screenshots/studio-client.png`)
- [x] Write client annotations into `.xmp` sidecars behind `annotations::get/set` (with the Sessions XMP work)
- [ ] Try the `/client` viewer on a real iPad over the LAN (PIN form, Safari WebSocket, 1:1 scroll)
- [x] Studio Selects collection, Proof Export & Contact Sheet (2026-11-28, Export card in Automation, docs/kp-studio-api.md "Export"): one-click Collect Selects (copy/hardlink Pick or `>= N★` to `Selects/`), batch Proof JPEG export to `Output/` (long edge, quality, optional filename/EXIF caption or watermark), and printable HTML/PNG Contact Sheet with ratings, color tags and client notes
- [x] Studio Export: refresh sidecars in `Selects/` when a rating changes after Collect (2026-11-29: Collect again replaces a sidecar with other bytes atomically)
- [x] Studio Export: full-size proofs from RAW (the develop is half size, ~3000 px on the KP) (2026-11-29: proofs over a 3008 px long edge develop the RAW at full size)
- [x] Studio XMP: a RAW+JPEG pair shares one `<stem>.xmp`, so an annotation on one file shows on the other; decide per-pair semantics (one record for the pair, as Lightroom does) and make the .json side agree (2026-11-29: one record per pair; set() writes the twins' .json too; test `raw_jpeg_pair_is_one_record`)
- [x] Studio optional pro add-ons (2026-11-28): backdrop-evenness EV grid (key J), Scan SKU (key Q, USB scanner or BarcodeDetector), self-timer 2/5/10 s, `POST /api/trigger`, `--v4l2 /dev/videoN` (docs/kp-studio-api.md)
  - [ ] Check `--v4l2` live: no v4l2loopback device here (video0-3 are a real webcam); owner runs `sudo modprobe v4l2loopback devices=1 video_nr=10 exclusive_caps=1`, then `./kp studio --demo --v4l2 /dev/video10` and opens it in OBS
  - [ ] Try Scan SKU with a real USB barcode scanner and a printed QR in the live view (BarcodeDetector is untested outside the keystroke path)

### Mod daemon (plan 2026-11-27, owner's idea; RAM and card files only, no NAND)
One small resident task that alone writes firmware RAM for the mods, so mods turn on and off without a restart and a
failure is traced to a mod. A low-priority µITRON task blocked on a mailbox / event flag (no polling; one wake a second
at most for the health check), a few KB of code and stack in its own region; the agent, the menu and the boot
(MODS.INI) are its clients. Each mod is a list of words (address, stock, mod value, data or code, read at boot only),
checked before the write and read back after, as `./kp e2e mods` does from the host today.
- [ ] Measure on the KP which mods work live (`./kp e2e mods`): it decides how many mods the daemon can switch without a restart
- [ ] KP live: check the zebra mods' off → on direction in the next LV entry (this run only went on → off, since MODS.INI had them on at boot)
- [x] Make `./kp e2e mods` note which mods MODS.INI on the card turns on at boot (most of them on the owner's KP), so on/off A/B results are read right (2026-11-29: each mod's result says when it was on from boot; `movie_progressive` is skipped as unsafe)
- [x] KP 1080 movie fails since 2026-11-28 (720p records): `Frame Drop by Process`, `Index Of Bank ERROR! %d %d` (MovieService `FUN_408e9b24`: the next of the 9 YCC banks is still busy, the encoder fell behind; stop bit 0x10), `[FDS] FD ERROR! (-6)`, `FAIL STOP`; the camera UI stops answering keys, the KPHB menu combination still works. Not a Pool 0 allocation failure (that logs `[MS] Fail Alocate Movie Buffer!` in SetupMovieMain first). Suspect `movie_progressive=1` (only 1080 at 50/60 fps: progressive doubles the YCC lines per frame). A/B on the KP: note the frame rate, then 1080 with `movie_progressive` off, then with no movie mods in MODS.INI (rules out the KPHB pool blocks)
  - Answer (owner, KP 2026-11-29): `movie_progressive=1` hangs 1080 recording (`Index Of Bank ERROR`, `FD ERROR (-6)`, `FAIL STOP`, 0-byte MOV, battery pull), with or without Studio connected, also with `bitrate_factor_pct` off (so progressive alone); with it off 1080/59.94i records (5 files, ~22 Mbit/s)
- [x] Find why `movie_progressive` (IsInterlace 0x408E71D0 -> 0) hangs 1080p50/60 (throughput or a field/frame mismatch, every IsInterlace caller, why FAIL STOP hangs instead of stopping); fix it consistently, a safe variant, or retire it (2026-11-29, `docs/movie-progressive.md`: 2x the encoder's macroblock rate, above H.264 level 4.1; no stock 1080p50/60 entry; the overflow aborts without draining and teardown waits forever)
- [x] Hardware MJPEG AVI video recorder (`mjpeg.kphb`, branch `mjpeg-video`, `docs/mjpeg-video.md`): bypasses H.264 Level 4.1 using `JpegCodecService::EncodeProcess` on `LiveViewBufferManager` full-res NV12 with factory IMX271 modes (`2K 24p`, `2K 3:2 30p`, `2.5K 1:1 30p`, `3K 2x2 7.5p`, `1080p50 True`, `1080p60 Scope`, `720p100`, `540p150`, `480p200`, `360p200`, plus `HW Bench`); verified in QEMU (`tests/test_qemu_mjpeg.py`, `ffprobe` + `ffmpeg` 0 errors)
- [ ] KP check (owner): run `mjpeg.kphb` Preset 10 (`HW Bench`) first to record real HW JPEG ms/f and SD MB/s in `C:\KPHB\MJPEG.LOG`, then test `1080p60 Scope`, `3K 2x2 Bin`, `2K 24p`, `1080p50 True`, and `720p100`/`480p200` slow-mo (`docs/mjpeg-video.md`)
- [ ] Owner: decide on a firmware fix so encoder overload drops frames instead of hanging (`FUN_408e9b24`: a busy bank as a skipped frame, not stop bit 0x10; decision #23, QEMU first with a fake slow codec)
- [x] Mark `movie_progressive` unsafe: off by default in MODS.INI and the menu's Mods tab, with a warning (it hangs 1080 recording on the KP); rework only after the encoder load is understood (done as retirement on branch `retire-progressive`, see below)
- [ ] KP (owner, decision #23: a new firmware mod): `mjpeg.kphb` (Gemini; owner approved and merged into emu-level1 2026-11-30; `docs/mjpeg-video.md` on that branch): `mjpeg.kphb` records MJPEG AVI with the hardware JPEG codec from the full-size LV buffer, around the H.264 level-4.1 limit (2K 24p, 2.5K 1:1 30p, 3K 7.5p, true 1080p50, 720p100 / 540p150 / 480p200 slow motion); `test_qemu_mjpeg` re-run green by Claude (6 clips, bench, stock instruction restored). Review notes: it patches `SelectSensorDriveMode` 0x406795CC (.text) at runtime, so pick the preset before the first LV entry (I-cache); QEMU has no sensor, so real frame rates, heat and SD speed are KP-only (run its HW Bench preset first); keep the Studio LV feed off while recording (it shares the JPEG codec); no sound. Test plan in that doc
- [x] Owner: two retirements of `movie_progressive` exist (`retire-progressive`, rebased and tested; Gemini's `movie-progressive`, older base, also deletes `mods/video_1080p60.py`); keep one, drop the other (owner 2026-11-30: retire it; `retire-progressive` merged, `video_1080p60.py` deleted; Gemini's `movie-progressive` branch is superseded)
- [ ] KP (owner): branch `safe-mode` (rebased on emu-level1; test_qemu_safe_mode, quick 6/6, mods_each 17/17, studio_emu pass): the patcher writes `C:\KPHB\BOOTING`, the agent/menu delete it 10 s after the GUI has a mode; a mark found at boot = one boot without MODS.INI, `SAFE MODE` in PATCHER.LOG and the banner (decision #39 needs owner confirmation). KP plan: (1) boot with MODS.INI, wait 15 s: BOOTING gone; (2) create an empty BOOTING, boot: SAFE MODE, no mod effect, mark gone; (3) boot again: mods back. Then merge
- [ ] KP (owner): branch `lv-af-shot` (rebased on emu-level1 at the end of the night run; unit + test_qemu_lv_af_shot, studio_emu, lv_capture, shutter pass): a Studio shot from live view with an AF lens waits for the contrast-AF result (ContrastAfService +0x154) instead of 400 ms; test plan in that branch's handoff (AF.S off focus, flat wall, MF switch / manual lens, AF.C); then merge
- [ ] KP (owner): `movie_progressive` retired (merged into emu-level1 2026-11-30) (rebased on emu-level1 at the end of the night run; quick 6/6, backport_mods, patcher, mods_each pass): sync the card from it, power-cycle, check PATCHER.LOG has `movie_progressive: retired, ignored` and `TOTAL ... err=0`, the menu's Mods tab has no "Movie 1080p60", and 1080/59.94i records 10 s; then merge it into emu-level1
- [x] KP: `bitrate_factor_pct=150` alone (progressive off): 1080/59.94i records at 32.9 Mbit/s (IMGP4504, 3 s; stock ~21.8)
- [ ] KP: a longer 1080 take with `bitrate_factor_pct=150` (a minute or more) to rule out the encoder falling behind at x1.5
- [x] Studio `--demo` writes its `[DEMO]` command echo into the real session's `ext/studio-session/<day>/camera.log` (a demo on 8741 and a KP Studio on 8732 shared it on 2026-11-29); the demo should keep its own log or none (2026-11-29: camera.log only for USB, emu-camera.log for QEMU, nothing for the demo)
- [x] KP (with the owner): sync the hardened loader of 2026-11-28 (`LOADER.BIN` 12228 B), power-cycle, check `PATCHER.LOG` ends with `TOTAL`, `kphb` lists LOADER/AGENT/MENU outside 0x48F00000..+0x4000, then GREEN+INFO and `./kp e2e` smoke (done 2026-11-29, smoke 6/6)
- [ ] Loader: `loader_ram.bin` has 60 B left: `SYS_rcftb ... 0x4000` reads at most 0x3FD0 B and a longer file aborts the Script task at boot (build.py asserts it); to grow, drop the 4 KiB padding or load more than 0x4000
- [ ] Loader: a `load_addr 0` (dyn_alloc) app's code block is freed after it ran, so a later pool block may run other code there (stale I-cache); keep it allocated or load it through `pool_block` (latent, checked 2026-11-29: only SYNC apps with load_addr 0 are freed, and every app build.py makes has a fixed link address; fix it when such an app appears, the loader has 60 B left)
- [x] Loader: no QEMU test reaches a full slot table or a pool block over 0x48F00000; add one (e.g. a test build with MAX_SLOTS 2). `tests/test_qemu_kphb_slots.py` (MAX_SLOTS 1 variant: MENU refused, base check; the pool-over-0x48F00000 retry stays untested, pool never hands that range in QEMU)
- [x] Check whether settings read without `FW_SETTING_SYNC` lag a menu change: answered statically, no lag via the generic setter `FUN_407305ec` (writes svc+0x18 then master); sync is only a refresh-before-read in handlers; see docs/sysparam.md "FW_SETTING_SYNC and svc+0x18 staleness"
- [ ] Review what each mod gives on the KP: `custom_image_mono` only reweights Muted into B&W while the KP has its own Monochrome with filters (drop it, or move it onto Monochrome?)
- [ ] Review the KPHB apps the same way: `lvhist` (live view histogram box) repeats the KP's own histogram (owner, 2026-11-27: not needed); zebra only changes the stock Highlight Alert threshold
- [ ] `crop_43_mode`: the KP's still menu has no aspect ratio (only JPEG L/M/S/XS), so the 4:3 L entry it patches is never used when shooting; check whether playback Crop (4:3 choice) reads the same table; then drop or rework the mod
- [ ] KP hang 2026-11-27 ~20:00 during `./kp e2e` mono A/B (Studio shots, DNG only, mono words on): two shots fine, the third: firmware log `PH OFF->ON` (keys woke it), no `New Mode Id 259`, `PH ON->OFF` 9 s later, then nothing; USB link lost; battery pull needed; CRASH.TXT unchanged (no caught fault). Same shape as the first Studio LV hang (`docs/usb-live.md`: idle `PH ON->OFF`, then a shot). Find in QEMU what a shutter key sequence does when it lands on a PowerHold transition. QEMU 2026-11-28: no hang in QEMU at any offset tried (d -700..+4058 ms around PH ON->OFF, sync and async SHOT, 90 s idle with auto power-off 30 min plus frame polling); the only lost shots (MTTCG, sync script) come from the AF sensor stub keeping SP high across PH OFF (`M100 No Connect`), an emulator gap, not on the KP; agent/server keys unchanged (`docs/kp-shots.md` "Shutter keys on a PowerHold transition")
- [x] QEMU: drop the AF sensor's SP to low when its supply goes off at PH ON->OFF (`kp-stub-afsensor.c`, find the supply pin in `FUN_400cdff4`), then rerun the MTTCG sync-script shot after a PH ON->OFF: expect no `M100 No Connect` and a shot
- [ ] KP (with the owner) long-idle shot: `./kp studio --allow-shoot`, status screen, MF lens, Studio page closed; one shot `curl -X POST -d '{}' http://127.0.0.1:8732/api/shoot` (expect a file); hands off 15 s, shoot again; then hands off 90 s, shoot again; note file or not, then press MENU on the camera; save `ext/studio-session/<day>/camera.log`; a hang only after the 90 s idle points at the KP's long-idle state with USB (not modelled in QEMU)
- [ ] If the long-idle shot hangs on the KP: same 90 s idle, then one camera half press by hand before the Studio shot, to see whether a physical wake avoids it (Studio could then send a short half press and wait for PH ON before `SHOT`)
- [x] Find what the second number of the firmware's `[DRAM] 0: 649863168(N)` line is: it fell with each Studio shot in a session (531 -> 414 MB, 211 -> 168 MB); a leak would explain hangs after a few shots. Answer: `DRAM::fn_4073b1bc` -> `ref_mpl` on Pool 0 (IMAGE): first = total free, second = largest free block; total stays the same after every shot and the largest block also grows back, so fragmentation, no leak; Pool 0 had 569 MB free in one block at the LV hang (`docs/kp-shots.md` "The `[DRAM] 0: A(B)` line")
- [x] Agent: add a read-only `mpl` query (`ref_mpl` for all 11 pools of the `FUN_4073d4e0` table, plus `wtskid`) so a pool leak outside Pool 0 can be seen over PTP (not needed, 2026-11-29: the stock shell command `SYS_mplt` lists all 12 pools with used/free/gettable bytes through the agent's existing `shell`; QEMU checked, `docs/kp-shots.md`)
- [ ] KP (with the owner, pools: `curl -s -X POST -d '{"lines":["shell SYS_mplt"]}' http://127.0.0.1:8732/api/cmd`): `./kp studio`, read the pools once, take 5 Studio shots from the status screen (no LV), read them after each shot's download; a pool whose free total falls every shot is a leak, a falling largest block with a steady total is fragmentation
- [x] Map the camera menu pages (tabs, lines, key paths) so an agent can drive menus through `/api/key` + `/api/screen.png` (`docs/menu-map.md`, `tools/menu_walk.py`: 17 pages, modes 74..90)
- [x] Menu map: sub-screens behind OK (ids, lines) and the movie-lever variants of the tabs: `docs/menu-map.md`, `tools/menu_walk.py sub|movie`
- [x] Keep the per-mod word table in step with its one source, `patcher.c`: `tests/test_qemu_mods_each.py` fails when `tools/mods_patches.json` is stale; `--save KEY` updates only that key
- [ ] Write the daemon task with its mailbox (on, off, state, all off) in QEMU; the patcher becomes its boot client
- [ ] Make the menu's Mods tab and Studio (through the agent) clients: a change takes at once, MODS.INI only remembers it for the next boot
- [ ] Add a safe mode: a BOOTING mark on the card at start, cleared after a stable start; found at boot -> start without mods (done on branch `safe-mode`, waits for the KP check)
- [ ] Show the mods that were on in the blue screen and CRASH.TXT; name the mod whose words hold the faulting PC (the catcher only sets a flag; the daemon acts)
- [ ] Invalidate the I-cache after a code word changes, from the exception handler's privileged mode (user mode cannot ICIALLU)
- [ ] Measure the daemon's CPU cost in QEMU (instructions per second while idle) and the KP's LV frame rate with it running
