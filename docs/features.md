# Sony-style features: feasibility on fw 1.31

Source: strings, symbols and disassembly of `unpacked/main.bin`, plus emulator runs, 2026-11-25.
Each rating rests on what the firmware already contains. **Verified** means the code ran in the emulator, **read** means it was read from the disassembly, **inferred** means it follows from names or strings only.
Effort: S = a few patched bytes, M = small code changes in existing paths, L = new code injected into the image, XL = new code plus hardware limits or unknowns. Written before anything had run on a camera; what has been built since is in the next table.

## Built since (2026-12-23)

| # | Feature | Where it is now |
|---|---|---|
| 1 | Zebra | runtime mods `zebra_high`, `zebra_low`; `mods/zebra.py` |
| 2 | Higher bitrate | runtime mod `bitrate_factor_pct`; past H.264: the MJPEG Video app |
| 3 | Movie AF | runtime mods `movie_af_speed`, `movie_af_wobble_pct` |
| 4 | 25-minute cap | runtime mod `no_25min_limit` |
| 5 | Custom buttons | in part: the app Fx While Pressed |
| 6 | AF tracking, eyes | in part: runtime mod `eye_af_side`, app LV Tracker |
| 7 | Histogram in video | the app LV waveform, also in movie standby |

Slow motion, 2K to 3K, pre-record, focus stacks, time-lapse, Live ND, HDR and star stacks are apps too ([apps](apps.md)). What has been seen on a real KP: [mods](mods.md) "Live switching" and [handoff](handoff.md).

## Ranking by value / effort

| # | Feature | Effort | Risk | Built on | Main blocker |
|---|---|---|---|---|---|
| 1 | Zebra-like highlight / shadow warning with a chosen threshold | S (done) | low | `mods/zebra.py`, hardware luminance alarm in the display block | it blinks a solid colour, it does not draw stripes; behaviour while recording not traced |
| 2 | Higher bitrate | S (done) | medium | `docs/bitrate.md` | encoder and card throughput, shorter clips |
| 3 | Faster, calmer movie AF | S | low–medium | per-lens movie speed table, wobble step (`docs/af.md`) | must be tuned per lens on the camera |
| 4 | Longer clips: lift the 25-minute cap | S (done) | medium (heat) | `docs/bitrate.md` | the 4 GB cap ends most clips first |
| 5 | Custom button mapping | M | low | Fx1–Fx3 dispatch `GuiSwitchState::SwitchFunctionFx1/2/3` 0x40652498..,  `GetButtonCustom` 0x40718c3c | new entries in the menus are L |
| 6 | AF tracking UX (frame look, face / eye info) | S–M | low | hardware face frames 0x4064eeb4.., `FaceDetectionService`, eye data in `ContrastAfService` | tracking during movie AF-C not traced |
| 7 | Histogram in video | M | medium | `GuiHistogram` 0x408f49e8.., "LiveViewHistogram" in `LiveViewInformationService` | screen layout of the movie mode not mapped; CPU load while recording |
| 8 | Focus peaking: stronger or different edges | M | low | two live-view tuning sets for focus assist (leads only) | no colour overlay exists; coloured peaking is L–XL |
| 9 | Clips over 4 GB / file split | L | high | exFAT driver is present | 4 GB policy in `MovieService`, MOV offsets, no split code |
| 10 | Flat / log picture profile | L | medium | "Flat" custom image exists; `GammaService`, `ToneControlService` | where the gamma tables are selected is not mapped |
| 11 | Audio level meters | L | medium | `AudioDriver` codec controls | no meter code or data path found |
| 12 | False colour | XL | high | only the two-level luminance alarm | needs per-pixel processing of the display image |
| 13 | Punch-in magnification while recording | XL | high | `ZoomProcess`, display scaler | the zoom crops the stream that is being encoded; the display buffer is 720x480 |
| 14 | Home Wi-Fi client mode (STA) — deferred / end-of-roadmap | L | medium | Marvell 88W8801 SDIO (`14.68.36.p45`, `uapsta` family), KASAGO TCP/IP, `HTTPd` (`/v1/*`) + KPHB loader | stock `WLD_ss*` driver is AP-only (no `wlan_ops_sta_*`); cannot test real radio in emulator |

## 1. Zebra-like exposure warning

Done: `mods/zebra.py` (one constant, `HIGH = 235`). The display block has a hardware luminance alarm, and the firmware already drives it for the highlight alert.

**Registers** (main input block, base 0x200c0000 HDMI, 0x200c4000 LCD; names from `GUI_lcdreg` 0x4037b83c; setters in `DiplayDmaDriverBase`, read):

| Offset | Content | Setter |
|---|---|---|
| +0x310 | bits 15..0: high threshold as Y << 8, the low byte filled with 0xff for 8-bit input (IDT & 0xf = 4); bits 31..16: low threshold as Y << 8. Off = 0xffff / 0 | 0x4064de3c, 0x4064de80 |
| +0x318 | bit 0: high alarm on; bits 31..16: its colour Y << 8 | 0x4064dec4, 0x4064dee0 |
| +0x31c | high colour: Cb << 8 in bits 15..0, Cr << 8 in bits 31..16 | 0x4064dee0 |
| +0x320, +0x324 | the same for the low alarm | 0x4064df28, 0x4064df44 |
| +0x328 | blink: bits 5..0 and 13..8, both "frames − 1" | 0x4064df8c |

- Compare direction (inferred from the "off" values, which must never match): a pixel blinks when luma > high or luma < low. So `HIGH = 235` flags 236..255.
- `ScreenLcdController` 0x406c531c `(this, enable, params)` writes both blink fields as 60 / 2 − 1 = 29 (`0x4037668c` returns 60): 30 frames on, 30 off at 60 Hz. `ScreenHdmiController::SetLevelAlarm` 0x406c217c takes the count from its output mode (15, 12, 30 or 25 frames). Both alarm bits follow `params[0]`, so high and low are always switched together; the low one is harmless while its threshold is 0.
- `ScreenControl` 0x4072e87c `(this, 1, high, low, [sp] = colour index, [sp+4] = colour index)` caches the last values at +0x80..+0x89 and calls both controllers; 0x4072e964 turns the alarm off. The colours come from the table at ScreenControl + 0x5c1 + 4 × index. Seen in the level-2 run: index 0x15 = Y 111, Cb 93, Cr 230 (red) for the high alarm, index 0x17 = Y 225, Cb 0, Cr 148 (yellow) for the low one.

**When the firmware turns it on** (read):
- `LiveViewMode`, both still live view and movie: 0x40522228 (display state 1, when its byte +0x104 is 1 and `LiveViewUiState` +0x889f, "live view running", is set) and event 7 of 0x405270bc (state 1, +0x58 = 1, +0x104 = 1). Both pass high = 254 and low = 0 from the bytes at 0x40d97950 / 0x40d97951, so only clipped pixels blink.
- `LiveViewMode` +0x104 is set when the mode starts (0x40524b74) from 0x40713a14: setting **0x8e** in still live view or **0x1c7** in movie mode (the Highlight Alert items of the two menus; 0x8e is also read by a still menu screen at 0x407d75a4, 0x1c7 by a movie one at 0x40805e78), forced to 0 when setting 0x90 (still) or 0x1bd (movie) is on. 0x90 is Focus Peaking ("Kontrola ostrości" in the Polish menu: still menu 1 → live view AF, next to 0x8f and 0x9e; `ContrastAfSettingMode`): two peaking options (the first is 1) and OFF = 0, checked on the KP 2026-11-27; it is also read by `ActionRelatedToContrastAf` and the INFO control panel. While it is on, Histogram and Highlight Alert are greyed out in the live view menu.
- Off: 0x40522a44 (display state 5/6), 0x405258ac (mode end), 0x406cd2b0 (live view stops), 0x4052b824.
- Playback uses the same shared bytes: instant review `ImageViewMode` 0x407501e0 and the playback modes 0x40873ca4, 0x40875c68.

**Movie mode does not disable it.** It reads its own setting, 0x1c7, which is the movie menu's Highlight Alert. Display states 5 and 6 are traced below.

### Movie standby and recording: alarm, histogram, tracking (read, static)

`LiveViewMode` keeps a display state byte at +0x43. Writers: 0x40522228 sets 1 (live view shown), 0x40522850 sets 2, 0x4052265c sets 3, 0x40526ef4 / 0x405254c0 set 4, 0x40522a44 sets 5 or 6, and 0 means not started. The movie flag is +0x41 (1 = movie live view, from `FUN_4070b1e8` = shooting mode 0x1e).

- **Display states 5 and 6 are "live view not shown" states, not recording states.** 0x40522a44 sets 6 if the live view is running (`FUN_406cd2a0`), else 5 when called at mode start. It clears the overlay flags (+0x20, +0x21 of the draw block), calls `ScreenControl` 0x4072e964 (alarm off), and arms a 60 s timer (60000 at +0x3c). So yes: they switch the alarm off.
- **Nothing in the REC path calls it.** The only callers are the mode start 0x40524a44 (start reason 1, 2 or 6) and GUI message 0x3e9 with parameter 6 in 0x40526944. No code in `OnActionRequest(7)` or `UpdateMovieSequence` writes +0x43. So while a clip is recorded the state stays 1 and the alarm stays on. [G] reasons 1, 2, 6 are "enter without live view" cases (for example the viewfinder is in use); the callers of the message were not traced.
- **Alarm.** On only in state 1 with +0x104 = 1 (0x40522228, event 7 of 0x405270bc). Movie standby and REC are state 1 with +0x41 = 1, so setting 0x1c7 decides. Off at 0x40522a44 (states 5/6), 0x405258ac (mode end), 0x406cd2b0 (live view stops). Correction to the list above: 0x4052b824 belongs to `WLanLiveViewMode`.
- **Histogram.** The on-screen histogram is refreshed by 0x4051d9f8, called from the big refresh 0x40520ae8. It shows when the state is 1, 5 or 6 (`FUN_4051ab80` 0x4051ab80) and `FUN_40713928` is true: setting 0x8d in still mode, 0x1c6 in movie mode (movie menu's own histogram item). The 256 bins come from `LiveViewUiState` + 0x88bc (`FUN_406cdd6c`). So movie mode has it, it follows its own setting, and states 5/6 do not hide it. 0x40520ae8 returns early when the movie flag +0x41 does not match the shooting mode.
- **Tracking.** The tracking sequence is `LiveViewService::UpdateTrackObjectSequence` 0x4067941c, called per frame from 0x4067ab78 with no movie check. Its state byte (object +0x5d90) goes to 1 in 0x40697f40, which is called from `LiveViewServiceAeAfAwb::ActionRelatedToContrastAf` 0x406980d8 when the AF area mode (+0x5d6d) is 1 and the AF-start check `FUN_409d0778` is 0. 0x40697f40 only starts it when `FUN_409ac690` (setting 0x1bc, the movie AF mode, equals 3 and +0x38f9 = 0) or +0x67d8 is set. So movie tracking is gated by settings, not by the REC flag. [G] 0x1bc = 3 means tracking AF in movie; the menu text was not checked.
- **Not done:** no run on the camera or in QEMU (REC does not start there yet, `docs/movie-qemu-plan.md`). The claim "state stays 1 during REC" comes from the absence of writers, not from a trace.

**The mod.** It replaces the two `ldrb r2` that load the high threshold with `movw r2, #HIGH`: 0x4052255c (`00 20 d0 e5`) and 0x40527260 (`00 20 d1 e5`). The bytes at 0x40d97950/51 are shared with playback and other code, so the data stays. `verify` runs event 7 of 0x405270bc through the real `ScreenControl` and both controllers and checks +0x310 = 0xebff, the enable bit and a blink of 29/29 on HDMI and LCD; the other site's loads run alone. The camera's Highlight Alert menu items stay the on/off switch. The low threshold (`ldrb r3`, one instruction earlier at each site) could give a second band, for example crushed blacks below 16, in yellow.

**Seen in the level-2 emulator.** `emu/kp/frame.py` draws the alarm over the main layer. Live view does not start there yet (no sensor model), so a scratch harness boots to the status screen, hides the OSDs, points the LCD main layer at a luma gradient (0..255 over 640 columns, then 80 columns at 255) and makes cpu0 call event 7 of 0x405270bc with a fake `LiveViewMode` on the real `ScreenControl`. Stock firmware: the 80 clipped columns blink red. With `zebra`: everything from luma 236 blinks, 130 columns.

Limits: the hardware replaces the whole over-threshold area with a blinking solid colour. It cannot draw stripes and has only two bands, so this is "blinkies with a chosen level", not a true zebra.

## 2. Higher bitrate

Done in `docs/bitrate.md`: three `movw` immediates, ×1.5 and ×2 verified in the emulator, hard ceiling 65535 kbit/s. The open risk is the encoder and card throughput on the camera.

## 3. Faster, calmer movie AF

See `docs/af.md`. Movie AF is contrast AF with a `Wobbling` state machine for AF-C.
- Movie search speed is capped at 800 pulses/s for most lenses by a 5-row table at 0x40aaa73c and a default in code (verified). Proposal 1 there raises it per lens.
- The wobble step is one float literal at 0x4091e7b0 (verified). Proposal 2 lowers it by 25 % for less focus breathing.
- `CAF_SetSearchParam` overrides the speed at run time on a camera with a debug shell (verified in the emulator).

## 4. Longer clips

- The 25-minute cap is two literals (`docs/bitrate.md`, verified). Heat is the unknown: the thresholds of the overheating stop were not found (`docs/af.md`, appendix).
- The 4 GB cap is item 9.

## 5. Custom button mapping

The firmware has a complete customisation framework (read):
- `GuiSwitchState::SwitchFunctionFx1` 0x40652498, `SwitchFunctionFx2` 0x4065229c and `SwitchFunctionFx3` 0x406520d0 run the function assigned to each Fx button.
- `CaptureAssociatedDataHelper::GetButtonCustom` 0x40718c3c returns the assignment. `LiveViewMode::DoAcceptFx` 0x40525db4, `HandleSwitchDown` and `HandleSwitchLongPush` call it. `GetCustomButtonSwitchId` 0x407191c8 maps buttons to switch ids. `GetAfButtonSettingFixed` 0x40718948 and `GetGreenButtonSettingModeMovie` 0x407197e0 cover the AF and green buttons.
- Menus: `StillButtonCustomizeMode` 0x407e10bc, `StillButtonCustomizeFxMode` 0x407e33a4.., `MovieButtonCustomizeMode` 0x408082ac, e-dial modes 0x407e9178 and 0x4080c100. `CaptureMenuPopupLineParts::RestrictionButtonCustomizeFx` 0x408b6110 greys out options.
- Key emulation exists for every button (`SW_*` commands), so a new mapping can be tested in the level-2 emulator once key injection works.

Rating: M to make an existing Fx option do something else (patch the dispatch in `SwitchFunctionFxN`), or to lift a restriction in 0x408b6110. L to add a new option to the menu lists, because the lists and their texts were not mapped.

## 6. AF tracking UX

What exists (read):
- **Hardware overlay.** `DiplayDmaDriverBase::SetFaceFrameInfo` 0x4064eeb4 (frame number below 16), `SetFaceFrameThickness` 0x4064f00c (even, at least 2), `SetFaceFrameColor` 0x4064f0ac, `SetMostSignificantFaceFrame` 0x4064f1bc, `EnableFaceFrame` 0x4064f20c. The same block draws up to 8 grid lines per direction (`SetHorizonGridLine` 0x4064ea04, `SetVerticalGridLine` 0x4064eba4). Rectangles and lines therefore cost no CPU time.
- **Face detection.** `FaceDetectionService` 0x4098b454 with a detection library (`FaceDetectionLibraryService` 0x4054aae8, `DetectFace` 0x4054af24), main-face choice `GetSerchMainFace` 0x4098b920.
- **Eyes.** `ContrastAfService` keeps left and right eye rectangles and separate focus peaks for face, eye 1 and eye 2 (tag dump strings at 0x405c6050..).
- **Object tracking.** `TrackObjectPipeService` 0x403b6268 is a software pattern tracker (`m_pbImage`, `m_pbPrevTargetPattern`); `LiveViewService::UpdateTrackObjectSequence` 0x4067941c runs it from `SelectSensorDriveMode`.
- **Viewfinder.** Tracking is in the CC image (`AfOperationAlgorithm::GetObjectTrackingBlock` 0x4008c960, `AfMovableObject`), with the RGB metering sensor as a second input (`AeSensorTrack` 0x409f400c).

Rating: S to change the look of the frames (colour, thickness, which frame is the main one). M to show eye frames, since the eye rectangles are already computed but the GUI path that draws frames (`LiveViewMode::SetContrastAfInfoFace` 0x4051c778) was not read. Whether tracking works during movie AF-C was not traced; if it does not, adding it is L.

### Eye AF (traced 2026-11-26, static analysis; the patch site checked on QEMU)

The stock firmware already focuses on eyes in live-view contrast AF, with no menu entry and no eye frame, when the
contrast-AF area setting (0x8f still, 0x1bc movie, read by `FUN_405cd97c` into `ContrastAfService`+0x3ec0) is the
face-detection value (2, inferred).
- Data: the face library (`EnumerateDetectedFaces` 0x4054afa0) gives each face two eye rectangles; `FUN_40698d28`
  keeps the main face at `LiveViewServiceAeAfAwb`+0x3458 (face W/H/X/Y +4..+0x10, eye1 +0x1c..+0x28, eye2
  +0x2c..+0x38); `FUN_409abee4` copies it to `ContrastAfService`+0x1315c.
- `FUN_405cd5ec` sets `EyeDetectStatus` (+0xbfe5: 0 none, 1 right only, 2 left only, 3 both; an eye counts above
  20x20 in the 720x480 AF space); `FUN_405ccdc8` places 2 or 3 AF areas (face, eye, left eye).
- `FUN_405c8de0` (area mode 2) records which area peaked first and keeps scanning for the eye up to a reserve-pulse
  budget; `FUN_405c8400` picks the lens position: normally the nearest peak, and when the face peaked first the eye
  wins only within a depth-of-field threshold (`cmp r1, lr` at 0x405c8518).
- With both eyes the nearer (first to peak) wins. **Mod `eye_af_side=1|2`** (patcher, Mods tab): 0x405cd638
  `movhi r1,#3` -> `#1` right / `#2` left; the other eye is still used when the chosen one is missing. Which
  physical side "right" is (the library's order) needs a test on the camera.
- Not done: "always the eye" (`patch32=0x405C8518,0xE151000E,0xE3510801`) can send the lens to pulse 0 when no eye
  peaked; an eye frame (`patch32=0x4051C7EC,0xE1A02007,0xE2872018` puts the main face frame on eye1) has no
  no-eye check. Both need a guard in a code cave or an app.
- QEMU has no pixel face detection, but faces can be given to it (next section). Before that existed,
  `tests/test_qemu_mods_behaviour.py` puts one face with two eyes into `ContrastAfService`+0x13460 with gdb
  (right after `FUN_409abee4` in `FUN_405cd97c`, which runs every live-view frame) and reads the AF detect unit's
  windows (0x20042400 + 0x80 i) at a half press with setting 0x8f = 2: stock 3 windows (face, eye 1, eye 2;
  `EyeDetectStatus` 3), `eye_af_side=1` face + eye 1, `=2` face + eye 2 (status 1 / 2, `+0xac` = 2). That confirms
  value 2 of 0x8f is face detection; without a face it falls back to area mode 6 (15 areas). Movie AF-C (wobbling)
  with eyes is not traced.

### Face detection: data path, and faces in QEMU (2026-12-23)

- **Path** (read; from `EnumerateDetectedFaces` on also seen in QEMU). AHIP (0x24140000) scales the frame and proposes windows; per result
  `FaceDetectionService` calls `DetectFace` -> the DigitalOptics detector's method +4 (0x40690e08, vtable 0x40da215c),
  which tests the windows with pixel classifiers on the ARM (0x406897d4, 0x40688018) and tracks the faces. Then
  `EnumerateDetectedFaces` -> `UpdateFaceDetectionResult` 0x4098bb68 -> `FUN_40698d28` (main face and up to 15 others, in
  units of the frame size LVA+0x850 x +0x854) -> contrast AF, AE and `SetContrastAfInfoFace`.
- The detector sees only the middle of the frame: 778 x 750 per mille in still live view (`FUN_4069998c`; 507 x 489,
  778 x 886 and 556 x 750 in other modes). A face outside it is never found.
- **In QEMU** `kp-stub-face.c` answers for that one detector method and fills its face list; all the rest is firmware.
  This level because the engine's picture planes would have to satisfy the library's classifiers, and neither the plane
  formats nor the engine's own cascade are known. The faces are given, not found in the pixels: `qom-set
  /machine/kp-framesrc faces "x,y,w,h[,eye 1 x,y,w,h,eye 2 x,y,w,h];..."`, fractions of the picture, after setting
  `source` (a new source has none).
  An eye must be above 20 x 20 of 720 x 480 to get its own AF area.
- `tests/test_qemu_face.py`: yellow frame on the main face (others get a white one: seen, not asserted); AF areas on the face (0.6 of its width),
  eye 1 and eye 2 at a half press with 0x8f = 2; no face, no frame.
- The service also runs with other AF areas: no frame and no AF change, but the live-view AE follows the face (gain 2.82x
  -> 2.39x with a bright face, 0x8f = 6, on and off three times). QEMU only, not checked on the KP.

## 7. Histogram in video

- `GuiHistogram` is a ready GUI component: `CreateGuiHistogram` 0x408f4bf0 (created by `GuiComponentBuilder::CreateGuiComponent`), `SetHistogramSize` 0x408f4a98, `SetHistogram` 0x408f4d84.
- Live view has a histogram source: the string "LiveViewHistogram" at 0x409abe44 in `LiveViewInformationService`, and `TransRectPipeService::Histogram` 0x403b6f58 in the pipeline. Whether that source runs in movie mode and while recording was not checked.
- Rating M (inferred): the component has to be added to the movie screen and fed. The screen layouts were not mapped, and a histogram pass per frame while encoding costs time that may not be there.

## 8. Focus peaking

- The remote API has `SetFocusAssist` (string at 0x40a92bd1, `camctl_setfassist` 0x40a38d84), so focus assist is a camera setting, not a GUI overlay.
- A probe of the image-tuning sets after system bring-up found sets with ids 4 ("live view normal"), 5 and 13 that differ only in two table pointers each (0x41056358, 0x410563dc, 0x410567fc). The labels "focus assist" and "extract edge" for 5 and 13 come from an interrupted probe and are **not confirmed**.
- No colour, threshold or strength parameter for peaking was found. The KP's two modes look like edge-enhancement variants of the live-view image (inferred), which matches the absence of a colour.

Rating: M to strengthen the edges, once the two tables are confirmed. Coloured peaking is L–XL: it needs an edge map and a way to draw it; the hardware alarm of item 1 works on luminance, not on edges.

## 9. Clips over 4 GB, file split

- The card driver supports exFAT: `ExFatFileSystemWrapper.cpp` (0x406b2e57), `ExFatFormatter` 0x4048372c, `ExFatSpec::Initialize` 0x40483f00. The file system is therefore not the limit on SDXC cards.
- The limit is policy: `MovieService` 0x408e2f94 returns 0xFF7FFFFF and the GOP budget is computed from it (`docs/bitrate.md`). Whether the MOV writer can store 64-bit chunk offsets was not checked.
- No continue-in-a-new-file code was found (`docs/bitrate.md`).

Rating L, high risk: a wrong container makes unreadable clips. A split at the cap (stop, then start a new clip automatically) is the more realistic variant: the stop path is known (0x408e8bec), the start path is `camctl_startmovierec`; the gap between clips is the cost.

## 10. Flat or log picture profile

- A "Flat" custom image exists: `cim_flat` (0x40436bb4, remote API name list) and `DA_TONE_FLAT` (0x40727a4c). Custom images apply to movies; the firmware has a separate movie check for cross processing (`IsMovieCrossProcessValid`).
- `GammaService::UpdateParameter` 0x4032db58 and `ToneControlService::UpdateParameter` 0x4032c578 are called from `ImageTuningService::Initialize`, so the curves are part of the image-tuning sets. Per-channel tables exist (`m_arbGammaTableR/G/B`, `pbToneGammaTable`).
- Which table a custom image selects, and where the tables are stored, was not mapped.

Rating: the flat look itself needs no patch (select Flat, lower contrast). A flatter or log curve is L: find the table for Flat in movie mode and replace its contents with the same size.

## 11. Audio level meters

- `AudioDriver` exposes the codec: record master volume 0x4055fff0, PGA volume 0x405600a8, ALC max gain 0x4056021c, target level 0x40560300 / 0x4056093c, peak limiter 0x4056037c / 0x405609c8, hold and ramp times. `AudioService::GetMicSensitivity` 0x406e4e6c holds the user setting.
- No function or string for a level meter was found, in the driver or in the GUI.

Rating L: peak values have to be computed from the PCM buffers in the audio interrupt path (`AudioDriver::OnInterrupt` 0x4055f034) and drawn with new OSD code. The codec's ALC and limiter settings are patchable at S effort, which may be the more useful audio change.

## 12. False colour

Only the two-band luminance alarm of item 1 exists. A real false-colour view needs every display pixel remapped by level. The software copy path `ScreenToolService::OnRectCopyYCbCr` shows the CPU can touch the display image, but doing it per frame during live view is new code with an unknown time budget. XL.

## 13. Punch-in while recording

- Live view zoom is `ZoomProcess` (`CalcFocusPositionWithOrientation` 0x40964ccc, `UpdateFocusPositionZoomInfo` 0x40965e4c), reachable as `camctl_rlvmag` (`SetRemoteLvZoom`). It changes what the live-view pipeline reads from the sensor (inferred from its place in the pipeline).
- While recording, that pipeline feeds the encoder, so a zoom would be recorded.
- The display block has its own scaler and start address (`GUI_lcdreg` fields "horizontal resize", "vertical resize", "processing start address"), but the display buffer is 720x480 (`docs/emu-plan.md`), so a magnified view from it has too little detail to judge focus.

Rating XL: it needs a second, cropped read-out path beside the encoder path.

## 14. Home Wi-Fi client mode (STA) — deferred to later

Goal: let the camera join a home 2.4 GHz Wi-Fi network as a client (STA) so PC/phone/NAS can reach the existing Ricoh/Pentax REST & WebSocket API (`/v1/props`, `/v1/photos`, `/v1/camera/shoot`, liveview) directly on the home LAN instead of switching to the camera's `192.168.0.1` hotspot.

What exists in fw 1.31 (read from `unpacked/main.bin` and decompilation):
- **Hardware & chip firmware.** Marvell Avastar **88W8801 (`SD8801`)** over SDIO (2.4 GHz 802.11b/g/n only). Its firmware image is embedded in `main.bin` at `0x4104c9ef..0x4108a99f` (**253 872 B**, 247 Marvell SDIO chunks, version `$Id: w8801-B0, RF8XXX, FP68, 14.68.36.p45 $`, string `Marvell Micro AP`) and downloaded to chip RAM on every Wi-Fi start by `download_firmware` (`0x41229358`). That branch/size matches standard Marvell `sd8801_uapsta.bin` (which supports both uAP and STA with on-chip WPA2-PSK supplicant offload); if needed, the loader can also swap in a standard `linux-firmware` `mrvl/sd8801_uapsta.bin` at runtime.
- **Wi-Fi driver (`WLD_ss*`, `0x41204858..`).** Banner `MARVELL iTRON AP DRIVER VER.0101`. Compiled **AP-only + test mode**: only `wlan_ops_uap_*`, `wlan_ops_tp*`, `WLD_ssSetApMode` (`0x41205828`), and `WLD_ssApCtrl` (`0x41206220`) exist — **no `wlan_ops_sta_*` or hidden STA flag**. Some shared `mlan` code (`interpret_bss_desc_with_ie`, `RSN_IE`/`WPA_IE` helpers, pairwise/group key expansion) is still linked in.
- **TCP/IP stack (KASAGO) & HTTPd.** `WlanService::JobStart` (`0x4040f874`) calls `NetworkCore_Start` (`0x40423688`), which calls `AssocIPAddress` (`0x404239a0`, `tfFinishOpenInterface`) with hardcoded `192.168.0.1` (`0xc0a80001` at `0x40423944`) / `255.255.255.0`, then starts a DHCP server via `StartDHCPd` (`0x40423a20`, `tfDhcpdStart`, pool starting at `192.168.0.2`), and finally starts `HTTPd` (`0x4043489c`).

Implementation sketch (best done as a KPHB homebrew module after stage 4 / real-camera validation):
1. Skip `StartDHCPd` (`0x40423a20`) so the camera does not run a rogue DHCP server on the home LAN.
2. Pass a static home-subnet IP/mask (e.g. from `C:\WIFI.TXT`) to `AssocIPAddress` (`0x404239a0`); on the same `/24` subnet no DHCP client or default gateway is strictly needed for LAN clients to talk to `HTTPd`.
3. After `WLD_ssDrvProbe` (`0x41204b60`) brings up SDIO and uploads the SD8801 firmware, issue Marvell STA host commands (`HOST_CMD_802_11_SCAN`, `HOST_CMD_SUPPLICANT_PMK` for on-chip WPA2-PSK, `HOST_CMD_802_11_ASSOCIATE`) instead of `WLD_ssSetApMode`, and adapt the TX/RX path (`WLD_ssDrvSend` `0x41206504`, `TxPD` `BSS_TYPE_STA = 0`, bypassing uAP's `STA_NOT_ASSOCIATED` check).

Rating L, medium risk (if shipped as a `.kphb` app rather than flashing): cannot be verified in the emulator without a real SD8801 radio, so deferred until the real camera has a verified dump/recovery path. Stock-firmware zero-risk alternative: a small travel router / Pi Zero W in Wi-Fi client + NAT mode bridging `PENTAX_*` (`192.168.0.1`) onto the home LAN.

## Not checked

- Done in the section "Movie standby and recording" (static only): alarm and histogram follow movie settings 0x1c7 / 0x1c6, tracking follows 0x1bc; a run during REC is still missing.
- The meaning of image-tuning sets 5 and 13 (peaking) and the location of the gamma tables.
- The menu option lists and their texts (needed for items 5 and 10).
- The MOV writer's offset size (item 9).
- Exact Marvell `HostCmd_DS_COMMAND` submission queue and KASAGO RX/TX Ethernet hook inside `0x41204858..`, whether `HTTPd` binds `INADDR_ANY`, and whether the embedded `14.68.36.p45` SD8801 blob accepts STA hostcmds without swapping in `sd8801_uapsta.bin` (item 14).
