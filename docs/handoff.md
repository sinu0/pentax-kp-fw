# Pentax KP firmware: handoff

Goals: better video, better AF, and features inspired by Sony bodies, as RAM-only additions to the stock fw 1.31. Nothing is flashed to the camera without the owner's explicit approval. Rules for agents: `CLAUDE.md`.

Read next: `README.md` (commands), `docs/index.md` (every doc in one line), `docs/decisions.md`, `docs/findings.md` (stable facts and limits).

## State (2026-12-23)

- **Emulator:** QEMU 11.1.3 with our KP board in C (`qemu/`, `docs/qemu-plan.md`) is the main tool: boot, keys and dials, SD card, capture, playback, live view from a picture/video source, AF.S and AF.C, movie recording to a playable MOV and its playback (`docs/movie-qemu-plan.md`), RAW shots (`docs/qemu-raw.md`). The Python level-2 emulator (`emu/soc`, `soc run`/`soc view`) was retired (decision #38, branch `retire-pysoc`); what QEMU and Studio still use from it is in `emu/kp/`.
- **On the KP (zero-flash):** debug mode loads the KPHB loader from the card; the loader relocates itself and every app into firmware pool blocks (`docs/stage4-stage6.md`). Apps: launcher menu (GREEN+INFO), patcher (MODS.INI mods in RAM, `docs/mods.md`), agent (USB vendor ops for Studio, exception catcher with blue screen and `CRASH.TXT`), Doom and others.
- **KP Studio** (`studio/`, `docs/kp-studio-plan.md`, `docs/kp-studio-api.md`): Rust server + WebGL UI; live feed (HW JPEG LV up to 56 fps), keys/dials/focus, shoot, gallery and tether. `./kp studio --demo` and `--emu` run without the camera. `./kp e2e` runs KP checks with the owner (`docs/kp-e2e.md`).
- **Tests:** `./kp test quick` (~50 s) before a card goes to the camera; `./kp test qemu`; `./kp test` (118 tests; the 84 of 2026-11-30 took ~19 min at -j 3 and ~1.5 GB of `/tmp`). Timing-heavy tests run under icount; under -j 4 `test_qemu_liveview`, `test_qemu_astro3`, `test_qemu_sdwriter_entry`, `test_qemu_lv_af` (seen at -j 3, 2026-11-30) can fail from load: `./kp test` now reruns a parallel failure alone (`ok*` = passed only alone). Run `./kp test --no-turbo` before a merge and weekly.
- **Known emulator issues:** on a very busy host (24 busy loops) lever LV sometimes does not start within 8 s (cause open; the CC's `AfSensor.cpp:360` lost-answer assertion and the RX113 presses are fixed, `docs/qemu-plan.md`); the Log-task Data Abort is a firmware log-ring race worked around in `kp.c`.
- **Owner's priority:** emulation, understanding the firmware and better tools; no new firmware mods until the owner says so (decision #23).

## Night 2026-12-23 (owner away, camera untouched): what is new and only tested in QEMU

- **Apps:** Trails ND HDR Focus (star trails, comet, average, hand-held HDR / low noise, focus stack with a map of the shots, star stack: round stars from a tripod), Live ND (a long exposure from live-view frames), Time-lapse from day to night, Motion Shot, LV waveform instead of the histogram, USER Mode BOX that knows the lens, up to three background apps at once, `auto=1`.
- **MJPEG video:** sound, pre-record (also one that goes on after RAW), a clip on movement, 3K 24p timing.
- **Launcher:** groups, opens where it was left, what each mod does, safe mode after a boot that did not finish.
- **Emulator:** movie recording to a MOV, movies play in playback, faces, lens ROMs that match the lens, faster boot with a full lens ROM. **Studio:** time-lapse that follows the light, player for MJPEG clips with sound.
- **Loader fix that matters on the KP:** opening the launcher or an app could stop a camera task that held a lock, and the app then hung (`docs/launcher-menu-plan.md`). The loader and the apps go to the card as one set.
- **First on the KP, lowest risk first:** (1) safe mode, with PATCHER, AGENT and MENU copied as one set; (2) the launcher and one app start each, since the Thumb loader never ran on the KP; (3) the DNG apps, which only read shots and write new files, noting the seconds; (4) MJPEG: `sound=0`, then `sound=1`, then pre-record; (5) Time-lapse, 5 frames; (6) Fine Focus and Stack, Motion Shot; (7) Live ND. The details are the open `KP (owner)` tasks below.
- **Decisions for the owner:** #37, #40, #42, #43, #44, #45 and #48 in `docs/decisions.md` (marked **needs owner confirmation**).

## Next KP session (owner present), in this order

1. emu-level1 as is (no card change): Studio shot from meter sleep (readiness poll), Camera Control after a change on the camera / a battery swap, AF/metering chips, the INFO toast, the camera's own shot in Recent.
2. Safe mode (merged): sync the card from emu-level1 with `./kp usb sync`, all KPHB files as one set (an old AGENT/MENU never deletes the mark, so boots alternate mods / SAFE MODE): 3 boots, see its task line below. Lowest risk first: it only adds a mark file.
3. `movie_progressive` retired (merged): PATCHER.LOG `retired, ignored`, menu without "Movie 1080p60", 1080i records.
4. LV AF shot (merged, a Studio server change: restart Studio from emu-level1, no card change): Studio shots in LV with an AF lens (AF.S off focus, flat wall, MF switch, AF.C); also a first shot right after entering LV (waits at most 3 s, `LV_AF_FRESH`: a longer search there gets the full press early) and a shot from meter sleep in LV.
5. PTP priorities (merged, in the AGENT.KPHB of step 2): back to stock when the feed is idle and when the USB session ends (see its task line).
6. MJPEG (`docs/mjpeg-video.md`; KP-proven 2026-11-30: still LV slot 0, real 99.5 fps when the LV AE keeps svr=0). One card, `MJPEG.KPHB` of emu-level1 (rotating slots included; `./kp usb put mods/assets/kphb/mjpeg.kphb 'C:\KPHB\APPS\MJPEG.KPHB'`):
   a. Preset 5, 10 s: frame sizes near target now (MB/s ~ 10), `enc=`, `drop=`, `wmax=`, picture vs an older clip.
   b. Preset 6 in the dim room, ISO 3200: `lv_cap=0` (HUD `AE 2 frames`, 50 fps), then `lv_cap=1` (expect 100 fps, `svr=0`).
   c. Preset 7 (150 Hz) with `lv_cap=1`; preset 8 (200 Hz) with `lv_cap=1`: `rot 1`, `pink=0`, `cpw=` small with `to0`, distinct frames.
   d. Preset 4 (1080p50 True): `rot 1`, `pink=0`.
   e. Movie lever position (movie standby LV), one clip: `rot 1`, no duplicate frames, no tear on a pan.
   f. Studio: MJPEG folder thumbnails, a clip over 256 MB plays (loading %) and downloads.
Between card syncs: `./kp e2e smoke`. Decisions waiting: the AF-C mods (#39, safe mode, confirmed 2026-12-23).

## Tasks

Open tasks only; tasks done up to 2026-12-23 are in [progress/done-2026-12-23.md](progress/done-2026-12-23.md).

### Left over from the November runs

- [ ] Owner: remove old test leftovers in /tmp (~420 MB RAM): `kp-sess-ss-*`, `kpemu-files-*`, `kpemu-media-*`, old `kp-agent-*`/`kp-modeach-*` (only when no test runs)
- [ ] Studio `--emu`: LV AF fails on a busy host (MTTCG, 24 CPU hogs: the lens barely moves, first search "in focus" at the start); decide icount `shift=auto` for emu-link when loaded, or a drive robust to vCPU stalls
- [ ] KP check (owner): Find range on a real macro scene (settle time, step vs the focus map; the feed is kept on while sweeping from the Automation tab)
- [ ] KP check (night run 2026-11-29): Camera Control values follow a change made on the camera's own control panel or menu, and after a battery swap; the INFO toast shows on a metering/AF/drive change; AF/metering chips match the status screen, also in LV
- [ ] Studio: compare the new status panel with the KP's own status screen (owner); read the real shots-left count instead of the ~28 MB estimate
  - Lead (2026-11-29, QEMU): `RemainCounterInformationService` (vtable 0x40e30578, `GetInformation` 0x404f00f4: id 0..1, 4 bytes each at +4 / +8, big-endian) is reached from the static registry: `*(0x41049d84+0x5c)` = a factory (vtable 0x40e2b744), its `+8` = the counter. QEMU: id 0 = 0x23 (35), but the QEMU status screen shows `E000`, so the meaning is unconfirmed. KP check (status screen showing e.g. 1165): `curl -s -X POST -d '{"lines":["peek 0x41049de0"]}' http://127.0.0.1:8732/api/cmd` -> F; `peek F+8` -> C; `peek C+4` -> 4 bytes: does big-endian give the shown count? Then Studio reads it in the status tick
- [ ] KP check (owner): Studio HDR job on the real camera (EV button + rear dial path, restore after cancel), and whether the dial needs other timings there
- [ ] KP: open the Gallery with the new tiles and time it against the old build; try the RAW view on a PEF
- [ ] KP check (owner): the host aids on the real live view; trap latency (host + LV transport + release lag) and the shot limit; spot EV against the camera's meter
- [ ] Check the Lighten composite and side-by-side compare on the real camera feed (owner present)
- [ ] KP check (owner): Studio setting read right after a change in the control panel; Fx While Pressed with the mode dial turned from P to U1 while RAW is held (metering in P and U1 as before)
- [ ] `test_qemu_agent_ctl` timed out once in 8 runs (2026-12-23, host load ~15): no answer to KphbInfo within the socket timeout after 16 s of `hold live` (step 1); 6 of 6 repeats at load ~4 passed; cause open
- [ ] KP check (owner, read-only): Studio's temperature chip against the camera's thermometer icon; are the AD codes 10-bit and do they change while idle (CC sampling, `docs/temperature.md`)

### Firmware, camera checks and MJPEG

- [ ] Try the backport mods and apps on the real KP one at a time (start with Custom Image looks and crop; AF, SR and astro last)
- [ ] Check what `MicromotionFocus` from the viewfinder does on the camera (the DC drives without its interrupts; QEMU ignores it) — firmware/QEMU part done 2026-11-30 (`docs/af-loop-model.md` 4.5: no AF access request, 30 % for 1.5 s, timer-2 flood to the CC); whether the motor turns needs the KP
- [ ] Review and apply `ext/af-hpf.patch` (AF values through the decoded FIR, x 8 per pixel instead of x 32; both AF tests pass, 8/8 in focus) — waits for the KP reading above (its 'IIR bypassed' guess now looks wrong)
- [ ] Decode the AF unit's IIR registers (`AFIIRHBA/B` 0x3921 / 0xe978, `AFIIRVB`) and `AFHSCTL` = 1, and the FIR taps' fixed-point scale, to settle the remaining [G] of the H and V scale — firmware part done 2026-11-30 (`docs/af-loop-model.md` 4.2: layout, hard-coded values, the IIR changes H1); the scale needs the KP (owner): `CAF_AfValueTest` H/V/Y per area on a grey card and on a known edge
- [ ] Calibrate `ae_stats` K (`ae-k`) against a KP live-view gain for a known scene (with the owner), and give the cells colour (R, G, B from the frame) if AWB matters

- [ ] Confirm on a real KP that the movie menu has no star-quality line (photo of menu or settings dump, array index 0x6d)
- [ ] Write AF-C mods (motion threshold W+10, AF hold High 2000 ms): needs the owner (decision #23); the QEMU check of each is below
  - W+10: `.venv/bin/python -I tests/test_qemu_afc.py --poke 40085404:e283500f:e283500a` (`docs/af.md` patch 1): "smallest step with most blocks moving" goes 55 -> 50 pulses (+50: 4 % -> 100 %); the ramps must stay inside the stock limits (mean <= 80, max <= 250 pulses; measured 31.5 / 39.0 and 177 / 186). On the KP: the burst test of `docs/af.md`.
  - High 2000 ms: `--poke 40085114:030014b0:030017d0` (patch 2): level 3 waits ~2019 ms before the first drive (stock ~1215, field 2000), levels 0 and 1 unchanged (~10, ~415 ms).
- [ ] KP (owner): EV button state (docs/sysparam.md "Exposure compensation"): in Tv press EV + front dial, release, then turn the rear dial alone: does EV move, and is the next EV + rear dial press ignored, as in QEMU?
- [ ] KP (owner): measure the body AF motor speed (pulses/s at full duty) to set `rmax`; it sets the overshoot of the AF-C moving-object drive in QEMU
- [ ] Find which in-lens-motor lenses set 0x820b bit 2 (PLM / newer DC likely): needs the 0x8205/0x8223/0x820b replies of real lenses
- [ ] QEMU: run movie AF-C with a scan-engine lens and log +0x1ad, +0xed4 and +0xd0/+0xda per frame to check the state table (needs `kp-afcaf` contrast values) — 2026-11-30: runs per VSYNC only with three gdb stand-ins; it waits for the AF unit's frame interrupt (GIC 64, AFINTFLG 0x20042014) that kp-stub-liveview does not raise yet (`docs/af.md`, `tools/qemu_movie_af_probe.py`); AF unit interrupt modelled since (GIC 64), the engine still hunts 5-7-0 without hold; on the KP it runs only while recording (display state 0x1a at REC start)
- [ ] Owner: decide whether to flash a first, minimal mod (e.g. ×1.5 bitrate) after reviewing `docs/mods.md` (after a recovery path, decision #24)
- [ ] Trace the card files (`SYSPARAM.TXT`, `NANDFS.IMG`, ...): the agent was stopped by Opus safeguards on 2026-11-25; owner decides how to continue
- [ ] Search other Milbeaut projects (FujiMod etc.) for the `FUJITSU!` NAND boot header
- [ ] Movie recording in QEMU: 1080i (x264 has no field pictures), the 4 GB / 25 min limits (the free space is settable now: QOM `/machine/kp-files free-kb`, `tests/test_qemu_movie_card.py`)
- [ ] Movie playback in QEMU: try a MOV from a real KP, the other sizes and rates, fast forward and rewind, saving a frame, trimming
- [ ] Movie recording in QEMU: find why a busy host can cost the recording a frame ("DROP FRAME", seen once, under icount too; 3 of 3 icount runs pinned to one core with a busy loop were clean. The firmware prints it when no new live-view frame came since the last VSYNC, `FUN_408ea01c`)
- [ ] QEMU: run a face in movie standby
- [ ] KP (owner): does the live-view exposure follow a face when the AF area is not face detection, as in QEMU?
- [ ] KP (owner): does holding the shutter through the end of a movie start a second clip? QEMU does
- [ ] Owner: find what resets the camera / loses the shot after changing a setting in P-mode live view (bisect: histogram off, Mods off one by one, startup.ttl off = debug mode only)
- [ ] Check on the KP: Doom with 43 ms buffers and the DMA kick (0x4055f584) has no gaps (SOUND.LOG kicks/stalls); QEMU now gives starts=1 kicks=0 stalls=0 with done ~= play ms / 43, so any KP kicks or stalls are a real IRQ-vs-next-buffer race (the KP stall had next set and drv+0x5e 1), not the emulator's
- [ ] Doom music (MUS -> OPL) if wanted
- [ ] Owner earlier: "mods stopped working" after a Mods-tab save (the card's files boot fine on QEMU: patcher 22 ok) and no histogram in live view (it must be started from the menu after every power-on); recheck
- [ ] Test eye AF on the KP: AF area = face detection in live view, `eye_af_side` 1 and 2, which physical eye is which
- [ ] Eye frame on the LCD and "always the eye" with a guard (code cave or app); eye AF in movie AF-C
- [ ] KP test, Scripts tab (live view, AF lens): the two-step focus script of `docs/launcher-menu-plan.md`: does the control panel close, the lens move twice, and the tab then say `done, commands 5`? Then the picture script from the status screen: one picture, shutter not held after it
- [ ] Owner: decide on `rlsdrv_rls` in scripts (decision #43)
- [ ] KP test, Fine Focus and Stack (tripod, live view, AF lens, lever on AF, drive Single): start it in the launcher, RAW, RIGHT/LEFT: does the picture change focus, and which way is nearer? INFO, RAW: a stack of 3-5 frames, sharp in different places, no refocus between them, lens back at the start
- [ ] KP test, same app: a short RAW press during a stack stops it; afterwards the half press focuses again and the menu's AF button setting is as before; power switch off during a stack, then on: the same
- [ ] KP test, power switch off inside USER Mode BOX, Grad ND, Astro Process, and while Fx While Pressed is held: the app closes, the held setting is back
- [ ] Remove `FINEFOC.KPHB` and its `[Fine Focus]` entry from the owner's card at the next sync (the old build drives the lens outside live view)
- [x] Pick a launcher hotkey the stock GUI ignores: AF mode button + INFO, beside GREEN+INFO (decision #50)
- [ ] Check on the KP: menu Info tab no longer flickers, `[MENU] close (OSD1 taken back N times)`, Mods tab save + restart
- [ ] Owner: take one JPEG/PEF per lens on the KP (lens ROM is in MakerNote tag 0x207 from byte 16, 0x00..0x2d; soc.md "KAF lens ROM")
- Warning: never press OK on Development Menu5 `LENS CPU FWUP` (flashes the lens CPU, no product check); DAT SD/CAMERA lines are empty in fw 1.31
- [ ] Owner: decide whether to flash the Doom build after the recovery path is verified
- [ ] Compare Samsung NX mini (M7MU) `sdram_param`/`nand_param` with our PAR layouts
- [ ] Read stubby's `SD.DAT` format and what the M8M ROM loads from the card
- [ ] Read qemu-expeed and the Z6 II Doom loader; reuse what fits stage 6 and the L2 emulator
- [ ] Owner: decide whether to try a `[SAVE_NANDFS]`-only card on the KP (door-open cold boot; read-only by static check and in the emulator, not on hardware)
- [ ] Owner: drop Ricoh's product photo `emu/soc/kp_rear.jpg` from history (commit 83a45d5, public since the first push)? Needs a history rewrite and a force push. Not private; a freely licensed photo that fits the hotspots is in commit 648dd94, reverted because the owner prefers the present one

- [ ] KP (owner): branch `mjpeg-slots` (JPEG quality up to 1000 = IJG Q100 with the firmware's size model: frames near target, check `enc=`/`drop=`/`wmax=` and the picture; rotating Ch0 slots, docs/mjpeg-video.md "Rotating slots" on that branch): preset 4 (1080p50 True) and 8 (200 Hz) with `pink=0` and distinct frames, a movie-standby clip without duplicates or tears, `cpw=` small with `to0`; on emu-level1 presets 4 and 8 read slot 0 and are expected to give ~3/4 pink frames
- [ ] Studio (owner): check the gallery's MJPEG folder and the .AVI/.MOV players in a browser on the real card (merged untested end to end)
- [ ] KP (owner): Studio gallery: play a clip over 256 MB (1080p60 ~60 s) and watch the loading %; the MJPEG folder's tiles show each clip's first frame (`/api/thumb` reads 2 MB)
- [ ] MJPEG: find why some clips encode at 75-89 ms/frame (4-6 fps) while others take 8-9 ms (candidates from the code and the new `enc/max/sub/fail` log fields: docs/mjpeg-video.md "Throughput rework"; read them in the KP test)
- [ ] KP (owner): 3K 3:2 22p after the 12 ms wait (expect ~22 fps), then `3k_mode=30` (line time -29%, riskiest; needs MJPEG.INI on the card)
- [ ] KP (owner), MJPEG `mjpeg-next` 1: status screen, app on, GREEN: the list opens; pick "3K 16:9 24p", OK; GREEN+INFO must not change the preset; the status screen comes back clean
- [ ] KP (owner), MJPEG `mjpeg-next` 2: 3K 24p, 20 s pan: expect `cap=` ~23.97, `enc` max under 30, `dup=` = `miss=` (+ `late`) small, `drop=0`, no seam; note `rst=` and how the screen behaves (the recorder now runs above the LV task)
- [ ] KP (owner), MJPEG `mjpeg-next` 3: dim room, 720p100 and 540p150, then the same with `lv_cap=0`: with the cap expect `svr=0`, `lva=...,1 lvcap=1`, `cap=` ~100 / ~150, a noisier or darker picture; tell whether the default should stay
- [ ] KP (owner), MJPEG `mjpeg-sound` 1: 1080p60 for 20 s, clap in front of the lens at the start and the end: the clap is heard with the picture both times (within a frame), no gaps or clicks, `snd=` = the clip's length `/0`, `drop=0` as with `sound=0`; note `play=` against `cap=` (the audio and ms clocks, docs "Sound", Length)
- [ ] KP (owner), MJPEG `mjpeg-sound` 2: speak from the camera's left, then its right: the channels are not swapped
- [ ] KP (owner), MJPEG `mjpeg-sound` 3: 3K 24p with sound, then `sound=0`: `cap=`, `enc=`, `dup=`, `rst=` the same; pre-record 5 s and a motion clip: the sound fits the picture
- [ ] KP (owner), MJPEG `mjpeg-sound` 4: a stock movie after an MJPEG clip (app on and off), and one started by a full press while a clip runs in movie live view: normal sound, the level meter moves again
- [ ] KP (owner), MJPEG `mjpeg-next` 4: 480p200 and 1080p50: `cap=` ~200 / ~50, `pink=0`, `cpw=` small with `to0`, no repeated frames on a pan; 1080p60 once for the seam
- [ ] MJPEG (idea, owner's word first): eDebugLV index 0 = drive mode 0x21, 6000x4000 at 5 Hz, for a 3840x2160 1:1 crop preset (frames over the 1 MiB JPEG buffer need a bigger one)
- [ ] KP (owner): run the 5 steps of mjpeg-video.md "Sensor drive modes in still LV" with the `lv-sensor-modes` MJPEG.KPHB and copy the `[MJPEG] sensor` lines of MJPEG.LOG into that doc
- [ ] If the KP diag shows `hd=540 vd=1334` but `vd/s*10` stays ~600: trace how the SG shadow (`ssd+0x90`, `FUN_409fceac`/`FUN_409fbc84`) reaches the hardware
- [ ] Find who sets `ssd+0x94` (SSD vfunc +0x34, the VD scale of sync 0xE..0x11) and compare with the KP's value — firmware part done 2026-11-30 (vtable +0x2c, `FUN_4069cc5c` formula, `docs/mjpeg-video.md`); the KP value needs a per-frame poll during a dark half press
- [ ] If 100 Hz runs on the KP: check LV for "Frame Drop by Process" and whether AE lengthens the VD (`FUN_409fa27c`) at shutter times over 10 ms

### Emulator as a test tool (plan 2026-11-26)

Goal: check a mod or app on QEMU before it goes on the card, with the camera's own data instead of guesses.
Reads from the camera go through zero-flash KPHB apps that only read RAM/registers and write `C:\KPHB\*.LOG`/`.BIN`.

- [ ] Owner: shoot the test set with stock functions (files go to `camera-backup/shots/`, never committed): per lens 1 JPEG+PEF (zooms at both ends, aperture wide and stopped down, near and far focus); a face in LV face AF (`eye_af_side` 1 and 2); a 10-20 s LV movie with a face, a bright window and fine detail, with sound; phone photos of the LCD with the histogram, the menu and the debug dot
- [ ] USB PTP read-only client: decode the Pentax vendor opcodes (`PtpPackageBuilder::CreatePtpOperations` 0x40a088ac) and use `GetAllCondition` (state + lens), `GetLiveViewFrameData` (LV frames for `kp-framesrc`), later `FocusControl`/`InitiatePentaxCapture` for scripted KP runs; never send FormatStore, DeleteObject, SendObject, SetDevicePropValue, PentaxShutdown, InvokeCameraTask or PtpGeneralCommand before they are decoded
- [ ] Stage 1: sync the proto v2 agent to the KP, power-cycle, run `./kp usb bench-feed` (flags 0x1, 0xf) and compare with stock `GetLiveViewFrameData` 0x9006; record the numbers in `docs/usb-live.md`
- [ ] KP: `shell camctl_setcammode 6`, then `0`; check GUI mode 14 and back to 1, and note what the LCD shows in mode 14
- [ ] KP (owner) PTP priorities (merged; AGENT.KPHB of emu-level1): Studio feed on, then switch to Library (feed paused): after 3 s `[AGENT] feed idle: PTP tasks back to stock priorities` in camera.log; a large RAW download then leaves the camera's own menu responsive; back to Capture: the feed reaches 60 fps again
- [ ] KP: watch for back-LCD stutter or GUI lag while Studio streams with the boosted PTP tasks
- [ ] Research: an agent encode job through the LV JPEG queue (`FUN_4067145c(lvs, 4, ...)`) with its own reply object, encoding the LCD's LV plane; first check how it shares the codec with a still capture
- [ ] KP: check whether the GUI comes back after vendor mode off without `camctl_setcammode 0` (in QEMU it stays in mode 0)
- [ ] Check on the KP that OSD layers are cleared to `0x01000000` as in QEMU (else KPHB_FRAME RLE falls back to raw)
- [ ] Agent: `shell` capture without moving the shared UART ring counters (printf hook or own buffer), so serial logs from other tasks are not lost (no clean way without a hook found; needs the ring's TX drain traced, `docs/usb-live.md` "Agent guards")
- [ ] Name the GetAllCondition words by diffing dumps taken while turning one dial at a time (`./kp usb condition -o`)
- [ ] KP test, Firmware log: start it in the launcher, provoke the P-mode live-view reset, then read the end of `KPHB\FW.LOG` on the computer (does the camera write lines at idle, and is the last second before the reset there?)
- [ ] KP test, State snapshot: start it in the launcher, press RAW in the status screen, in live view and in playback, copy `KPHB\SNAP.TXT`, then diff it with a QEMU run in the same modes (GIC enable words, OSD layers, audio driver, tasks one side lacks)
- [ ] Dump the lens ROM from RAM on the KP for every lens (no photo needed), then `--lens file:DUMP` in QEMU (with the tag 0x207 path as a fallback)
- [ ] Record the CC<->lens exchange during AF and aperture moves on the KP, for a lens model that answers like the real lens
- [ ] Save real live-view luma/chroma frames (main layer 0x200C4210) to the card and feed them to `kp-framesrc` (histogram, peaking, eye AF on real content; faces for the detector)
- [ ] Save the camera's settings block so QEMU boots with the owner's settings (P mode, ISO, custom functions) to reproduce bugs
- [ ] Owner: run `./kp app --card <mounted card> --check` and compare the two PATCHER.LOGs
- [ ] Run `./kp test --no-turbo` before a merge and at least weekly (turbo starves the firmware a little and can hide or cause timing bugs)

### KP Studio web (`studio/web`, Stage 2 of `docs/kp-studio-plan.md`)

Plain ES modules, no build step. `python3 studio/preview.py` then http://127.0.0.1:8787/?demo runs the whole UI on `demo.js` (KFRM feed plus every v2 call); `node --test studio/web/*.test.mjs` (Node 24 no longer takes the folder) checks the KFRM parser, RLE codec and the pure logic in `logic.js` (sharpness, histograms, job validation and estimates, easing, paths). `app.js` = boot + Studio, one module per other tab (`gallery.js`, `auto.js`, `body.js`, `dev.js`), shared helpers in `core.js`.

- [ ] KP check (owner, optional, read-only `kphb_peek`): PPU pool free total (uITRON free list of MemoryPool pool 1, `tests/test_qemu_ppu_pool.py` `free_bytes`) before and after a few Studio LV shots, to rule out a PPU pool leak behind the LV hangs (`docs/usb-live.md`)
- [ ] Run the web UI against `studio/server --demo` and then the real KP (frame parse, OSD cache, input latency)
- [ ] Check KP Body key hold and the shutter progress on the real KP (and QEMU via `--emu`)
- [ ] Studio redesign: owner check on the real KP feed (Studio on 8732, owner present)
- [ ] KP check (owner): Studio shot from meter sleep with the readiness poll, OVF with an AF lens (focus priority) and MF, and from LV; note `shot:` lines in `ext/studio-kp.log`
- [ ] KP check (owner): Studio shot in LV with an AF lens (AF.S, subject off focus: file written, `shot: live-view AF in focus after N ms`), on a flat wall (out of focus: logged, shot may drop), AF lens on the MF switch and a manual lens (no wait, `cc_inhibit` 0?), AF.C in LV (no 8 s wait?) (`docs/kp-shots.md`)

### KP Studio server (`studio/server`, Stage 2 of `docs/kp-studio-plan.md`)

Rust (axum + nusb). `./kp studio --demo` runs without a camera, `./kp studio` with the KP; `cargo test --manifest-path studio/server/Cargo.toml`. "Run" in Stage 2 of the plan lists what it does.

- [ ] Live test on the KP: `./kp studio`, feed on the proto v1 agent (INFO+PEEK) and on proto v2, unplug/replug, gvfs message, key/dial/focus latency while streaming
- [ ] Shoot with `./kp studio` on the KP, from live view and from the status screen; note file, uptime and GUI modes (the reboot of `7825f62`, `docs/kp-shots.md`)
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
- [ ] KP: `./kp e2e shoot launcher catcher` and record the report (levers only on the owner's request from now on)
- [ ] KP: `./kp e2e mods`, one mod at a time turned on live (no power cycle); note which ones do nothing live (read at boot) or lag (I-cache); each bug found goes KP -> QEMU repro -> fix (`docs/kp-e2e.md`)
- [ ] KP check: Studio reconnects after it was stopped mid-transfer (likely covered since 4c8636f: 3 failed PTP opens -> USB port reset, 0x201e session-open accepted; reconnects after a battery swap worked on 2026-11-29): stop Studio during a large download, start it again, expect `camera connected` within ~30 s
- [ ] Find what program 3 and the U modes' ISO AUTO look like on the KP (`docs/usb-live.md` "Exposure and battery", not checked)
- [ ] Tether: the camera's own shots are found by listing DCIM every 2 s while the GUI rests; check on the KP that this listing never overlaps a card write

### KP Studio Pro (studio tethering roadmap, owner 2026-11-28)
Goal: turn KP Studio into a daily-driver tethered studio tool on par with Capture One / Hasselblad Phocus / Smart Shooter 5 for flash, portrait and product shoots (workable and testable in `--demo` and `--emu`, no camera needed unless marked `KP:`).

- [ ] KP (with the owner): Camera Control card on the status screen: ISO, WB + Kelvin, format PEF/DNG, metering, AF mode, drive, EV, a preset and undo; check each shot's Exif (WB is not checkable in QEMU) and that the INFO-twice push leaves the camera on the status screen
- [ ] Model the RAW codec's decoder in QEMU: the camera's own RAW development needs it (now logged as not modelled, no picture; that menu was not tried)
- [ ] Run Focus stack, Star stack, Grad ND and Astro Process on noisy DNGs the emulated camera made (`sensor-seed`)
- [ ] QEMU: find why the flash counts as raised and fired (Exif), which holds P at 1/180 and slower and at ISO 400; and why B always measures 1/25 s
- [ ] Trails app: hot pixels under 200 units, and stronger ones in light noisy areas, stay in the average (numbers in `docs/qemu-raw.md`); decide whether that is good enough
- [ ] `tests/test_qemu_timelaps.py` fails in 2 of 3 runs on a busy host (2026-12-23): once the shot hang above ("the camera does not come back"), once the RAW press before the series was not answered within 6 s (cause not known); once before "no box on the status screen"
- [ ] Trails ND HDR Focus: hot pixels under about 200 units stay in the average of five shots (`HOT_MIN`), seen on noisy QEMU DNGs
- [x] GREEN+INFO in M sets Tv and Av to the program line before the launcher opens: AF mode button + INFO does not (seen in QEMU: 1 s F8 -> 1/80 F2.8), so the next shot of a series is exposed differently: one more reason for another launcher hotkey
- [ ] Find the QEMU shot hang: the shutter timer's event never reaches `CaptureBayerService`. More frequent than thought: 2 of about 90 shots with three emulators side by side (M, Time-lapse app, `every_s=5`, turbo), always after "NOT ADJUST BLACK BASE OFFSET" and before "Cis Not Found". Read and ruled out: the order in the firmware (state +0x90 before the timer start, flag cleared before the callback). Next: the local branch `shot-hang` has the taps (0x403554f8 to 0x40934938) and the timer's register writes; run series on it until a shot hangs and compare with a good one
- [ ] Try the `/client` viewer on a real iPad over the LAN (PIN form, Safari WebSocket, 1:1 scroll)
- [x] Studio optional pro add-ons (2026-11-28): backdrop-evenness EV grid (key J), Scan SKU (key Q, USB scanner or BarcodeDetector), self-timer 2/5/10 s, `POST /api/trigger`, `--v4l2 /dev/videoN` (docs/kp-studio-api.md)
  - [ ] Check `--v4l2` live: no v4l2loopback device here (video0-3 are a real webcam); owner runs `sudo modprobe v4l2loopback devices=1 video_nr=10 exclusive_caps=1`, then `./kp studio --demo --v4l2 /dev/video10` and opens it in OBS
  - [ ] Try Scan SKU with a real USB barcode scanner and a printed QR in the live view (BarcodeDetector is untested outside the keystroke path)

### Found while checking the docs against the code (2026-12-23)
- [x] `tools/zeroflash_sd.py`: without `ext/dl/doom1.wad` the launcher card's `APPS.INI` kept only [Hello] and [Doom]; now only [Doom] is left out (`tests/test_zeroflash_card.py`)
- [ ] `./kp usb sync` and Studio's sync copy 13 of the 22 apps: add TONECURV, LVTRACK, FXHOLD, AFHV, USERBOX, GRADND, ASTROPRC, STARFWHM and ASTRO3 to `SYNC` in `tools/kp_usb.py` and `studio/server/src/files.rs` (and decide about `APPS.INI`), or say why they are left out
- [ ] Take screenshots of Studio's Capture tab with a live picture and of the launcher for the user guides (`docs/img/`); Library and Automations are done

### Pictures for the guides (`tools/manual_shots.py`, 2026-12-23)

- [x] Take the pictures of the apps and Studio in QEMU with one command and put them into `apps.md`, `studio.md` and the README
- [x] Move the boxes of MJPEG Video, Tone Curve, LV Tracker and the star apps out from under the camera's icons and level in live view: their first line is hidden (`docs/img/manual/mjpeg-rec.png`, `tone-curve.png`, `astrotracer.png`)
- [ ] Motion Shot: see things as bright as their background too (it compares the mean of each cell; a striped balloon in front of the sky is missed at `sens=5` and seen at 9)
- [ ] KP (owner): follow "On a real Pentax KP" in the README and "The launcher" in `apps.md` step by step and note what differs on the camera

### One look and one set of keys for the apps (2026-12-23, decision #50)

- [x] One box for every background app (`kphb_hud.h`), large text, plain words; settings in the launcher (`kphb_prefs.h`); OK starts and closes; descriptions and keys in large text
- [ ] KP (owner): AF mode button + INFO opens the launcher from the status screen and live view; in M shutter and aperture stay as they were; the AF mode button alone does nothing by itself, and its dial function still works
- [ ] KP (owner): start Motion Shot, live view, AF mode button: the settings open, change the sensitivity, OK; `KPHB/MOTION.INI` has it. The box can be read outdoors and covers nothing of the camera's
- [ ] KP (owner): Time-lapse settings in the launcher, then a series of 5: the box on the status screen can be read
- [x] The camera's menu sometimes opened after the launcher: the GUI closes the control panel by itself once it goes on, and our MENU came on top; `close_panel()` now waits 250 ms and looks again
- [ ] Find out what made the firmware assert in `AfCoreComAccessor::SetAfSelectZone()` over and over in one QEMU run of `test_qemu_settings.py` (1 of about 75 full runs, with AF sensor read errors; none in 63 more starts, with and without the AF mode button); on the KP watch the log when the AF mode button is first used
- [ ] The list of shots beside the focus-stack map (Trails ND HDR Focus) still has small text

### App speed
- [ ] KP (owner): time Grad ND on a pair of 24 MP DNGs (icount counts instructions, not memory waits)

### Ideas ([ideas.md](ideas.md))
- [ ] KP (owner), read only: does the chip have NEON (MVFR0/MVFR1 from an app with VFP on)

### Time-lapse ramping (Studio interval job, `docs/kp-studio-api.md` "Ramping")
- [ ] KP (owner), first: M on the status screen, set Sensitivity Steps to As EV Steps, MF, Slow Shutter NR off; a 1-frame job with "Follow the light" (one picture): the shutter must go one step away and back before it
- [ ] KP (owner): 10 frames every 10 s in a room, then dim the lamp slowly: the message's light follows, the exposure goes one way only, and the pictures' Exif matches it; the same scene without a change: no step (meter noise)
- [ ] KP (owner): time from the start of a frame to the end of the dial click (the 4 s gap in `ramp.rs` / `logic.js` is a guess), with DNG and with Slow Shutter NR on and off
- [ ] KP (owner): an 8 s and a 30 s shot from Studio: is the GUI mode 259 for the whole exposure, and does the camera answer over USB meanwhile?
- [ ] KP (owner): how dark the meter still reads in M (it clips 7.75 EV under the exposure set; the sensor's own floor is not known), and how much the covered eyepiece changes at night
- [ ] Owner: confirm decision #48 (the exposure stays where the light took it)
- [ ] KP (owner), Time-lapse app: M, MF, Single, Sensitivity Steps on As EV Steps, `every_s=10`, `frames=5` in `KPHB/TIMELAPS.INI`; start it in the launcher, RAW on the status screen: the shutter goes one step away and back, 5 pictures come, the box can be read and is gone 15 s after the end; note whether RAW also switched the file format (Fx1)
- [ ] KP (owner), Time-lapse app: `every_s=90`, `frames=3` with Auto Power Off at 1 min: the camera stays on for the series and goes off after it
- [ ] KP (owner), Time-lapse app: RAW held during an 8 s exposure (in QEMU the switch block stands still until the exposure ends, a short press is lost), and the power switch during a series: the series ends, a picture by hand works after it, the camera goes off normally
- [ ] KP (owner), Time-lapse app: Instant Review on its longest time: does the app's half press end it in time for the next picture?
- [ ] KP (owner), Time-lapse app: a night series of some hours: the pictures' brightness, the battery, and whether the LCD goes dark a few seconds after each picture as in QEMU
- [ ] KP (owner): open and close the launcher ten times from live view and from the status screen, then read `camera paused (10 tasks, try N)` in the log: N is usually 1 to 5; 101 = a task held a lock for half a second
- [ ] KP (owner): before Motion Shot, and after its first run and a power cycle, look at the AF Button entry of the menu: the same value
- [ ] KP (owner): leave live view on without any app and see after how long it switches off (QEMU: the menu's Auto Power Off time)
- [ ] Review `afhv`, `fxhold`, `userbox` and `agent` for settings that a power-off in the middle would keep
- [ ] QEMU: why the M shutter stops at 1/180 (flash-up switch or lens?)

### Live ND (`livend.kphb`, idea 6)
- [ ] KP (owner) 1, tripod, live view after starting the app, Average, RAW, 10 s, RAW: the JPEG opens; read the line in `KPHB/LIVEND.LOG`: `pass=` under 60 means every frame is used, `of=` minus `f=` are the frames skipped, `redo=` and `rst=` should be near 0
- [ ] KP (owner) 2: `frames=2`, pan fast over something with upright edges: each edge shows twice, whole from top to bottom, never cut at one height (a torn frame; QEMU writes a frame at once, so it cannot show this)
- [ ] KP (owner) 3: Lighten on moving lights in the dark: unbroken trails in the right colour, or gaps between the frames?
- [ ] KP (owner) 4: running water in daylight for 10 s and for 60 s; `tiff=1` once; does the brightness of live view change while it runs?
- [ ] KP (owner) 5: half press, live view off, the launcher and the power switch during an exposure: each saves a picture; afterwards live view and a normal shot are as always
- [ ] QEMU: test the write row by row (its live-view stub writes a frame at once), so a torn frame could show there and not only in the simulated camera
- [ ] Mean in linear light, once KP check 1 shows `pass=` well under 40 ms. Now the finished picture is averaged, and against real light (calculated) glints on water come out 0.25 EV too dark, foam 0.4 EV, a lamp that passes in 1 of 50 frames 1.5 EV; ripples of 110 to 140 are right.
  How, with the sums still 16 bits: a table of 256 halfwords per frame, `table[v] = (light(v) in 14 bits + dither) >> 4`, with a dither of 0..15 that changes from frame to frame (bit-reversed count), so the shadows lose nothing in the mean. Full after 64 frames, then the halving that exists. About 3.5 instructions per luma pixel instead of 2; the chroma stays a plain mean
- [ ] Show the picture so far on the screen (now only the count)

### Motion Shot (`motion.kphb`)
- [ ] KP (owner), tripod, live view, drive Single, lens on MF or focused first: start "Motion Shot" in the launcher, RAW, step back, wave a hand in the picture (expect a picture, at most 20, `[MOTION]` lines in the log); then `dry=1` in `KPHB/MOTION.INI` and a still scene for a minute: does noise in dim light count as movement? Afterwards the half press focuses again
- [ ] Measure on the KP how long the picture comes after the movement; the half press is 60 ms here, 350 ms in Fine Focus and Stack

### Several background apps (loader slots, `uses=` in APPS.INI, docs/launcher-menu-plan.md)
- [ ] KP (owner): the new `loader_ram.bin` is Thumb code (never run on the KP): sync loader, MENU and the apps as one set, start the camera, open the menu; if it does not come up, put the old card files back (nothing is written to the camera)
- [ ] KP (owner): Firmware log + LV histogram + Fx While Pressed together in live view, then stop only the histogram

### DNG apps: Star Trails and Grad ND (`kphb_dng.h`)
- [ ] KP (owner): 3 DNG shots, then Star Trails with "Last 3 shots", then Grad ND: open `KPHB/TRAILS/TR0001.DNG` and `KPHB/GRADND/OUT.DNG` in a raw converter; note the seconds (QEMU instruction count: about 2 s per 24 MP shot plus the card)
- [ ] KP (owner): exposure bracket 0/-2/+2 from a tripod (three DNGs), then INFO to HDR: open the file in a raw converter (it should look as bright as the first shot; the highlights slider brings back the sky), note the seconds
- [ ] KP (owner): a stack of 5 from Fine Focus and Stack, then INFO to Focus stack: sharp from front to back? Seams around near edges? Seconds
- [ ] KP (owner): the same hand-held, and a burst of 8 equal shots at ISO 6400: is the result cleaner than one shot, and still sharp at the edges?
- [ ] KP (owner): Star Trails on a real night series: no coloured dots left, stars near the pole not dimmed
- [ ] KP (owner): Star stack of 10 DNGs of 10..15 s at 16..20 mm, sky with stars and some ground: stars round in the corners too? coloured dots? how many left out? seconds
- [ ] KP (owner): the same shots with Average: ground sharp, and do the two DNGs join well in an editor
- [ ] KP (owner): Star stack with a 50..100 mm lens (10 x 5 s), and one series with thin clouds
- [ ] Try Star stack on real night DNGs on the computer first, when there are any: so far only made-up skies
- [ ] KP (owner): Astro Process on a real night-sky DNG: how it looks, how many seconds

### Pre-record (`prerec_s` in MJPEG.INI, docs/mjpeg-video.md)
- [ ] KP (owner): "5 s + ON" with 1080p60 and 3K 24p, 20 s after RAW: `drop=0`? The highest `wmax=`, and does the picture run smoothly over the moment of the press?
- [ ] KP (owner): `prerec_s=5`, presets 12 and 6: arm, wait 20 s, RAW; the clip holds the last 5 s, `miss=` stays as in a normal clip
- [ ] KP (owner): preset 12, GREEN list, INFO to "5 s MOTION", RAW, wait 5 s, wave a hand: a clip that starts about 3 s before the hand; how long is the gap until it is armed again (card writing)?

### Autostart (`auto=1` in APPS.INI, docs/launcher-menu-plan.md)
- [ ] KP (owner): add `auto=1` under an app with `bg=1` (for example MJPEG Video), restart: it runs without a visit to the menu; hold GREEN while switching on: it does not

### Mod daemon (plan 2026-11-27, owner's idea; RAM and card files only, no NAND)
One small resident task that alone writes firmware RAM for the mods, so mods turn on and off without a restart and a
failure is traced to a mod. A low-priority µITRON task blocked on a mailbox / event flag (no polling; one wake a second
at most for the health check), a few KB of code and stack in its own region; the agent, the menu and the boot
(MODS.INI) are its clients. Each mod is a list of words (address, stock, mod value, data or code, read at boot only),
checked before the write and read back after, as `./kp e2e mods` does from the host today.
- [ ] Measure on the KP which mods work live (`./kp e2e mods`): it decides how many mods the daemon can switch without a restart
- [ ] KP live: check the zebra mods' off → on direction in the next LV entry (this run only went on → off, since MODS.INI had them on at boot)
- [ ] KP check (owner): run `mjpeg.kphb` Preset 10 (`HW Bench`) first to record real HW JPEG ms/f and SD MB/s in `C:\KPHB\MJPEG.LOG`, then test `1080p60 Scope`, `3K 2x2 Bin`, `2K 24p`, `1080p50 True`, and `720p100`/`480p200` slow-mo (`docs/mjpeg-video.md`)
- [ ] Owner: decide on a firmware fix so encoder overload drops frames instead of hanging (`FUN_408e9b24`: a busy bank as a skipped frame, not stop bit 0x10; decision #23, QEMU first with a fake slow codec)
- [ ] KP (owner, decision #23: a new firmware mod): `mjpeg.kphb` (Gemini; owner approved and merged into emu-level1 2026-11-30; `docs/mjpeg-video.md` on that branch): `mjpeg.kphb` records MJPEG AVI with the hardware JPEG codec from the full-size LV buffer, around the H.264 level-4.1 limit (2K 24p, 2.5K 1:1 30p, 3K 7.5p, true 1080p50, 720p100 / 540p150 / 480p200 slow motion); `test_qemu_mjpeg` re-run green by Claude (6 clips, bench, stock instruction restored). Review notes: it patches `SelectSensorDriveMode` 0x406795CC (.text) at runtime, so pick the preset before the first LV entry (I-cache); QEMU has no sensor, so real frame rates, heat and SD speed are KP-only (run its HW Bench preset first); keep the Studio LV feed off while recording (it shares the JPEG codec); no sound. Test plan in that doc
- [ ] KP (owner): `movie_progressive` retired (merged into emu-level1 2026-11-30): sync the card from emu-level1, power-cycle, check PATCHER.LOG has `movie_progressive: retired, ignored` and `TOTAL ... err=0`, the menu's Mods tab has no "Movie 1080p60", and 1080/59.94i records 10 s
- [ ] KP: a longer 1080 take with `bitrate_factor_pct=150` (a minute or more) to rule out the encoder falling behind at x1.5
- [ ] KP (owner): check issue #2's fix on a FAT32 card: `./kp card SD --mode launcher`, power-cycle, GREEN+INFO opens the menu, an app from the list runs
- [ ] Loader: a `load_addr 0` (dyn_alloc) app's code block is freed after it ran, so a later pool block may run other code there (stale I-cache); keep it allocated or load it through `pool_block` (latent, checked 2026-11-29: only SYNC apps with load_addr 0 are freed, and every app build.py makes has a fixed link address; fix it when such an app appears, the loader has no room left)
- [ ] Review what each mod gives on the KP: `custom_image_mono` only reweights Muted into B&W while the KP has its own Monochrome with filters (drop it, or move it onto Monochrome?)
- [ ] KP (owner): USER Mode BOX with two lenses: save one box with each, change the lens, open it: "this lens" at the right box? (lens id read from the CC's RAM, seen only in QEMU)
- [ ] KP (owner): LV waveform in still and movie live view: easy to read? Does it slow live view down?
- [ ] Review the KPHB apps the same way: `lvhist` (live view histogram box) repeated the KP's own histogram (owner, 2026-11-27: not needed); zebra only changes the stock Highlight Alert threshold
- [ ] `crop_43_mode`: the KP's still menu has no aspect ratio (only JPEG L/M/S/XS), so the 4:3 L entry it patches is never used when shooting; check whether playback Crop (4:3 choice) reads the same table; then drop or rework the mod
- [ ] KP hang 2026-11-27 ~20:00 during `./kp e2e` mono A/B (Studio shots, DNG only, mono words on): two shots fine, the third: firmware log `PH OFF->ON` (keys woke it), no `New Mode Id 259`, `PH ON->OFF` 9 s later, then nothing; USB link lost; battery pull needed; CRASH.TXT unchanged (no caught fault). Same shape as the first Studio LV hang (`docs/usb-live.md`: idle `PH ON->OFF`, then a shot). Find in QEMU what a shutter key sequence does when it lands on a PowerHold transition. QEMU 2026-11-28: no hang in QEMU at any offset tried (d -700..+4058 ms around PH ON->OFF, sync and async SHOT, 90 s idle with auto power-off 30 min plus frame polling); the only lost shots (MTTCG, sync script) come from the AF sensor stub keeping SP high across PH OFF (`M100 No Connect`), an emulator gap, not on the KP; agent/server keys unchanged (`docs/kp-shots.md` "Shutter keys on a PowerHold transition")
- [ ] KP (with the owner) long-idle shot: `./kp studio --allow-shoot`, status screen, MF lens, Studio page closed; one shot `curl -X POST -d '{}' http://127.0.0.1:8732/api/shoot` (expect a file); hands off 15 s, shoot again; then hands off 90 s, shoot again; note file or not, then press MENU on the camera; save `ext/studio-session/<day>/camera.log`; a hang only after the 90 s idle points at the KP's long-idle state with USB (not modelled in QEMU)
- [ ] If the long-idle shot hangs on the KP: same 90 s idle, then one camera half press by hand before the Studio shot, to see whether a physical wake avoids it (Studio could then send a short half press and wait for PH ON before `SHOT`)
- [ ] KP (with the owner, pools: `curl -s -X POST -d '{"lines":["shell SYS_mplt"]}' http://127.0.0.1:8732/api/cmd`): `./kp studio`, read the pools once, take 5 Studio shots from the status screen (no LV), read them after each shot's download; a pool whose free total falls every shot is a leak, a falling largest block with a steady total is fragmentation
- [ ] KP (with the owner) safe mode: sync patcher/agent/menu from emu-level1 as one set to a launcher card with `MODS.INI`; (1) boot, status screen, wait 15 s: `C:\KPHB\BOOTING` is gone; (2) create an empty `C:\KPHB\BOOTING`, boot: `SAFE MODE` in the debug banner and in `PATCHER.LOG`, no mod effect, mark gone; (3) boot again: mods back
- [ ] KP (with the owner): sync PATCHER/AGENT as one set, run `crashtest` with mods on: blue screen and `CRASH.TXT` list them
- [ ] KP (owner): sync PATCHER, AGENT and MENU as one set; in the Mods tab turn `zebra_high` on, enter LV with Highlight Alert on: the threshold changed without a restart; All off, enter LV again: stock (needs the I-cache part, which QEMU cannot show)
- [ ] KP (owner): the same from Studio's Mods card (Developer), then Save, power-cycle: the saved mods are on
- [ ] KP (owner): check whether `afc_sensitivity` and `astrotracer_speed_pct` take effect live (they run on the CC core, whose I-cache the patcher does not reach), then set their class in `patcher.c` `g_mods[]`
