# Shots, hangs and memory on the KP over USB

Investigations of Studio/agent shots, KP hangs and pool memory, moved out of `docs/usb-live.md` on 2026-11-28 (the USB architecture stays there).

## Shutter over PTP: GUI stuck on mode 259 after an agent shot (2026-11-26, fixed in QEMU, KP check open)

**What happened on the KP** (agent proto v2, server v2). `POST /api/shoot` (async `KPHB_CMD`: `hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`; frame polling paused) took `C:\DCIM\101_2611\IMGP4426.DNG` (32 MB, complete). Then the GUI stayed on mode 259 (startup mode) for minutes: LCD black, the camera's own buttons did nothing, `live` and half press from the agent did nothing, `/api/key` timed out for a while. Agent, USB PTP and `ping` kept working, uptime kept growing (no reboot). Firmware log (ms): `[11356] PH ON->OFF.` (idle, PowerHoldService), then `[2565783] PH OFF->ON.` `[2566106] SKIP ExcuteWaveDetectExposure` `[2566108] New Mode Id 259` `[2566469] ## RAW ENCODE OK ( 29 MB) 058 percent ##` `[2567398] CANCEL ExcuteWaveDetectExposure` `[2568665] [DRAM] 0: 649863168(596787200)` and nothing after. The same keys through `./kp usb shoot` had not fired (AF did not lock) and had not hung.

**Root cause: the agent drove the CC's key emulation backwards and never ended it.**
- `FW_KEY_EMULATE` 0x40a57538 → `FUN_40374b78` (DC) only formats `"sw_swr %d"` and sends it to the CC's shell (`FUN_4073ec20` → ring write `FUN_40490008`); the CC's `SW_swr` (0x400d4b58) / `SW_sws` (0x400d4a5c) call `FUN_400d41c0` → `FUN_400d1f34`, which adds one record per switch to the CC's `KeyEmulate` list (constructor `FUN_400d19c4`). Values: 0, 1, 2 (click), 0xFF (`FUN_400d1f10`); a new record replaces the old one of the same switch (`FUN_400d1d50`).
- Every CC scan `FUN_400d2220` reads the 16-byte switch block, applies each record and writes it back: 0 clears the switch bit, 1 sets it; 0xFF calls `FUN_400d1714(id, 0xFF)` and deletes the record. Records with 0 or 1 are never deleted. A single-bit switch is pressed while its bit is 0 (`emu/kp/keys.py`; QEMU: MENU held clears 0x40 of byte 5 at 0x41300020, sws clears 0x10). So **0 = down, 1 = up, 0xFF = end, the hardware owns the key again**.
- For swr, `FUN_400d1714` also drives the pin itself: 0 makes P0.5 an output (0xD0002100 bit 5) and drives it low (0xD0002000 bit 5), which is an electrical full press (kp-keys: swr = P0.5 low); 1 drives it high; 0xFF makes it an input again. afstart and door are driven as pins the same way (their own port objects at +0x28 and +0x30).
- The agent sent `hold` = 1 and `release` = 0, so `hold sws`/`hold swr` were "up", and `release swr` drove P0.5 low for ever: the shot fired on the *release*, and the shutter then stayed fully pressed, with sws "pressed" in the block too. Every `press KEY` likewise left KEY emulated as down, masking the physical key. gdb on QEMU (`break *0x400d1714` on the CC) after the old sequence: `APPLY swr val=0`, PDR0 0x8f (bit 5 low), DDR0 0x24 (bit 5 output), every scan, for good.
- That also explains the KP's `./kp usb shoot`: the shot depends on AF locking with sws really down, which it never was; whether it fired was luck of focus priority.

**Fix (agent, `mods/assets/kphb/agent.c`):** `hold` = 0, `release` = 1 then 0xFF, `press` = 0, wait, 1, 0xFF. The CC applies each value for 3 scans before it takes the next (`FUN_400d1f34` waits for state 0), so the GUI always sees the release edge before the hardware gets the key back. The fd/rd dials are unchanged (their records delete themselves). `dial md` and `dial sfd` are positions; see "Keys, levers and dials".

**Proof in QEMU** (`tests/test_qemu_shutter.py`, launcher card + emulator link, `lens=kaf`, status screen): a shot by QEMU's keys and then one by the agent's async `KPHB_CMD` both go 259 -> 4 -> 1 (QEMU keys 1.9 s, agent 2.3 s of guest time to mode 1), both files on the card, power hold goes ON->OFF ~2 s later as with QEMU keys, QEMU's MENU opens mode 74 afterwards, and also after an agent `press menu`. With the old agent the same test fails: `modes [259]`, stuck; `tests/test_studio_emu.py` with the old agent ends with `gui_mode 259`, agent up, uptime growing, as on the KP.

**Checked on the KP (2026-11-26):** the new agent shot twice from the status screen with KP Studio (`IMGP4427.DNG`, `IMGP4428.DNG`): GUI 259 -> 4 -> 1 in about 2.3 s, and MENU by the agent and the physical MENU worked afterwards. A shot from live view is not tested on the KP yet.

**Until the KP check (kept for the history):** the server refuses `/api/shoot`, stack and interval jobs and `/api/key swr` on a real USB camera unless started with `--allow-shoot` (QEMU `--emu` and `--demo` shoot); `./kp usb shoot` exits on USB unless `--force`. The camera still has the old agent until `AGENT.KPHB` is deployed. With it every agent key press stays down (the physical key stays masked until power-off), and every `release swr` is a full press held for ever: the server sends one when it stops (SIGINT/SIGTERM), when a job ends (pull too) and when the last client leaves holding keys. So deploy the new agent before running the server on the KP again.

## Shutter over PTP: the reboot on the KP (2026-11-26, open)

**What happened on the KP.** The KP Studio server of `7825f62` shot with one synchronous `KPHB_CMD` (`hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`) and polled `KPHB_FRAME` between commands. The camera rebooted: USB "Fault", agent uptime reset, no file. The same keys through `./kp usb shoot` (no polling) did not crash, but the shutter did not fire either (AF did not lock). So no shot over PTP has been seen on the KP yet, and the cause is not known.

**QEMU over the emulator link** (the agent, the stock PTP holder and the key path are the same as on the KP; status screen, `lens=kaf`; every shot waits until the camera is back on mode 1):
| Shot | Polling | File | Reboot |
|---|---|---|---|
| sync `KPHB_CMD` | none | yes | no |
| sync `KPHB_CMD` | `KPHB_FRAME` right after the command returns (~1000 frames in 4 s, modes 4, 0, 1, 259) | yes | no |
| async `KPHB_CMD` (P1 bit 0) | `KPHB_FRAME` during the whole capture (~430 frames, modes 1, 0, 259; `lv_len` 0 in modes 0/259) | yes | no |
- Agent uptime only grew, and there was no exception, abort or new assert. The only asserts were `LastCommand_StandbyExposure==false` and `0` on DspCore. They also come in a stock QEMU capture by QEMU keys with no agent, with the agent and no PTP, and with the PTP session up. All three give the same modes, 259 -> 4 -> 1, and the same file.
- A shot from live view (mode 3) now writes the file in QEMU (`tests/test_qemu_lv_capture.py`, `lens=kaf`: 259 -> 4 -> 3, `IMGP0001.JPG` 6016x4000, live view runs again). The cause was contrast AF, not the capture path. With an AF lens, the half press runs the DC's contrast-AF search (`ContrastAfService`, frame wait `FUN_405ce3d4`), and focus priority drops the full press unless it ends in focus (`FUN_405c7c60`: `+0xbf90` set -> result `+0x154` = 1, else 2). QEMU now models the AF detect unit (per-area Y, H, V at 0x20042400 + 0x80i from the live-view frame, blurred by the distance of the lens from QOM `/machine/kp-af` `target`) and the DC's own body-motor drive (`FocusService`, UDC ch 3), so the search really finds focus (`docs/af-loop-model.md` 4.1, `tests/test_qemu_lv_af.py`); the earlier forced in-focus shortcut is gone. In the test the search takes 1.5 to 6 guest s, so a full press within about 1.5 s of the half press is still ignored, as focus priority does: the Studio's `sleep 400` is too short in QEMU too. (The Studio now waits for the AF result in LV: see "Studio shot from live view with an AF lens" below.) On a flat picture the search ends out of focus and no shot is taken. `dwBufferAddress` (`AhipService::FdStart`, face detection has no buffer) comes on every entry into live view, with or without a shot. `LiveviewApertureControl Error 2` (`FUN_40358cb0`: the 100 ms wait `FUN_40358bc8` timed out) is logged after the return to mode 3. Neither one stops the shot.
- After a shot by agent keys, QEMU's GUI goes 4 -> 1 -> 259 and stays on 259 for about 30 s. With QEMU's own keys it goes 259 -> 4 -> 1. Explained above: the old agent's `release swr` held P0.5 low (fixed).
- QEMU cannot test (b). The hostlink answers OpenSession itself and moves containers without mwusb or the USB device stack, so there is no interrupt endpoint and no real USB session.

**Firmware reading** (`unpacked/decomp/`):
- The stock PTP stack registers only four events, in `FUN_40a096d4`: 0x4003 ObjectRemoved, 0x4004 StoreAdded, 0x4005 StoreRemoved and 0xC101 (live-view frame created). `CreatePtpEvents` 0x40a09794 builds just those. Nothing sends ObjectAdded (0x4002) or CaptureComplete (0x400D).
- `FUN_409e7214` sets 0x4009 RequestObjectTransfer. `FUN_409e7250` looks the code up in that table, finds nothing and returns. Event sending (`FUN_40a2a90c`) runs on the PTP side; the capture side only sets a code and a flag. Nothing found waits on the PTP task or on a transaction.
- `assert` (`_global/assert_40742290.c`) only logs. A reboot needs a CPU exception (data abort, undefined instruction) or a watchdog; their handlers are not traced yet.
- `ReleaseCheckService` (`Create` 0x4045c208, `vfunc_3` 0x4045c4d4) reads no ExtCom or USB state. A tether path exists (`TetherFileService::GetCandidateFileInfoCapture` 0x40927278, `TetherFileSequencer`); what turns it on is not known.
- During capture `ScreenLcdController::ChangeDisplaySettingVram` (0x406c3890) switches the VRAM layer off. `UpdateDriverDataAddress` (0x406c3c18) can write layer address 0. `KPHB_FRAME` skips 0 addresses and inactive layers, but not a stale non-zero address read while the registers are rewritten. `KPHB_INFO` and `KPHB_FRAME` also read the LCD MMIO registers themselves. On silicon, a read from a gated block can fault; QEMU always answers.
- `PtpExtendBuffer` (16 MB) comes from Pool 0, the same pool capture uses. A capture peaks at +47 MB, with about 423 MB of Pool 0 untouched (`docs/stage4-stage6.md`), so it should not starve capture (inference).

**What the server does now (all three causes covered).** `POST /api/shoot` and every job shot:
1. List the newest DCIM folders, while the camera rests.
2. Stop frame polling and the status tick, so there are no LCD reads and no storage ops.
3. Send the keys as an async `KPHB_CMD`, so the PTP op returns at once and no op stays open during the capture.
4. Poll only `KPHB_CMD_RES` (agent memory) until the keys are done.
5. Read the GUI mode with the agent's `ping`, not `KPHB_INFO` (no LCD registers), until it is on a resting mode (1, 2, 3, 74, 190, 191) twice 200 ms apart, or for at most 5 s.
6. Resume polling, list again, and wait until the new file's size stops changing.
`tests/test_studio_emu.py` checks that the feed pauses and that the file is on the card.

**Still needs the real camera:**
- A shot from live view and one from the status screen with `./kp studio` (async keys, no polling). Note whether the file appears, whether the camera stays up, and the GUI modes it passes through (`/ws/events` state).
- If it still reboots, read `PATCHER.LOG` and the firmware log for an exception before the reset, and try the same keys with `./kp usb do` and the cable pulled during the shot. That separates the PTP session from the agent's keys.
- If it does not reboot, poll `KPHB_FRAME` during a capture on purpose, once, to test (a).
- Whether AF locks with `hold sws` in live view (`sleep 400` may be too short for contrast AF; a longer half press, or MF, for the first test).

## Shutter keys on a PowerHold transition (QEMU, 2026-11-28: hang not reproduced)

**The KP case** (`ext/studio-session/2026-11-27/camera.log`, lines ~2112-2136): shots at 721.7 s and 737.2 s fine (PH OFF 10-12 s before each), then 88 s with no keys and no frames (`[F] gap 197126`: Studio polled frames again just before), `[830251] PH OFF->ON.`, no mode 259, `[839355] PH ON->OFF.`, then the next boot. No `TriggerShutDown(1)` in any KP log with USB (auto power-off does not fire while connected). The first Studio hang (old agent) was also a shot after a long idle (2554 s).

**PowerHold** is the CC main loop `FUN_40023e50` (1 ms): `FUN_400cdf64` OFF->ON (AF sensor pull-up check `FUN_4005e118`, lens/AF power, ~6 ms of waits) and `FUN_400cdff4` ON->OFF (~62 ms of waits, inline: a key in that window is only seen later). Off ~10.3 s after a half press ends (icount; 8.9-10.3 s under MTTCG), ~2 s after a shot is back on mode 1.

**Tried** (Studio `SHOT` through the agent, emulator link, launcher card, `lens=kaf`, status screen; `d` = shot's `hold sws` minus the wake half press's `PH ON->OFF`, from agent `ping` ticks and the CC log stamps):
| Run | Offsets | Result |
|---|---|---|
| icount, one sync script (wake, sleep, SHOT) | d -700, -665 (shot keeps PH on), +109, +450 | 4/4 shots 259 -> 4 -> 1 |
| MTTCG, async SHOT sent when `PH ON->OFF` shows, `sleep X` first | X 0, 100, 450, 450, 900, 2000, 4000 (d +69 .. +4058) | 7/7 shots |
| MTTCG, one sync script | 6 x d < -500 (PH still on); then d +449, +835, +927 (run 1), +693, +552 (run 2) | 6/6 shots, then 5/5 **no shot**, `PH ON->OFF` ~9 s after |
| same, QEMU with the PPU pool fix of 13:14 (run 3) | 5 x, all before the off (PH on ~10 s that run) | 5/5 shots, no M100 line |
| icount, auto power-off 30 min, 90 s idle, 20 `KPHB_FRAME`, SHOT | twice | 2/2 shots |
After every trial: agent `ping` mode=1, QEMU MENU (74) and a QEMU-key shot worked. No hang, no fault in any run.

**The lost shots are an emulator gap**: every one has `AFSENSOR_SP_PULL_UP_CHECK_ERROR M100 No Connect` at its `PH OFF->ON` (the check reads the AF sensor's SP line with the pull-up on). `kp-stub-afsensor.c` keeps SP at the last SIO register 0xFD value and only clears it at machine reset, while the real sensor loses power at PH OFF; under MTTCG an ON->OFF lands with SP high, and from then on AF cannot run and the full press is dropped (focus priority, inference). Same log shape as the KP (OFF->ON, no 259, ON->OFF ~9 s later), but the KP log has no M100 line and the QEMU camera stays up. So QEMU shows no key timing at a PH transition that hangs or loses a shot; the agent and server keys are unchanged. Not modelled: USB/mwusb (the hostlink bypasses it), the real AF sensor and lens power, the KP's state after a long idle with USB connected.

## The `[DRAM] 0: A(B)` line: Pool 0 free and largest free block, no leak (2026-11-28, static + KP logs)

- Printer: `DRAM::fn_4073b1bc` (0x4073b1bc), format `[DRAM] 0: %d(%d)`, called once at the end of a capture's post-processing by `FUN_4063c9b8` (0x4063c9b8, CaptureProcessService, after `OnStoreDustAlertCalibrationData`).
- Path: `FUN_4073b194` -> `FUN_4073d92c(mgr, 0, &A, &B)` (pool index 0 of the 11-entry table that `FUN_4073d4e0` builds with `acre_mpl`) -> `ref_mpl` (0x4043e9e4). `ref_mpl` walks the pool's free list: **A = sum of all free blocks (fmplsz), B = largest free block (fblksz)**, both in bytes. Pool 0 is `IMAGE`, the pool `MemoryPool::Alloc_2` (0x4073d680) / `FUN_4073d7d0` (free) and our `api->alloc` use.
- KP logs (`ext/studio-session/2026-11-27`, `-28/camera.log`): after the first PTP session A drops once 699573248 -> 649863168 (47.4 MB taken for good, ~150 s after boot, before any shot; owner not traced; the 16 MB `PtpExtendBuffer` may be part of it). From then on **A is the same after every shot** (649863168 in the evening session through 531 -> 414 -> 211 -> 168 MB of B; 649731072 in the afternoon, 649407488 -> 649275392 on 11-28, a 132 KB step once). A real leak would lower A; it does not.
- B goes both ways: 218 -> 328 -> 428 -> 488 -> 428 -> 428 MB (afternoon), 168 MB at 741 s and back to 569 MB at 1675 s. So it is **fragmentation**: a block that survives a capture (same size each time, new address, e.g. a last-image or review buffer) splits the free range; the next capture can merge it again.
- Not near starving: the smallest B seen, 168 MB, is far above the biggest single capture block (57 MB, `docs/stage4-stage6.md`; RAW ~29 MB). The first Studio LV hang printed `[DRAM] 0: 649863168(596787200)` (B = 569 MB) right before it stopped, and the mono A/B hang (2026-11-27) never reached a capture. Pool 0 does not explain either hang.
- Our side allocates nothing per shot: the agent takes its 128 KB JPEG buffer (`jpg_buf_init`), the hostlink task stack and the USB task stack once; the server's list/GetObject path leaves no Pool 0 block (A unchanged at the next shot).
- Not covered: the other 10 pools (`SYS_mplt` 0x40469c10 prints all of them on the debug shell); a leak there would not show in this line.
- All pools on demand (2026-11-29, QEMU): the agent's `shell SYS_mplt` prints the 12 variable-size pools (unknown, IMAGE, PPU, IQ, FACEDETECT, CAPTURERECIPE, WLAN, USB, FILE, AUDIO, NEWOPERATOR, SYSTEM) with size, used, free and gettable bytes; `shell SYS_mplt N` gives pool N's detail. From Studio: `POST /api/cmd {"lines":["shell SYS_mplt"]}`. QEMU after boot: IMAGE 715853824 free, USB 41060 free of 524288.

## Shutter readiness from PowerHold sleep (`StateInformationService` + `ReleaseService`, 2026-11-29)

**Why `PH OFF->ON.` + fixed sleep failed on the KP:**
- `[code]` `PH OFF->ON.` is logged at the *start* of CC wake (`FUN_400cdf64`), while the CC is still inside its standby loop (`FUN_40023e50`, `cc_ctrl+0x173 == 0`). `StateInformationService` id `0x04` (`IsPowerHoldOn`, `byte[0] & 0x80`, built by `FUN_4002243c`) only flips to `1` at `FUN_40023e50` line 141 after standby exit completes.
- `[code]` Immediately after standby exit, `FUN_40025fb4` sets `cc_ctrl+0x1a7 = 1` during post-wake lens/AF/LCD init, which holds **`StateInformationService` id `0x21` (`byte[4] & 0x80`, CC release-inhibit)** high (`1`). The same bit stays `1` whenever `AfService+0xfd == 0` (focus-priority AF not yet locked, `FUN_4005b374`), `AfService+0xfe == 1` (AF/AE busy), `FUN_400223cc != 0` (SR/aperture not ready), or `PowerHoldService+0x5f == 0`.
- `[code]` On the DC, `ReleaseCheckService` (`0x404607a0`) handles the `swr` pin interrupt (EventFlag `0x08`) by calling `FUN_4045eb5c`, which blocks release if:
  1. `!lv_af && cc_inhibit` (`StateInfo` id `0x26 == 0` and id `0x21 == 1`),
  2. `FUN_40355a88(ReleaseService, 0) == 0` (`ReleaseService` `+0x39/+0x3a/+0x3b` not all 1, or `+0x38 != 0 && +0x3c == 0`), or
  3. `FUN_4045e800` (`DspStateInfo` id 1 in `{7, 8, 0x10}`) / strobe charging / `rcs+0xd1 != 0`.
  If `FUN_4045eb5c` returns `0` for the entire 150 ms `swr` hold, the shot is silently dropped.
- `[code]` `CANCEL ExcuteWaveDetectExposure` (`AeSensorService` `FUN_40668a30`) is *cancelled by* capture start (6–24 ms before `New Mode Id 259` in KP logs) or by `PH ON->OFF.`, not awaited by `ReleaseCheckService`.
- `[code]` In contrast, remote release (`ReleaseCheckService` EventFlag `0x200` / `0x400`, used by `0x9011` full path) calls `FUN_40460698(1)` (wakes PowerHold) and loops up to 320 times polling `StateInfo` id `0x21`, `ReleaseService`, and strobe before firing.

**Real readiness signal (`KPHB_PEEK`, fw 1.31):**
- `StateInformationService`: `CameraInformationServiceFactory` (`0x41049d84`) slot `+0x08`, vtable `0x40e200fc`, double-buffered at `+0x04/+0x08`, index at `+0x0c` (bit 15 = write in progress), 6 bytes at `*(buf) + 4`:
  - `byte[0] & 0x80` (`id 0x04`): `ph_on` (`IsPowerHoldOn`)
  - `byte[0] & 0x20` (`id 0x02`): `af_ok`
  - `byte[2] & 0x40` (`id 0x11`): `busy_11` (waited to clear by `ReleaseCheckService::FUN_40460724`)
  - `byte[4] & 0x80` (`id 0x21`): `cc_inhibit` (CC release-inhibit)
  - `byte[5] & 0x40` (`id 0x26`): `lv_af` (LV / DC AF access mode, `SendAfAccessReq`)
- `ReleaseService`: `*(0x410543ac + 4)`, vtable `0x40e07d40`, 5 bytes at `+0x38..+0x3d`:
  - `rel_ok = (+0x39 != 0) && (+0x3a != 0) && (+0x3b != 0) && (+0x38 == 0 || +0x3c != 0)`
- Ready predicate: `ph_on && !busy_11 && (lv_af || !cc_inhibit) && rel_ok`.

**Verified in QEMU (`tests/test_qemu_ptp_capture.py`, `mode=icount`, `lens=kaf`) `[QEMU]`:**
- Awake mode 1 (no `sws`): `State = 80 00 00 00 81 00` (`ph_on=1, cc_inhibit=1, lv_af=0`), `Rel[38..3b] = 00 01 01 01`.
- Awake lever LV mode 3: `State = 80 00 00 00 81 40` (`ph_on=1, cc_inhibit=1, lv_af=1`).
- After `PH ON->OFF.`: `State = 00 00 00 00 81 00` (`ph_on=0, cc_inhibit=1`).
- After `hold sws` from `PH ON->OFF.`: `State = a0 00 00 00 01 00` (`ph_on=1, af_ok=1, cc_inhibit=0`), `Rel[38..3b] = 00 01 01 01`. Sending `hold swr, sleep 150, release swr, release sws` fires `259 -> 4 -> 1`, writes `IMGP0001.JPG`, and physical `MENU` still opens mode 74 afterwards.

**Studio implementation (`studio/server/src/exposure.rs`, `jobs.rs`):**
- Replaced the 1 s `camera.log` `PH ON` polling + 1.5 s blind sleep with direct `KPHB_PEEK` polling of `ShotReadiness` every 50 ms (up to 3.5 s from sleep, 2.0 s awake) behind `--allow-shoot`, keeping `hub.shooting = true` across the whole wake+release sequence.
- In awake LV (`lv_af == true`) with an AF lens, waits for the contrast-AF result (next section); with MF it keeps the standard `SHOT` (`sleep 400`). If vtables do not match (`--demo` or other fw), falls back cleanly to the previous sequence.
- **Not modelled in QEMU (needs real KP verification):** real lens/AF sensor power-up latency after `PH OFF->ON.`, AF hunting duration in OVF focus-priority, and real USB/mwusb timing. See KP test plan in the handoff/PR notes.

## Studio shot from live view with an AF lens (2026-11-29, QEMU; KP check open)

- `[QEMU]` In live view the `ShotReadiness` bytes do not move during the contrast-AF search: `StateInformationService` stays `80 00 00 00 81 40` (`af_ok` never set) and `ReleaseService` stays `00 01 01 01 00` from the half press to the result, in focus or not (50 ms polls, `lens=kaf`, icount). None of them marks the end of AF.
- `[code]` `ContrastAfService` = `*(0x4104b548 + 4)` (package from `FUN_405728ac`, vtable `0x40e0e970`). `FUN_405c7c60` (called by `FUN_405c7e00`, the search end, which then sets `+0xbf86 = 1`) writes `+0x146 = 1` and the result `+0x154` = 1 in focus (`+0xbf90` set) or 2.
- `[QEMU]` `+0x154` is the signal: the half press resets it to 0 (about 220 ms after `hold sws` when it held an old result; `+0xbf86` goes 0 at the same time), it stays 0 through the search and becomes 1 at the end in focus (subject 400 pulses away: 1.27 guest s; the firmware's focus beep `[AUDIO] play` follows ~100 ms later) or 2 out of focus (grey picture: 7.9 guest s, no beep). It then keeps that value until the next half press. The QEMU `liveview: contrast AF` line hooks the same function.
- `[QEMU]` MF: with a KA lens or no lens, `cc_inhibit` is 0 in LV (`80 00 00 00 01 40`) and `+0x154` never changes on a half press (no search). With an AF lens it is 1 (`... 81 40`).
- `[code]` `jobs.rs`: LV, ready, `cc_inhibit` and a recognised `ContrastAfService` -> `hold sws`, poll every 50 ms until `+0x154` has been 0 and then is non-zero (at least 400 ms, at most 8 s), then `SHOT_RELEASE`. Out of focus or a timeout still presses (focus priority may drop it; logged as `shot: live-view AF ...`). MF (`cc_inhibit` 0) or an unknown service keeps `SHOT`.
- `[QEMU]` `tests/test_qemu_lv_af_shot.py`: `/api/shoot` in LV writes `IMGP0001.JPG` (server: `live-view AF in focus after ~3.9 s` host time). The same test with the previous server binary (fixed 400 ms half press) returns `file: null`.
- `[QEMU]` Stress through `kp-studio --emu` (2026-11-30, MTTCG, today's QEMU, one /ws/feed client, `/api/shoot` 0.5 / 3 / 13 s apart): emu-level1 (fixed 400 ms half press) status screen **20/20**, live view **14/20** (flags 15) and **9/12** (flags 79 = OSD + HW JPEG). Every LV miss is the race: the guest log shows `contrast AF in focus` ~0.75 s after the request but no `New Mode Id 259` (the full press came first), or `contrast AF out of focus` 0.6..0.8 s after it, a few pulses from the subject (the half press released mid-search; a search that gives up takes ~8 s). No miss stuck in 259 or fell to mode 0, also with flags 79 from boot via `./kp emu-link` (15/15 with this branch). With this branch merged: status **20/20**, LV **20/20** (flags 79), all `live-view AF in focus`. `tests/test_qemu_lv_af_shot.py` failed 3/3 under icount (`no search seen after ~3 s`: the guest runs ~4x slower than the host-time `LV_AF_FRESH` cap) and passes 3/3 under MTTCG, which it now uses.
- Open on the KP: whether `cc_inhibit` is 0 in LV with an AF lens on the body's MF switch, and with AF.C in LV (no reset of `+0x154` there means an 8 s wait before the press); how fast the real search ends (a search under ~100 ms could pass between two polls, which also means the 8 s wait).
