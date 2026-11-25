# Sony-style features: feasibility on fw 1.31

Source: strings, symbols and disassembly of `unpacked/main.bin`, plus emulator runs, 2026-11-25.
Each rating rests on what the firmware already contains. **Verified** means the code ran in the emulator, **read** means it was read from the disassembly, **inferred** means it follows from names or strings only.
Effort: S = a few patched bytes, M = small code changes in existing paths, L = new code injected into the image, XL = new code plus hardware limits or unknowns. Nothing here has been tried on a camera.

## Ranking by value / effort

| # | Feature | Effort | Risk | Built on | Main blocker |
|---|---|---|---|---|---|
| 1 | Zebra-like highlight / shadow warning with a chosen threshold | S–M | low | hardware luminance alarm in the display block, `ScreenControl` 0x4072e87c | it blinks a solid colour, it does not draw stripes; movie-mode gating not checked |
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

## 1. Zebra-like exposure warning

The display block has a hardware luminance alarm, and the firmware already drives it for the highlight alert.

- `GUI_lcdreg` (0x4037b83c, runs in the emulator) prints the register names of the main display input, in Japanese: luminance warning level (+0x310), high-luminance warning processing 0/1 (+0x318, +0x31c), low-luminance warning processing 0/1 (+0x320, +0x324), warning display period (+0x328). The base is 0x200c0000 for HDMI and 0x200c4000 for the LCD (verified).
- Driver setters in `DiplayDmaDriverBase` (read): high threshold 0x4064de3c, low threshold 0x4064de80, high enable 0x4064dec4, high colour Y/Cb/Cr 0x4064dee0, low enable 0x4064df28, low colour 0x4064df44, blink period 0x4064df8c.
- `ScreenLcdController` 0x406c531c and `ScreenHdmiController::SetLevelAlarm` 0x406c217c take `(this, enable, params)`. `params` is 9 bytes: set-colours flag, high threshold, low threshold, high colour Y/Cb/Cr, low colour Y/Cb/Cr.
- **Verified** in a one-off emulator run: calling 0x406c531c with thresholds 235 and 16 writes 0xebff and 0x1000 into the two halves of +0x310, the colours into +0x318..+0x324, both enable bits, and a blink period of 29 into +0x328. Calling it with enable = 0 writes 0xffff / 0 into +0x310.
- `ScreenControl` 0x4072e87c `(this, 1, high, low, [sp] = colour index, [sp+4] = colour index)` is the entry the GUI uses; 0x4072e964 turns the alarm off. Callers: `LiveViewMode` at 0x40522564 and 0x40527268, and the playback modes.
- `LiveViewMode` passes **high = 254 and low = 0**, read from the bytes at 0x40d97950 and 0x40d97951, with colour indices 0x15 and 0x17. It does so only when its byte +0x104 is 1 and the `LiveViewUiState` byte +0x889f is not 0 (read).

What a patch would do:
- Threshold: replace the two `ldrb r2, [rN]` that load the high threshold with `mov r2, #imm`: 0x4052255c (`00 20 d0 e5`) and 0x40527260 (`00 20 d1 e5`). For 235 (100 % video level) the new word is `eb 20 a0 e3`. The bytes at 0x40d97950 and 0x40d97951 are shared with other code (six and at least nine literal references), so do not change the data itself.
- The low threshold (`ldrb r3`, one instruction earlier at each site) gives a second band, for example crushed blacks at 16.
- Effort S for the threshold. Effort M if the alarm turns out to be off in movie mode or while recording, because the conditions above then need a patch too. That was not checked.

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

## Not checked

- Whether the highlight alarm, the live-view histogram and object tracking are active in movie mode and during recording.
- The meaning of image-tuning sets 5 and 13 (peaking) and the location of the gamma tables.
- The menu option lists and their texts (needed for items 5 and 10).
- The MOV writer's offset size (item 9).
