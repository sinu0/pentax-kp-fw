# Autofocus map and tunable parameters (fw 1.31)

Source: disassembly of `unpacked/main.bin` and the emulator target `emu/targets/af.py`, 2026-11-25.
A line marked **verified** was produced by the firmware's own code running in the emulator. **Read** means it was read from the disassembly and not run. **Inferred** means it is a conclusion from names, strings or context.

```sh
.venv/bin/python -I tools/kpemu.py af --check          # tables below, with asserts
.venv/bin/python -I tools/kpemu.py af --check --patch  # the patch proposals: before -> after
```

## Summary

- The KP has two separate AF systems, in two different images of `main.bin`:
  - **Phase AF** (viewfinder, SAFOX sensor) lives in the **CC image** (CPU1, 0x40020000..0x40300000), in 52 source files `Af*.cpp`. The whole algorithm is firmware: correlation, defocus, AF-C prediction, moving-object tracking, point selection. `docs/handoff.md` calls it "a separate module"; only the sensor is.
  - **Contrast AF** (live view and movie) lives in the **DC image**: `ContrastAfService` (0x405c4b5c, one 12 000-line source file), `ContrastAfLensInfo` (0x406c8440), `ContrastAfDetection` (0x40917010), `FocusService` (0x40919468) and `Wobbling` (0x4091cc68..0x40923a84).
- Movie AF is contrast AF. AF-C during video is the `Wobbling` state machine: it moves the lens back and forth by a small step each frame group and follows the direction in which contrast rises.
- The search speed is computed, not stored: **step per frame = K × 0.06 mm × F × m**, with m = 4.8 (coarse), 2.4 or 1.2 (verified). The speed is step × frame rate, then clamped by per-lens limits.
- **In movie mode the search speed is capped at 800 pulses/s for most lenses** (verified). The cap is a period of 1250 µs per pulse in a 5-row table at 0x40aaa73c, with the same default in code for lenses outside the table. Still live view allows up to 6944 pulses/s for the same lenses. This is the main lever for faster video AF.
- The wobble step is **0.01275 × F × K pulses** (verified), about a fifth of the 0.06 × F depth used by the search. One float literal sets it.
- A debug override exists: `CAF_SetSearchParam <pulses/s>` stores a value at service +0x15d68 that replaces the computed speed (verified). It is the way to try speeds on a camera with a debug shell before patching.
- Phase AF-C (viewfinder) is a closed-loop servo with per-block motion classification, not a velocity predictor: see [Phase AF-C](#phase-af-c-viewfinder). The AF hold times are 400 / 800 / 1200 ms (verified).
- `Wobbling` is two engines chosen per lens; the scan engine's step is 0.012 × F × K, which the 1275.0 patch does not touch. States, thresholds and the addresses a RAM mod could tune are in [`Wobbling` states and thresholds](#wobbling-states-and-thresholds) (read, not run).

## The two systems

| | Phase AF | Contrast AF |
|---|---|---|
| Image, CPU | CC, CPU1 | DC, CPU0 |
| Code | 0x4004e000..0x400a9000, `Af*.cpp` | 0x405c4b5c..0x405d2000, 0x406c8440..0x406ca8c0, 0x40917010..0x40923a84 |
| Sensor | SAFOX module read over a serial link through the PPU (`AfSensorCommunication`, `AfPPUDriver`, "PPU AfSensor ReadRequest") | image sensor; AF values (H, V high-pass and Y) per area from the pre-process block at 0x20042000 (`CAF_AfValueTest`) |
| Used for | viewfinder AF.S / AF.C | live view AF.S, movie AF.S and AF.C |
| Debug commands | `SW_afstart`, `SW_afmode`, `SW_afareasel`, `SW_afmdsel` (key emulation); the AF log columns below | `CAF_SearchTest`, `CAF_Result`, `CAF_AfValueTest`, `CAF_SetSearchParam`, `CAF_SetLensOffsetPulseParam`, `camctl_setcafmode`, `camctl_drivefocus` |
| Emulator | not run: the CC image is loaded but its data is not initialised | pure functions run (`af.py`) |

The DC image also holds the display and metadata side of phase AF: `FocusPositionCalculator` (0x40991b08..) and `CameraInformation::PhaseAfPointToAfSettingArea` (0x40737438) convert AF-point codes for playback and the makernote. They do not take part in focusing.

## Phase AF (CC image)

All of this is **read** from strings and from names recovered out of `__func__` literals (the CC assert names are now in `symbols.txt`: 275 `Af*` functions in 51 classes; `grep -E "^Af" unpacked/symbols.txt`). Addresses in this table come from the first pass and may point inside functions; prefer `symbols.txt`.

| Class | Role (inferred from names) | Entry points found |
|---|---|---|
| `AfControl` | top-level sequence, release timing ("AFC_Release_TIMEOUT" at 0x40056cde) | `Initialize` 0x4005629c, `WaitLensStopBeforeExposure` 0x40056a94, `OutFocusProcessInPredictorNg` 0x4005838c |
| `AfSensor*` (14 files) | sensor read-out, AGC, integration time, wave data | 0x40099258.. |
| `AfCorrelation`, `AfContrast`, `AfFilter`, `AfDefocus` | phase correlation, wave contrast check, defocus in 1/256 mm | — |
| `AfPredictor` | one defocus measurement: correlation, defocus, lens corrections, "PredictorOk" (read; the name does not mean motion prediction) | `Create` 0x40097b20 |
| `AfMovableObject` | lens-drive state machine ("movable object" = focus lens; `MOVABLE_SDM_DRIVE_ERROR`, 5 s drive timeouts) (read) | `MovableObjectProcess` 0x40073eb8 |
| `AfOperationAlgorithm` | point choice and tracking | `CalcMoveObjectDriveDefocus` 0x40083348, `GetObjectTrackingBlock` 0x4008c960, `CheckReliabilityInAuto` 0x4008dd8c |
| `AfOperationAutoAlgorithm`, `...SelectAlgorithm`, `...ExpandSelectAlgorithm` | auto area, single point, expanded area | `AutoProcessInRepetition` 0x4008e5b4, `Algorithm` 0x400930cc |
| `AfAuto` | subject-movement detection for auto area | `RenewAfAutoObjectMoveDetectData` 0x400559b4 |
| `AfMotor`, `AfPulse`, `AfLens*`, `AfFocus` | body motor PWM, pulse counting, lens communication, backlash | `AfBacklashDriveSequence` 0x4006fc18, `ConvertPulseIntoDefocus` 0x40077efc |
| `AfAdjustData`, `AfManufactureRamData`, `AfTestData` | calibration and test parameters | — |

So the AF-C and tracking decisions for the viewfinder are in `AfPredictor`, `AfMovableObject` and `AfOperationAlgorithm`. The tracking in the viewfinder also uses the RGB metering sensor: the DC side has `AeSensorTrack` (0x409f400c) and `AeSensorRGBToAFService` (0x409c9a18).

The AF debug log (`AfDebug.cpp`, strings at 0x4005c4b3 and 0x4011deb0) names the per-cycle values the algorithm works with: MotorDrive, PredictorOk, Infocus, Search, Overlap, Backlash, LensDirection, Pwm (DC, PWM1-3, reverse), BlockId, Predictor, Defocus [1/256 mm], FocusWidth [1/256 mm], Afp count, PastTime [ms], IntegralTime [4 µs/step], AGC offset, OperationType (SA, SB, SA&SB, STAG, ADD_PIXEL, ADD_SCO, SLANT), ShiftNo, KValue [pulse/mm], Gain (1x..64x), STATE.

The point table has **33 entries** (verified, `af.py` runs both converters over it). The KP's sensor has 27 points, so the code is shared with the 33-point bodies (inferred).

The AF-C thresholds are in the next section.

## Contrast AF

### Objects and fields

`ContrastAfService` is reached through the package at 0x405728ac (`[+4]` is the service). Its fields, named by the firmware's own dump functions (`DumpContrastAfTagData` 0x405c6fdc, printer 0x405c53c0, and `CAF_Result` 0x405d0cf0):

| Offset | Name in the dump | Notes |
|---|---|---|
| +0x68, +0x6c, +0x78, +0x84 | — | `FocusService`, `ContrastAfLensInfo`, exposure info, `Wobbling` |
| +0x3d5c | Contrast AF Area Center Line | |
| +0x3ec4 | CAF FlameRate | float |
| +0x3ec8, +0x3ecc, +0x3ed0, +0x3ed4 | Hsync ns, Vsync us, Integ time us, Gain | copied from the exposure info at 0x405cc524 |
| +0x3ed8 | CurrentFno10 | used by the speed code as an aperture value in 1/16 EV: F = 2^(x/32) (verified); the label and the use disagree |
| +0x3edc | — | 1 while `GetDisplayState()` 0x4070ab74 returns 0x1a or 0x27; treated as "movie" here (inferred) |
| +0x3f02 | — | step per frame in pulses, cached |
| +0x3f04, +0x3f08, +0x3f0a, +0x3f0e | OpenFno10, InnerLensKfpMultiple, Search K value, Search Speed | lens block at +0x3f00 |
| +0x3f10, +0x3f12 | — | max and min search speed, pulses/s |
| +0x3f14, +0x3f16 | — | movie max and min search speed |
| +0x3f22, +0x3f26, +0x3f32, +0x3f34 | LensNumber, RomType, LromBackLash, BackLash | |
| +0xbf5c, +0xbf60 | Detect End Focus Pulse, In Focus Pulse | |
| +0xbfa2 | SearchFarDir | |
| +0x13074, +0x13076 | CAF StepWidth, Search K value 240conv | |
| +0x1307a, +0x13119, +0x1311a | FarEndPointState, LastEndPointStart, BeforeSameContrast / ElegantQuickSearch | +0x1311a selects the quick search in the speed code |
| +0x15d68 | — | debug speed override (`CAF_SetSearchParam`, `CAF_SearchTest`) |

The dump also has fields for **eye detection** (`EyeDetectStatus`, left and right eye rectangles, `EyeFaceDetectPeakPulse(Face/Eye1/Eye2)`) and for multi-point areas. Face-detect AF therefore already evaluates the eyes separately (read).

### Search speed (verified)

`0x405ca3b0 (this, av, frameRate)` returns the search speed in pulses per second. The lens is driven continuously and one AF value is taken per frame, so speed and step are the same thing: step = speed / frame rate.

```
depth = 0.06 mm × F                       F = 2^(av/32)
step  = K × depth × m                     K = pulses per mm, from ContrastAfLensInfo 0x406c91a0
speed = step × frame rate                 still live view
        step × 30                         movie, lens with its own pulse-driven motor
        step × 40, capped at 4500 or 6000 movie, body-driven lens (read)
speed = clamp(speed, min, max)            per-lens limits; in movie also the movie limits
if [this+0x15d68] != 0: speed = [this+0x15d68]
```

| Mode (flags) | m | Step at K = 1000, f/2.8 | Speed, no limits, 30 / 60 fps |
|---|---|---|---|
| still, coarse | 4.8 | 814 | 24420 / 48840 |
| still, quick search (+0x1311a) | 1.2 | 203 | 6090 / 12180 |
| movie | 4.8 | 814 | 24420 / 24420 |
| movie, quick search | 1.2 | 203 | 6090 / 6090 |
| movie, +0xc011 = 1 and +0xc013 = 3 | 2.4 | 407 | 12210 / 12210 |
| movie, +0xc011 = 1 and +0xc013 = 4 | 1.2 | 203 | 6090 / 6090 |

With the limits of the DA 18-135 DC (max 6944, movie max 800), every movie row gives **800 pulses/s** and every still row up to 6944. A body-driven lens with limits 15000/600 gives 7000 in still mode (the `movweq r6, #7000` at 0x405ca6e8) and 4500 in movie.

What the flags +0xbf93, +0xbfc7, +0xc011, +0xc013 mean in the state machine was not traced.

### Per-lens tables (verified through the getters)

The lens is identified by two numbers from `LensInformationService` (ids 1 and 0xf). The names below come from the public lens-ID lists; the focal ranges in table 0x40aaa94c match them.

| Lens | Max / min speed, pulses/s (table 0x40aaa6f4, period 144 / 333 or 4000 µs) | Movie max / min (table 0x40aaa73c) |
|---|---|---|
| 4 226 DA★ 55 SDM, 4 227 DA★ 60-250 SDM, 4 232 DA 17-70 SDM, 4 234 DA★ 300 SDM, 4 235 DA★ 200 SDM, 4 241 DA★ 50-135 SDM, 4 242 DA★ 16-50 SDM | 6944 / 3003 | 800 (default) |
| 8 210 DA★ 70-200 DC | 6944 / 250 | 800 (default) |
| 8 215 DA 18-135 DC | 6944 / 250 | 800 / 503 (1250 / 1990 µs) |
| 8 209 HD DA 20-40 DC (exiftool; the 16-85 DC is 8 200) | not in the table | 1001 / 1001 (999 µs) |
| 8 61 D FA 28-105 DC | not in the table | 500 / 333 (2000 / 3000 µs) |
| 8 199 and 8 198 DA 18-50 DC RE | not in the table | 800 / 800 (1250 µs) |
| any other lens | not in the table | 800 (default `movw r5, #1250` at 0x406ca02c and 0x406ca0d4) |

- The getters are 0x406c9ec8, 0x406c9fa8 (still) and 0x406ca020, 0x406ca074 (movie). They return 1 000 000 / period.
- If bit 1 of the lens flags (0x406c87f8) is set, the still limits come from the lens ROM (lens commands 0x8233 and 0x8235) instead of the table (read). Newer lenses probably take this path (inferred).
- `ContrastAfService` stores the four values at +0x3f10..+0x3f16 only for lenses where 0x406c8594 returns 1 (`LensInformation(3) & 1`; a lens driven by pulse commands, inferred). For other lenses it takes the limits from `FocusService` with defaults 15000 / 600 and a movie max of 4500 (0x405cc4bc.., read).
- More per-lens data sits next to these tables and was not decoded in full: K value against focal length for the 18-135 (0x40aaa458, 0x40aaa498) and for the SDM lenses (0x40aaa518), and a lens list at 0x40aaa420 that sets +0x3f44.

### Movie AF-C: `Wobbling`

- `ContrastAfService` starts it in 0x405cbbf8 / 0x405cbeb4 (two variants). It passes: max, min and search speed (`0x40922400`, to +0xfac, +0xfae, +0xfb0), the frame rate and 40.0 (`0x4091e26c`), integration time, Hsync and Vsync times (`0x4091e4d0`, `0x4091e4d8`), aperture and focal length (`0x4091e304`), and the lens backlash (`0x4091e35c`).
- The state is a byte at +0xc4 with 15 values; 0xe is "idle". The per-frame entry is 0x4091e154, which dispatches on the state (read).
- The number of frames per wobble phase is +0x184 = 2 + (value at +0x10c >> 13), at most 10 (0x4091cd04, read).
- `0x4091de10` computes the steps (verified): **+0xd2 = F × K × 1275 / 100000 pulses**, at least 4. With K = 1000 that is 36 pulses at f/2.8 and 71 at f/5.6. +0xd0 and +0xd4 follow from it (equal to it or twice it).
- The same function estimates the time of one wobble cycle from the steps, the backlash and the speed. If it is 6.0 s or more it gives up (status 2, state 0xe).
- The backlash per reversal (+0xd6) comes from a table for eight lenses, interpolated over the focal length (verified): DA★ 55: 8 pulses; DA★ 60-250: 11..12; DA 17-70: 22..64; DA★ 300: 12; DA★ 200: 22; DA★ 50-135: 33..42; DA★ 16-50: 0; DA 18-135: 93. A lens outside the table gets 30, or its ROM backlash if `LensInformation(3)` is not available.
- Contrast-change thresholds: the addresses once listed here (0x4091fc00, 0x40921c4c, ...) are the instructions that load them. The literals, their meaning and the states are in the next section.

### `Wobbling` states and thresholds

Source: Ghidra pseudo-C and capstone disassembly of 0x4091cc68..0x40923a84, 2026-11-28. Nothing here was run: **read** = taken from the code, **inferred** = meaning guessed from the data flow. Every threshold is a hard-coded literal or immediate.

**Two engines (read).** `0x405cbfb0` picks one per lens: 0x406c9d08 returns bit 2 of the lens byte from lens command 0x820b (0x406c9c20; 0 when bit 0 of the lens flags 0x406c87f8 is clear). The byte is the lens's own reply, not a ROM byte; see [KAF lens ROM](soc.md#kaf-lens-rom-cc-lens-object-static-analysis) for the chain:
  - screw-drive lenses (no 0x82 command set: 0x8205 reply bit 0 clear) always take the classic wobble (read);
  - in-lens-motor lenses take whichever engine their 0x820b bit 2 asks for; no lens list in the firmware decides it (read). For a bit-2 lens the DC also caps the search speed at 1200 (+0x3f18 in 0x405cc304) and, if 0x8223 bit 3, reads lens command 0x8255 and sends 0x8944 (100, or 160 above 30 fps) and 0x8946 (110): speed settings the lens's own driver takes, so a stepping-motor (PLM) or newer DC lens is the likely user (inferred). Which real lenses set it is still open.
- Bit clear: the **classic wobble** (state +0xc4, 0x405cbe54 → 0x4091e154), step from 1275.0 at 0x4091e7b0.
- Bit set: the **scan engine** (phase +0x1ac, sub-state +0x1ad, 0x405cbb90 → 0x40921a7c). Its step is **+0xd0 = 0.012 × F × K pulses, recomputed every frame** from 0x40921cc4 (F = +0xf0, K = +0xfc from `ContrastAfLensInfo` 0x406c91a0, per lens; about 34 pulses at f/2.8, K = 1000), and nothing caps it. +0xde = 12 (0x40922400) is not a step cap but a speed factor: the fast drive (0x40921a7c: +0xed4 = 2, or 1 with the metric above 0.02 at 0x40922714) runs at max(2/3 × +0xce, 12 × 40.0 = 480) through 0x4091c10c's speed argument (read). It never reads 1275.0, so `movie_af_wobble` does not change it.

**Classic wobble, +0xc4 (transitions read, names inferred).** N = +0x184 frames per dwell. +0xc9 = lens moving; the move-done callback 0x4091e4e4 (from 0x405c50d4) clears it. Status +0x174 goes to the service through 0x4091e548.

| State | Meaning | Next |
|---|---|---|
| 0 | dwell at the start position; frame 2 computes the steps (0x4091de10) | 1 after N−2 frames; 14 (status 2) if one cycle takes ≥ 6.0 s |
| 1, 2, 3 | move to side A by step + backlash, arrive, reverse to take up the backlash | 4 (3 is skipped when backlash +0xd6 = 0) |
| 4, 5, 6 | dwell N frames at A, move 2 × step to B, dwell at B | 7; evaluation 0x4091dd2c |
| 7 | evaluated | 14 with status ±1 (direction) or 2 (unknown); 13 on vote 3; 8 on status 0 (in focus) |
| 8, 9, 10 | move to the interpolated peak of the best area (0x4091d228, 0x4091d574), then a backlash move | 11 after the park move 0x4091d12c (7000 pulses/s) |
| 11 | wait for the lens | 14 |
| 12 | stop requested by the service (0x4091e520, status 8) | 11 |
| 13 | restart (0x4091d034) | 1 |
| 14 | idle | 0 on the next start (0x4091cd04) |

- Each area (0x4091d6a4) compares its means at start, A and B and votes −4..7. 0x4091d314 weights the votes for 1/9/15/25/35 areas (tables 0x40aaa8fc..0x40aaaab0) and returns status −1/0/1/2, or 3 (restart).
- Thresholds: **double 0.05** at 0x4091e79c (a difference counts only above 5 % of the start mean), **10.0** at 0x4091e7a4 (largest A/B difference ratio for a direction vote), 0.5 as the immediate `0x3f000001` (both sides lower by more than half → peak). The noise term is the largest frame deviation / √(N−2) (inferred). The "1.325" listed before is the high word of the 0.05 double.

**Scan engine (read; names inferred).** Phase 0 = (re)start (0x4091e58c), 1 = run 0x40921a7c every frame, 4 = finished: the service reads "found" (+0x17c) and the best area (+0x688) through 0x4091e568, then sets phase 0 again, so AF-C loops. Phases 2 and 3 are set only by 0x40922d70. Nothing references it or 0x40922874 (no BL, B or pointer in `main.bin`; re-checked 2026-11-30: no ARM B/BL/BLX target and no pointer, also with bit 0 set), so their 0.008 and 0.05 (pools 0x40923598, 0x409235a0) are dead; QEMU breakpoints never hit them (below).

| Sub | Meaning | Exit |
|---|---|---|
| 0 | wobble ± step × m (+0xedc) and judge the direction (0x40921530) | 7 on a peak; 5 on a direction; 5 in the second-best direction once the amplitude sum +0xee8 reaches 11 |
| 1 | direction reversal | 2 |
| 2 | follow (0x40920bc8): walk while contrast rises; m grows 1..4 every 6 frames (3 when +0xfa0) | 1 on reversal, 7 on a peak, 0 when undecided at low contrast, else 5 |
| 5 | climb (0x4091ff74); fast drive +0xed4: 0 off, 1 start, 2 driving, 3 stop, 4 stopped | 7 on a peak; 4 with +0x17c = 0 after both range ends, or one end 3 times |
| 7 | return to the peak position +0xe38 (0x4091ea1c) | 8 if the value there is within the drop limit; 0 if not, or after two falling frames |
| 8 | hold and watch (0x4091e7e0) | 0 when over half the areas change for 4 frames; 4 after 16 frames |

**Scan engine in QEMU (2026-11-30, `tools/qemu_movie_af_probe.py` with `SCAN=1 DISP=1 HALF=1 DELTA=600`, lens `kaf`, movie standby; gdb from reset).** What it takes to run it: (1) 0x406c9d08 forced to 1 (a lens with 0x820b bit 2; `kaf` has none); (2) display state 0x1a at the two reads that set +0x3edc (0x405cc3c8 at AF set-up, 0x405ce5cc every loop), since in standby it is 0x1c and REC in QEMU stops before AF (below); (3) the per-frame wait. With the lens bit, +0x3edc and +0xbf76 (scan engine) the service waits for flag value 2 (`FUN_405ce420`) = the AF detect unit's interrupt (factor 0x8000000f, GIC 64, `docs/af-loop-model.md` 4), which QEMU did not raise: the engine ran one frame and stalled (the probe's `VSWAIT=1` sent that wait to the VSYNC one, `FUN_405ce3d4`). Since 2026-11-30 `kp-stub-liveview.c` raises it with every VSYNC that writes AF values (`docs/af-loop-model.md` 4), so (3) is modelled, not a stand-in.
- [QEMU, 2026-11-30, `SCAN=1 DISP=1 HALF=1 DELTA=600`, no `VSWAIT`] One engine frame per AF interrupt (795 frames in a 4 s half press, `af` count = VSYNC count). The same as with the stand-in: phase 1 only; sub-state **0 (15) -> 5 (+0xed4 0 x20, 1 x42, 3 x6, 4 x2, 0 x54) -> 7 (122) -> 0 (2) -> 5 -> 7 (152) -> 0 -> 5 -> 7 (138)**; +0xd0 = 200 on the first frame, then 6; +0xda 12 (728 frames) or 6; F (+0xf0) = 1267, K (+0xfc) = 360. **No hold (8)**: "out of focus" at 100297 for the subject at 100600. So the missing interrupt was not why it hunts; the model's contrast curve or speed is the next suspect.
- (2) is not a model gap: `GetDisplayState` is the index of DSP state id 1 in the helper's table (+0x60, identity for 0x1a and 0x1c, [QEMU] dump), and the firmware itself sets 0x1c when movie live view starts (`FUN_405253a8`, movie mode `FUN_4070b1e8`) and 0x1a only at REC start (`FUN_4052663c`, before `FUN_406cd708`). So on the KP too the scan engine (+0x3edc) runs only while recording; QEMU's gap is that REC does not reach AF (below).
- [QEMU] The half press then picks the scan engine (0x405cbfb0: +0xbf74 = 0, +0xbf7a = 1, +0x3edc = 1 -> 0x405cbb90, restart 0x4091e58c, phase 1) and **0x40921a7c runs once per VSYNC** (295..1027 frames per run). The contrast AF switches the SG to **sync 0x11 (200 Hz, VSYNC 4.99 ms)** for the search and back to sync 6 (29.97 Hz) on release (`FUN_409f9d28`).
- [QEMU] Per frame (values at entry): phase always 1 (never 2 or 3). Sub-states seen: **0 -> 5 -> 7 -> 0**, repeated (4 cycles in 5 s); 1, 2, 4 and 8 never. In 5 the fast drive +0xed4 goes **0 -> 1 (~20..40 frames) -> 3 (6) -> 4 (2) -> 0**; 2 is never seen at a frame start. +0xd0 = 200 on the first frame, then **6** every frame (0.012 x F x K with K = 360; F not read); +0xda alternates 6 / 12 (once or twice +0xd0) in 0 and 5, 6 or 12 in 7.
- Against the table: 0 -> 5 (direction), 5 -> 7 (peak) and 7 -> 0 (value at the peak not within the limit, or two falling frames) are transitions the table lists; 7 -> 8 (hold) never came, so the engine hunted and reported "out of focus" (lens 100403 / 100708 / 101004 for the subject at 100600). Whether that is the model (200 Hz values from the previous VSYNC, the `kp-af` blur curve, a body-motor lens at the fast-drive speed, +0xce = 32767) or the engine is not settled.
- **0x40922d70 and 0x40922874: 0 hits** in all runs (gdb breakpoints from reset: boot, movie lever, AF-S, REC start, and the scan-engine runs above), as the static check says. Not covered: AF during a real recording.
- Movie AF during REC is not reachable in QEMU yet: with the codec waits skipped (`CODEC=1`) and mode information field 4 forced to 2 (`MAF=1`), `StartContrastAfMovieRec` runs, but no `ContrastAfService` start follows and a half press during REC does nothing (no frames are encoded; `docs/movie-qemu-plan.md` S1 step 3).

- Data: 16-frame histories per area of H-filter/Y (+0x1b4 `m_dwPHpfData`), second filter/Y (+0x1b8 `m_dwPHpfData2`) and Y (+0x1bc `m_dwPYData`), filled by 0x40921984 through 0x40917174. The noise floors T1/T2 come from the sensor-noise model 0x40918fb8 (gain mode, Y, integration time). Values are contrast ratios without a unit (inferred).
- Area vote 0x4091f06c: class weights 4/4/2/1/1 for peak / move with +0xe1 = 0 / move with +0xe1 = 1 / flat / none (0x40aaaad4). In the climb, a peak needs ≥ 5 peak votes and the peaks of two areas within 10 × step.

| Literal (float unless noted) | Value | Loaded at | Role (inferred unless marked read) |
|---|---|---|---|
| 0x40921cc4 | 0.012 | 0x40921c4c, 0x40922114 | step = 0.012 × F × K pulses (read) |
| 0x40920898 | 0.008 | 0x4091fc00, 0x4091fc28, 0x4092135c, 0x409213e8 | margin over T1: climb drop limit = max(T1 + 0.008, 0.2 × max); wobble "near the recent max" test |
| 0x409208a0 | 0.016 | 0x4091fc24 | same margin, only when 0.2 × max is negative |
| 0x409208a8 | 0.02 | 0x4091fda0, 0x409203a8 | margin over T2 for the second filter; fast drive 1 → 2 above this second-filter value |
| 0x40922714 | 0.02 | 0x40921e7c | fast drive above this value: speed max(2/3 × frame-rate cap, 12 × 40) |
| 0x409208b4 | 0.05 | 0x40920440 | fast drive stops at this value |
| 0x409208b8 | 0.01 | 0x4092056c | fast drive starts at ≤ 0.01 after moving > 2.5 × the last fast run |
| 0x409208a4, 0x409208ac | 1.15, 2.99 | 0x4091fd74, 0x4091fdfc | after a drop, an area votes "turn back" only within 1.15 (or 2.99, both filters dropped) × F × K pulses of its max |
| 0x40920890 | double 0.001 | 0x4091fb98 | compared with T1, role not traced ("0.814" listed before is its high word) |
| 0x4091f004 | 0.001 | 0x4091e814, 0x4091ea28 | hold/return limit = max(T1 + 0.001, 0.6 × peak) |
| 0x4091e7dc | 0.6 | 0x4091e780 (→ +0xf98) | the 0.6 above: how much a held focus may change before AF restarts |
| 0x4091e7a8 | 0.2 | 0x4091e788 (→ +0xf9c), 0x4091ded0 (classic) | the 0.2 of the climb drop limit; **shared** with the classic step code |
| 0x40921cb8 | 66.625 | 0x40920d50 | follow: below this H/Y, re-test with the T2 model before giving up |

- Integer limits: amplitude sum 11 (`cmp #0xa` at 0x40921794), direction history of 11 frames with 7 votes (0x4092159c) or 6 votes (0x40920c20), hold 16 frames (0x4091e810), scene change 4 frames (0x4091e908), H/Y 0xb50 (0x409218b0).
- Run-time inputs (read): F (+0xf0), K (+0xfc), frame-rate speed cap (+0xce), integration time (+0x10c), area count (+0xc6, from 0x405ccdc8), sensor mode (+0xbd), quick flag +0xfa0 (argument 3 of 0x405cbb90 or service +0x13124, which is set after the first start; a scene change sets it too), +0xfb2 from service +0x3ec3 (copied from the request at 0x4054c470()+0x18; only passed to 0x40918bb0). No setting or property id reaches these functions, so no AF-C or movie-AF sensitivity setting tunes them (read for the setters 0x4091e26c..0x40922428).
- RAM-only tuning: each pool is within 4 KB of its loaders, all inside `Wobbling`, so a 32-bit write at boot changes exactly the comparisons listed (as the 1275.0 patch does). Avoid 0x4091e7a8. First candidates: 0x40921cc4 (scan-engine step), 0x4091e7dc (restart after a held focus), 0x409208b8 / 0x409208b4 (fast-drive start/stop).

The movie menu has a mode for the contrast-AF setting (`MovieContrastAfSettingMode` 0x407ffec0), and `LiveViewUiState::StartContrastAfMovieRec` 0x406cd8c4 starts AF during recording through action 0xb. `ExecuteMicromotionFocus` 0x406cd990 → 0x405cf6f0 is a small fixed focus move (focus bracketing or fine adjust, inferred).

## What a patch can reasonably change

| Parameter | Where | Effect of a change |
|---|---|---|
| Movie speed cap per lens | table 0x40aaa73c, defaults at 0x406ca02c and 0x406ca0d4 | faster or slower focus pulls in video |
| Still speed limits per lens | table 0x40aaa6f4 | faster live view AF for the listed SDM and DC lenses |
| Still cap for body-driven lenses | `movweq r6, #7000` at 0x405ca6e8 | faster live view AF with screw-drive lenses |
| Search step multipliers 4.8 / 2.4 / 1.2 | doubles built by `add r3, r2, #imm`: 1.2 at 0x405ca4e0 and 0x405ca5d8 (`#0xcc00000`), 2.4 at 0x405ca594 and 0x405ca604 (`#0xcd00000`), 4.8 at 0x405ca500 and 0x405ca56c (`#0xce00000`) | coarser or finer scan; only matters when the speed cap is not reached |
| Depth constant 0.06 | double 0x3faeb851eb851eb8 in the literal pool at 0x405cb2c8 (a second copy at 0x405d1ef4 serves `CAF_SetSearchParam`) | scales every step |
| Wobble step | float 1275.0 at 0x4091e7b0 | visible focus breathing against tracking reliability |
| Wobble backlash per lens | table 0x40aaa90c (values), 0x40aaa94c (focal range) | wrong values make the wobble asymmetric; leave alone |
| Hunting thresholds | literal table in [`Wobbling` states and thresholds](#wobbling-states-and-thresholds) | meaning inferred from code only; check in QEMU before any patch |

## Patch proposals

Proposals only; nothing is applied. Bytes are little-endian, file offset = address − 0x40000000. `af --patch` applies all three with `emu.patch()` and checks the result.

| # | What | Address | Old → new | Expected effect |
|---|---|---|---|---|
| 1a | Movie speed cap, DA 18-135 DC: 1250 → 800 µs | 0x40aaa750 | `e2 04` → `20 03` | movie search speed 800 → 1250 pulses/s (verified) |
| 1b | Same for lenses outside the table | 0x406ca02c and 0x406ca0d4 | `e2 54 00 e3` → `20 53 00 e3` | same, for SDM lenses and every unlisted lens (verified) |
| 2 | Wobble step × 0.75 | 0x4091e7b0 | `00 60 9f 44` → `00 00 6f 44` (1275.0 → 956.0) | wobble step 36 → 27 pulses at f/2.8, K = 1000 (verified) |
| 3 | Still cap for body-driven lenses 7000 → 9000 | 0x405ca6e8 | `58 6b 01 03` → `28 63 02 03` | live view search 7000 → 9000 pulses/s (verified) |

Notes:
- **1** is the low-risk one. It is data plus one immediate, the new value stays far below the still limit of the same lens (6944 pulses/s), and the same rows also feed the raw-period getters 0x406ca0c8 / 0x406ca10c that `FocusService` uses, so both views stay consistent. The other rows are at 0x40aaa740 (16-85, 999 µs), 0x40aaa748 (28-105, 2000 µs), 0x40aaa758 and 0x40aaa760 (18-50, 1250 µs); patch only the row of a lens you own. Expected side effects: more motor noise on the soundtrack and more overshoot at the end of a pull. The 28-105 is set slower than the rest by Pentax, so there is probably a reason; do not raise it first.
- **2** reduces the visible breathing of AF-C in video. The cost is a weaker contrast difference per wobble, so the direction decision gets less reliable in low contrast. Only `0x4091df74` loads this literal.
- **3** does not affect video. It makes the coarse scan faster and so more likely to overshoot the peak, which costs a second pass.
- How to verify on the camera: with a debug shell, `CAF_SetSearchParam <pulses/s>` first (no patch needed for speed tests); otherwise time a near-to-far pull in movie AF with a stopwatch on the recorded clip, before and after, and listen for motor noise.
- Open before flashing: which display states 0x1a and 0x27 are; whether the user's lens takes the table path or the lens-ROM path (flag bit 1 of 0x406c87f8).

## Appendix: overheating and menu lists

**Overheating (partly found).**
- `SensorTempGuardService` (0x409aac18..0x409ab9f0) only measures. A 1000 ms cyclic handler reads two thermistor channels, converts them (0x409ab368, 0x409ab3ec), clamps them to −20.0..+80.0 °C (0x409ab2d4) and notifies listeners with events 0x2010003 (sensor) and 0x2010004 (sub). It stores the value / 10 in `TemperatureInformationService` (0x409ab310). With the debug flag it logs to `C:\Temp.csv` and `C:\TempAd.csv`.
- `GuiApplicationBase::OnNotifyTemperatureStatus` 0x404d10ac takes a **status of 0..4**, not a temperature. Status 4 sends event 0x130001; all five go to `LiveViewUiState` 0x406ce510.
- A forced stop is shutdown cause 6 in `Scheduler` (0x404a8e64, log "OverheatStop!!!!!!"). The cause comes from `PowerManagementService` 0x4054f288, which reports the "dsp off factor" it got from the body CPU ("cpu power on info" strings at 0x4054efd0).
- **The thresholds were not found.** The code that turns a temperature into status 0..4 is not in the functions above. The CC image has `ThermistorAdService` and the command `CPU_tempad`, so the decision may be on the CC or RX113 side (inferred). `CardTemperatureMonitor` (0x404f33b4) and `WlanTemperatureMonitor` (0x40461498) are separate monitors for the card and the Wi-Fi module.
- No link between temperature and the 25-minute cap of `docs/bitrate.md` was seen.

**Movie menu lists (setting 0x21b): done statically.** Size and fps lists decoded; 0x21b has no menu line, default 0; see `docs/bitrate.md`.

## Open questions

- [x] Map the DC menu settings to CoreCom ids 0x180 / 0x181 (0x180 = DC setting 0xa8, 0x181 = 0xa9 Hold AF Status: `docs/af-loop-model.md` 9).
- [ ] Find the AF.C priority settings.
- [ ] Read the AF-C block-selection functions 0x400879f8..0x4008b4f8.
- [x] Move the AF-C check script into `emu/targets/afc.py` (`kpemu.py afc [--patch]`).
- `Wobbling`: states and thresholds named from the code (see the section above); still open: which real lenses set bit 2 of 0x820b (screw-drive lenses never do), and a run in QEMU.
- Where the temperature status 0..4 is computed, and its thresholds.
- The exact meaning of the mode flags +0xbf93, +0xbfc7, +0xc011, +0xc013 in the speed function.

## Phase AF-C (viewfinder)

Source: Ghidra pseudo-C of the CC image, 2026-11-25. **Verified** here means the CC function ran in the level-1 emulator (`Emu().call`) on fake globals, with its callees that read other objects stubbed. The check is `tools/kpemu.py afc [--patch]` (`emu/targets/afc.py`). Units: defocus and image-plane motion in 1/256 mm (the AF log's unit), time in ms.

### The chain, per AF cycle

| Step | Function | What it does | Status |
|---|---|---|---|
| 1. measure | `AfPredictor::MeasureDefocus` 0x40098898 | correlation (`OperateCorrelationAll`, retry with `OperateCorrelation3D` when the shift is under 3, or 6 for operation type 3), defocus = raw + `SumDefocusCorrections` 0x40098568 (10 lens and adjust-data terms), result flag "PredictorOk" (+0x2e) | read |
| 2. accept | `AfPredictor::CheckDefocusResult` 0x40097e18 | rejects a result with a small correlation shift (< 12, < 28 for type 3) when the sequence value +0x48 ≥ 250 and either the correlation flag +0x65 is clear or the contrast (+0x5c) is below `AfContrast`+0x2a | read |
| 3. lens travel | `CalcLensTravelDefocus` 0x40083680 → `CalcMoveObjectDriveDefocus` 0x40083348 (lens moving during integration, "overlap") or 0x40082ea0 / 0x4008321c | for each of 30 blocks: travel since that block's integration = (pulse now − pulse then) × 256 / K, in G_MOV+0x48 (G_MOV = 0x40205f54, previous cycle at +0x19c) | read |
| 4. windows | `SetObjectWindows` 0x4008537c | range +0x22 from the focal length, hold limits, state windows (table below) | verified |
| 5. classify | `AnalyzeObjectState` 0x4008bb20 → `CalcBlockStaticState` 0x4008b9e8, `CalcBlockDynamicState` 0x4008b6cc, `PromoteJumpToMove` 0x4008b4f8 | static state = how far the block is from focus; dynamic state = image-plane motion since the last cycle | verified |
| 6. select | 0x400879f8, 0x40087f64, 0x400885c8, 0x40088df4, 0x40089e4c (5.8 KB) | chooses the tracked block from the states and the neighbours on a 5-column grid | not traced |
| 7. hold | `AfOperationAlgorithm::GetObjectTrackingBlock` 0x4008c960, `CheckHoldTimeout` 0x4008cc70 | AF hold: keep the old block when the new one jumps too far, until the hold time runs out | verified (times), read (logic) |
| 8. drive | `AfMovableObject::MovableObjectProcess` 0x40073eb8 → 0x400731b0 | lens-drive state machine; in overlap mode it extrapolates the lens position over the integration and transfer times (+0x9c, +0xcc, +0x130) and updates the selected block's predictor | read |
| 9. no result | `AfControl::OutFocusProcessInPredictorNg` 0x4005838c | next state when the measurement fails: AF.C (mode 2) checks contrast NG, keeps driving or stops; returns state 0xc / 3 / 0 | read, not decoded |

There is no time-based velocity model in steps 1–8: the "prediction" is the lens-travel compensation (step 3, 8) plus the per-block motion state (step 5). `AfAccessor+0x48 → +0x70` is the AF mode; MovableObjectProcess treats 2 as AF.C (inferred: 0 = AF.S, 1 = AF.A, 2 = AF.C).

### Settings from the DC side

`AfCoreComAccessor::ReadSettings` 0x4004e838 copies CoreCom items into the accessor (`FUN_400b42a0(ccd, id)`).

| Accessor field | CoreCom id | Use | Status |
|---|---|---|---|
| +0x45 | 0x181 | AF hold level 0..3 → `SetHoldTime` 0x400850ec; from DC setting **0xa9** (Hold AF Status, user-data byte 0x75 in `BuildUserData` 0x406d49ec) | verified; in QEMU 0 / 1 / 3 hold 0 / 400 / 1200 ms (`docs/af-loop-model.md` 9) |
| +0x44 | 0x180 | read by AfPredictor and sequence code (value 2 changes the correlation path); from DC setting 0xa8 (user-data byte 0x74) | read, meaning unknown |
| +0x18, +0x27, +0x28 | 0x2c0, 0x75, 0x76 | flags read by the block-selection code | read, meaning unknown |

AF.C first-frame and continuous priority (focus / release / fps) were **not found** in the CC code. The CC releases after `WaitLensStopBeforeExposure` 0x400569b8 (1000 ms timeout, `AFC_Release_TIMEOUT`); the priority decision is probably on the DC side (inferred).

### Windows (verified, focal length f from `AfLens` 0x40066a04 / 8, lens byte +0x48 = 0, in-focus width W = 12)

| Field (G_ALG = 0x402005b8) | Formula | f = 20 / 50 / 100 / 200 / 300 mm |
|---|---|---|
| +0x22 range | piecewise in f and lens byte +0x48 (`CalcObjectRange` 0x40085170), max 0xa00 | 80 / 302 / 400 / 600 / 700 |
| +0x24 hold jump limit, sign ≥ 0 | min(range, 346) | 80 / 302 / 346 / 346 / 346 |
| +0x26 hold jump limit, sign < 0 | min(range, 204) | 80 / 204 / 204 / 204 / 204 |
| +0x28 "in focus" window | max(range/4, W), range/2 in overlap | 20 / 75 / 100 / 150 / 175 |
| +0x2a motion threshold | W + 15 | 27 |
| +0x2c jump window | max(range/2, W), range in overlap | 40 / 151 / 200 / 300 / 350 |

W = `AfFocus::SetInFocusWidth` 0x4006236c: table 0x40103313 = 12, 13, 15, 18, 22, 26 by aperture index (clamped 0..5) × scale +0xd3 / 32 (32 when 0). The in-focus check width of the AF log is max(W, deviation × 256 / 1000) + 25 (`AfFocus::SetCheckFocusWidth` 0x40062eb8; the deviation is a piecewise-linear function of contrast in `CalcProspectDefocusDeviation` 0x4004fbec) (read).

### Block states (verified at f = 200 mm, W = 12)

- **Static** (|defocus| = d): d ≤ +0x28 → 0 / 1 (in focus, sign + / −); ≤ +0x22 → 2 / 3; above → 4 / 5.
- **Dynamic**: motion m = defocus now − defocus before + lens travel of the block. m ≥ +0x2c → 3 / 4 (jump; `PromoteJumpToMove` turns them into 1 / 2 when no block moves normally). Else the threshold t = +0x2a, doubled unless the block has high contrast in 2D, tripled when it is also unreliable. m > t → moving (1 / 2). t/2 < m ≤ t → moving only if the block was moving the same way in the last cycle. Otherwise 0.
- When G_MOV+3 (0x40205f57) is set and the defocus changes sign (now and before of opposite signs), m > t is not enough: |now| or |before| must exceed t (QEMU: the lens at rest 8 units off, so a step needs now > 23, `docs/af-loop-model.md` 9).
- Smallest m seen as moving: high contrast 28 (14 when already moving); normal contrast 55 (28). At 0.11 and 0.21 mm per cycle this is what decides how fast AF-C notices a subject starting to move.

### AF hold (verified)

`SetHoldTime` 0x400850ec: level 1 / 2 / 3 → 400 / 800 / 1200 ms, ×0.75 (300 / 600 / 900) while the lens drives during integration (G_MOV+4). `GetObjectTrackingBlock` starts a hold (+0x2e3 of the operation accessor) when the defocus of the newly chosen block exceeds +0x24 / +0x26, or 1.7 × +0x26 (after subtracting the block's lens travel) when G_TRK+0x43 is set (G_TRK = 0x40205f15). `CheckHoldTimeout` ends it after the hold time; level 0 never starts one.

### AF.A move detection (verified)

`AfAuto::ObjectMoveDetect` 0x40055a1c averages pairs of defocus samples taken ≥ 50 ms apart (`0x31 <`) and `ClassifyObjectMove` 0x4005581c compares the change of the average: < 13 → still (26 after the first move), ≤ 256 → move or reverse, > 256 → jump if reversed or accessor+0xdad ≥ 27, else move. Five move counts (`cmp r0, #5` at 0x4005580c) switch AF.A to continuous; a reversal, a 4th still or a 3rd jump result resets the count.

### Tunable constants

| Address | Instruction | Value | Controls | Direction |
|---|---|---|---|---|
| 0x40085404 | `add r5, r3, #0xf` | 15 | motion threshold above W | lower: earlier reaction to a subject that starts moving, more false "moving" on noise; higher: calmer, later |
| 0x400850fc, 0x40085108, 0x40085114 | `movweq r1, #400 / #800 / #1200` | ms | hold time per level | higher: stronger hold through obstacles, slower re-acquire |
| 0x40085134..0x4008513c | `×3 >> 2` | 0.75 | hold factor in overlap | |
| 0x40085148, 0x4008514c | `movw r1, #0x15a`, `mov r0, #0xcc` | 346, 204 | hold jump limits | lower: hold starts on smaller jumps |
| 0x400853e0, 0x400853ec | `lsr #2`, `lsr #1` | range/4, /2 | in-focus window | |
| 0x40085438 | `lsr #1` | range/2 | jump window outside overlap | |
| 0x40055824, 0x40055834 | `mov r3, #0xd`, `moveq r3, #0x1a` | 13, 26 | AF.A move threshold | lower: AF.A switches to continuous sooner |
| 0x4005580c | `cmp r0, #5` | 5 | AF.A move count | lower: sooner |
| 0x40103313 | byte table | 12..26 | in-focus width W per aperture index | feeds every window; leave alone |

### Patch proposals

Nothing is applied. File offset = address − 0x40000000. All three were run with `emu.patch()` on the functions above (verified for the function; the effect on the camera is inferred).

| # | What | Address | Old → new | Effect in the emulator |
|---|---|---|---|---|
| 1 | Motion threshold W + 15 → W + 10 | 0x40085404 | `0f 50 83 e2` → `0a 50 83 e2` | smallest motion seen as moving: 28 → 23 (high contrast), 55 → 45 (normal) |
| 2 | AF hold High 1200 → 2000 ms | 0x40085114 | `b0 14 00 03` → `d0 17 00 03` | level 3: 1200 → 2000 ms, 900 → 1500 ms in overlap; levels 1 and 2 unchanged |
| 3 | AF.A move threshold 13 → 10 | 0x40055824 | `0d 30 a0 e3` → `0a 30 a0 e3` | a change of 12 (0.047 mm) now counts as a move |

- **1** is the one for faster AF-C reaction. Risk: blocks of a static scene with noisy defocus are marked moving more often, which may make the tracking switch points or hunt. Try it in steps (#12, #10).
- **2** only changes the High setting, so Off/Low/Medium stay stock for comparison on the same body.
- **3** only affects AF.A.
- On the camera: a subject walking towards the camera at a fixed distance range, AF.C burst, count sharp frames per burst with and without the patch; for 2, pass a pole through the frame and see whether focus jumps to it.
