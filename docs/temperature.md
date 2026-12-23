# Temperature: sensors, status, warning, overheat stop (fw 1.31)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. On QEMU: `qemu/hw/misc/kp-stub-level.c`, `tests/test_qemu_temp.py`.

Source: Ghidra pseudo-C in `unpacked/decomp/`, Thumb/ARM disassembly of `unpacked/main.bin` (capstone), and pure-function calls of the float helpers in the level-1 emulator (only to learn what the helpers do). Nothing was run on a camera.

Marks: **[F]** read in code. **[G]** guess. Addresses are DC image (CPU0) unless "CC" is written.

## Short answer

- The status 0..4 is **not** computed on the CC or the RX113. It is computed on the **DC**, in `CaptureProcessService` (0x4063057c), once per second. [F]
- The CC only measures thermistor AD codes and puts them in shared RAM. The DC converts AD to °C. [F]
- The "OverheatStop" is a full camera shutdown (cause 6), not a movie-only stop. [F]
- **While a movie is recording, the sensor temperature cannot trigger the stop.** Only the body-side thermistor (id 2) at 65 °C or more can. Sensor at 65 °C or more during a movie gives only the warning (status 1). [F]
- Two more monitors shut the camera down with the same cause 6: the SD card at 72 °C (68 °C warning) and the Wi-Fi module at 67 °C. [F]
- The firmware has its own off switch: Developers-mode token `THERMAL_SHUTDOWN DIS` writes magic `0x5aa5a55a` that blocks all three shutdowns. [F]

## Chain (sensor to shutdown)

```
CC  ThermistorAdService::Create 0x4004212c / FUN_40042484 (CC)
      ADC channels 0x12, 2, 4, 3 (3 is read with DPU mux 0/1/2)
      writes 7 x u16 big-endian to shared-RAM regions 0x38..0x3e
        (= 0x41301288..0x41301294, one u16 each)                      [F]
        |
DC  FUN_4047998c (0x4047998c)   called inside every read of the service (FUN_40479d10)
      copies regions 0x38..0x3e into TemperatureInformationService ids 7..13 (AD codes)
      FUN_40479814 (0x40479814): AD -> signed char deg C into ids 0..6   [F]
        |
DC  SensorTempGuardService task 0x409ab618 (no function symbol; Ghidra missed it), every 1000 ms
      FUN_409ab52c: ids 7,8 -> deg C x10 (FUN_409ab3ec / FUN_409ab368), clamp -20.0..+80.0 (FUN_409ab2d4)
      FUN_409ab2ac: notify listeners: event 0x2010003 = sensor plane, 0x2010004 = sub sensor   [F]
        |
DC  CaptureProcessService::OnNotify 0x40631418 (listener vtable +8 at 0x40e19898 area)
      event 0x2010003 -> store value at this+0x16c, call FUN_4063057c (status 0/1/4)   [F]
        |  (this+0x54)->vtable[+0x54](status)  - target class not proven [G: GuiApplication]
        |
DC  GuiApplicationBase::OnNotifyTemperatureStatus 0x404d10ac  (vtable slot +0xf8 of GuiApplication 0x40e06c78)
      status 0..4 -> LiveViewUiState+0x889d, event 0x900002 -> thermometer icon   [F]
      status 4 -> also event 0x130001 to the object at this+0x9c                   [F]
        |
DC  Scheduler message handler FUN_404a84d4 (0x404a84d4)
      0x130001 (0xe0001 + 0x50000) -> cause 6 at 0x404a8674 -> TriggerShutDown FUN_404a8290
      FUN_404a8d74 logs "OverheatStop!!!!!!", shows message 0xd for 2000 ms, powers off   [F]
```

Card and Wi-Fi bypass the GUI:

```
CardTemperatureMonitor 0x404f33b4 task, 5000 ms  -> FUN_404f3718 -> event 0x290001 -> same FUN_404a84d4 -> cause 6
WlanTemperatureMonitor 0x40461498 task, 5000 ms  -> FUN_40461708 -> event 0x600001 -> same FUN_404a84d4 -> cause 6
```

## Status 0..4 (FUN_4063057c, 0x4063057c)

Inputs: sensor temperature x10 (the event value, r1), body thermistor = TemperatureInformationService id 2 as signed char, movie flag `*(LiveViewService+0xa80)+0x38f9` (set in `UpdateMovieSequence` 0x40672d04, cleared at the movie end; used here through FUN_4067c7dc). [F]

| Condition (in this order) | Status |
|---|---|
| `this+0x170 != 0` (switched off, see debug switches) | 0 |
| body >= 65 | **4** |
| sensor >= 65.0 (650) and movie NOT recording | **4** |
| sensor >= 65.0 (650) and movie recording | 1 |
| sensor < 60.0 (600) and body < 60 | 0 |
| otherwise (sensor 60.0..64.9, or body 60..64) | 1 |

- No hysteresis, no debounce, no counter. [F] It re-evaluates every second and notifies only when the value changes (`this+0x174`).
- Status 2 and 3 are never produced here. Nobody produces them: see "Statuses 2 and 3" below. [F]
- Status 4 is the only one that does anything but draw the icon (icon users: `FUN_4051bbd8`, `FUN_40786694`). No movie code reads the status. [F]

## Statuses 2 and 3 (resolved)

Checked 2026-11-27 by reading the code and by scanning the whole image for accesses to offsets 0x89d and 0x89e. Marks as above.

- **Nobody produces 2 or 3.** `GuiApplicationBase::OnNotifyTemperatureStatus` (0x404d10ac) has `case 2` and `case 3` that copy the value, but its only producer found, `CaptureProcessService` (FUN_4063057c), passes 0, 1 or 4. The other writer (below) passes 0, 1 or 4 too. They look like unused levels of the same 0..4 scale. [F for the code, G that no other virtual caller exists: the call is a virtual call and the image was not searched for every `blx` on slot +0xf8]
- **Writer of `LiveViewUiState+0x889d`:** 0x406ce510 (code that Ghidra did not make a function; it is the tail-branch target at 0x404d1138). It adds 0x8000, stores the byte, and if it changed sends event 8 to the listener at `LiveViewUiState+0x8cd0` (same event as for 0x889e). [F]
- **Writer of `LiveViewUiState+0x889e`:** 0x406ce53c (also missing in Ghidra, same shape, tail-branch target at 0x404d1164). Its only caller is the Ghidra-missed function at **0x404d1144**, which is **vtable slot +0xfc** of `GuiApplicationBase` (vtable 0x40e11d6c, slot value at 0x40e11e68; also 0x40e06d74 in the GuiApplication vtable). [F]
  - 0x404d1144 maps its argument: 1 -> 1, 2 -> **4**, anything else -> 0. [F]
  - Zeroed at init by 0x406cc318 / 0x406cc31c (both bytes). [F]
- **Who calls slot +0xfc:** the GUI's command listener (`GuiApplicationBase`+4, vtable 0x40e11f84, OnNotify at 0x404d0f94 -> FUN_404d0768). Event **0x290000** gives `iVar5 = 0x290000 - 0x1e000b - 0x8fff7 + (-0x1fffe) = 0` and takes the branch `(**(vtable + 0xfc))(this, value)` (line 218 of FUN_404d0768). The listener is registered in `GuiApplicationBase::Initialize` (0x404cdae4, `CardTemperatureMonitor::SetCommandListener(.., this+4)`). [F]
- **So `+0x889e` is the SD card level:** `CardTemperatureMonitor` (FUN_404f3718, every 5 s) sends event 0x290000 with FUN_404f34f8: 0 = below warning, 1 = 68 C or more (57 C on a Wi-Fi card), 2 = 72 C or more (60 C). The GUI turns that into 0, 1 or 4. [F]
- **What the GUI does:** `FUN_406ce8e4` returns the larger of `+0x889d` (sensor/body) and `+0x889e` (card). The two users, `FUN_4051bbd8` (0x4051bbd8) and `FUN_40786694` (0x40786694), only test the result for non-zero: one shows or hides the thermometer component, with no difference between 1, 2, 3 and 4. So for the icon, 2 and 3 would look the same as 1 or 4. [F]
- A card at 72 C shows the icon at "4" level but does **not** reach the shutdown through this path: the shutdown comes from the separate event 0x290001 (FUN_404f3718 sends it at 72 C / 60 C, then `FUN_404a84d4`). Only `OnNotifyTemperatureStatus` sends 0x130001, and it does so only for the sensor/body status 4. [F]
- Wi-Fi has no icon: `WlanTemperatureMonitor` sends only the stop event 0x600001. [F]

## Sensors

Region/id mapping is [F] from the CC writes (`FUN_40042484`) and the DC reads (`FUN_4047998c`). The names are [F] from `DebugService::GetThermistorData` (0x405eff20): it reads info ids 7, 12, 9, 10, 11, 13, 8 (= ids 0, 5, 2, 3, 4, 6, 1) into the CSV columns of the header at 0x40e36abc (`Cis, Sd1, M100, J300, Wifi, Sd2, Ccd, Bat, Grip`), so the ids are Cis, Ccd, M100, J300, Wifi, Sd1, Sd2. This fits the ids that the monitors use (id 4 = Wifi, id 5 = Sd1, the card).

| id | shm region | CC source | formula | used by | name [F] |
|---|---|---|---|---|---|
| 0 | 0x38 | ADC ch 0x12 (CC obj+0x1c) | A | SensorTempGuard main value (event 0x2010003) | Cis (sensor plane) |
| 1 | 0x39 | ADC ch 2 | A | sub value (event 0x2010004), not used for status | Ccd |
| 2 | 0x3a | ADC ch 3, mux 0/1 | B | **body value in status (65 / 60)** | M100 |
| 3 | 0x3b | ADC ch 3, other mux | B | debug only | J300 |
| 4 | 0x3c | ADC ch 4 | C | WlanTemperatureMonitor | Wifi |
| 5 | 0x3d | ADC ch 3, mux 2 | A | CardTemperatureMonitor | Sd1 |
| 6 | 0x3e | copy of id 2 raw | A | debug only | Sd2 |

AD codes are treated as 10-bit (the formulas use 1024) [G]. Formulas, checked against the real float helpers in the emulator (`FUN_4030b988` = a-b, `FUN_4030c2a4` = a+b, `FUN_4030c370` = a/b, `FUN_40748728` = a*b, `FUN_4030cb4c` = log10):

- A (ids 0,1,5,6; also 0x409ab3ec for the sensor main value): `T = 4100 / (ln(0.44118*x/(1024-x)) + 13.751) - 273.15`. NTC, B = 4100 K, 25 °C reference. Falls with x.
- B (ids 2,3; 0x40479878 branch): `T = 4034 / (ln(0.75*(1024-x)/x - 0.06912) + 13.53) - 273.15`. Rises with x. x = 0 gives "AD%d Data Error" and -128.
- C (id 4): `T = 4250 / (ln(0.2*x/(1024-x)) + 14.254) - 273.15`. Falls with x.
- Result is cut to a signed char (id 0..6) or, for the sensor main value, to deg C x10 (-20.0..+80.0).

Equivalent AD codes of the limits (computed from the formulas, nearest integer):

| Limit | AD code |
|---|---|
| sensor 60 / 65 °C (A) | 357 / 316 (or less) |
| body 60 / 65 °C (B) | 724 / 752 (or more) |
| card 57 / 60 / 68 / 72 °C (A) | 383 / 357 / 293 / 265 (or less) |
| wifi 67 °C (C) | 474 (or less) |

CC-local temperatures: `FUN_400422f0` (CC, table + log in fixed point) and `FUN_400422c8` (CC, `(AD-0x889)>>3`, clamp -128..127) fill `ThermistorAdService` +0x2a..+0x2f. They are not written to shared RAM by `FUN_40042484`. `+0x2a` and `+0x2c` are Kelvin x 8, `+0x2e` / `+0x2f` signed °C. **AF uses +0x2a** (`AfAccessor`+0x98 = this service): `AfPredictor::SumDefocusCorrections` adds `FUN_40098358` = (T8 - 0x951) x an adjust-data coefficient per sign / 256, 0x951 = 25.0 °C (no term at 25 °C) [F]. AD code 0 (the emulators before the temp-c knob) reads as -39 °C and shifted AF.S by about +50 pulses (`docs/af-loop-model.md` 7, "Thermistor input"). Other readers: `FUN_4004df58` (+0x2c, `FUN_400a809c`), `FUN_40049358` (+0x2f) and the AF debug block `FUN_40049370` (+0x2e, +0x2f) [F, uses not traced].

CC sampling: `FUN_40042484` runs from capture/live-view sequences (callers 0x400226dc, 0x40023cd0, 0x40024ce4, 0x40025fb4, 0x40026784, 0x4004df20) and from pending-command code 0x17 in `FUN_400b24d8`. The debug command `CPU_tempad` (0x400d6234) logs "CIS Tremistor-AD". How often it runs when idle is not known.

Emulator: both emulators hook the CC's one A/D conversion `FUN_40041ff8` (adc, channel, bits) and return the inverse of formulas A, B and C for one temperature: QOM `/machine temp-c` (degrees C, default 25, Studio `--emu` slider -10..70) in `qemu/hw/misc/kp-stub-level.c`, `--set temp_c=25` in `emu/soc/stubs/level.py`. Channel 3 takes formula B unless the DPU mux (`FUN_4002d778`) is 2 (formula A, id 5). So ids 0..5 read the knob within 1 °C; id 6 is a copy of id 2's code that Studio decodes with formula A, so it differs. Tests: `tests/test_qemu_temp.py`, `tests/test_soc_temp.py`.

## Thresholds and timings

| What | Value | Where (word to patch) |
|---|---|---|
| Sensor poll | 1000 ms | `SensorTempGuardService::Create` 0x409aae50 (cyclic timer 1000); task wait timeout `movw #0x3e8` at 0x409ab634 |
| Sensor/body warning (status 1) | sensor 600 (60.0 °C), body 60 | 0x406305f4 `cmp r7,#0x258` = `0xe3570f96`; 0x406305f8 `cmplt r0,#0x3c` = `0xb350003c` |
| Sensor stop (status 4, not in movie) | 650 (65.0 °C) | 0x406305d0 `movw r1,#0x28a` = `0xe300128a` |
| Body stop (status 4, also in movie) | 65 °C | 0x406305c8 `cmp r0,#0x41` = `0xe3500041` |
| Movie exemption for the sensor | branch on movie flag | 0x406305e8 `bne 0x40630600` (taken = status 1) |
| Card poll | 5000 ms | `CardTemperatureMonitor::Create` 0x404f33b4 (cyclic timer 5000) |
| Card stop (cause 6) | 72 °C, or 60 °C if flag +0x58 | 0x404f3740 `moveq r0,#0x48` = `0x03a00048`; 0x404f3744 `movne r0,#0x3c` = `0x13a0003c` |
| Card warning 1 / hot 2 (event 0x290000) | 68 / 72 °C, or 57 / 60 | 0x404f3520 `0x03a02044`, 0x404f351c `0x13a02039`; 0x404f3508 `0x03a03048`, 0x404f3504 `0x13a0303c` |
| Wi-Fi poll | 5000 ms | `WlanTemperatureMonitor::Create` 0x40461498 |
| Wi-Fi stop (cause 6) | 67 °C | 0x40461724 `cmp r0,#0x43` = `0xe3500043` |
| Shutdown message | id 0xd for 2000 ms | `FUN_404a8d74` (0x404a8d74), call `FUN_404e22d4(.., 0xd, 2000)` |
| Event to cause 6 | `moveq r1,#6` | 0x404a8674 in `FUN_404a84d4` |

Card flag +0x58 is set only when the card is a Wi-Fi card (`FlucardSpec::IsFlucard`, `FUN_404f3680`) and a second check passes; then the lower limits apply [F]; what the second check means is [G: card feature test].

Do not change these words without the owner's review. Mods are out of scope here.

## Switches that turn the stop off (all in the firmware)

- Developers-mode token `THERMAL_SHUTDOWN EN|DIS` (parser `FUN_405536ec`, flag byte +0x31, applied in `FUN_40554af4` by `FUN_405e6f14`). `DIS` stores magic `0x5aa5a55a` at store+0x38 (`FUN_40416f7c`, 0x40416f88). `FUN_405e6f3c` (0x405e6f3c) tests it, and `FUN_404a84d4` then drops the events 0x130001, 0x290001 and 0x600001 (0x404a866c). See `docs/modeset-file.md` for the token file. [F]
- Debug key `LIVEVIEW_TEMPERATURE_FREE` (debug-parameter file, see `docs/sysparam.md`): sets byte +0x125, read as flag 0x47 by `FUN_40633a74` into `CaptureProcessService+0x170`, which forces status 0 (no icon, no stop from the sensor/body path). It only works if the debug object is enabled (`FUN_40728cc0` returns 0 if its +4 byte is 0). [F for the key and flag, G for how to enable the object]
- Same function: Developers token `SERIAL_INPUT_EN_MODE` (store+0x2c, `FUN_405e6ec8`) together with a condition on the debug word also sets +0x170. [F, meaning of the 2nd condition G]
- Wi-Fi monitor: skipped when `FUN_405f0664` is 0 (DebugService feature 0x2f off, or Wi-Fi adjust data value 0 is not 1). [F]

## Movie recording

- No movie code (`MovieService`, `H264*`, `LiveViewService::UpdateMovieSequence`) reads a temperature or the status. [F, by search: only the readers of ids 0..13 listed here exist]
- So "movie stops because it is hot" is the camera shutting down (`FUN_404a8d74`) with the movie running. Whether the movie file is closed cleanly on that path was not traced. The shutdown does stop the card tasks (`SchedulerCardControl::TriggerRequestAndWait`) and calls `FUN_404a8c60` first. [G]
- The only recording-related temperature effect is the exemption above: sensor 65 °C or more does not stop a movie (status 1 only). The body value (id 2) at 65 °C still does.
- No link to the 25-minute cap (`docs/bitrate.md`).

## Open questions

- [x] Find who produces statuses 2 and 3 and the writer of `LiveViewUiState+0x889e`: nobody produces 2 or 3; `+0x889e` is the card level (0/1/4) written via `GuiApplicationBase` slot +0xfc, see "Statuses 2 and 3".
- [ ] Prove that `(CaptureProcessService+0x54)->vtable[+0x54]` is `GuiApplication` slot +0xf8 (0x404d10ac). Status 4 has no other caller found.
- [ ] Find what `FUN_404e597c` (info id 1 of the object at Scheduler+0xc0 +0x4c equals 0x29) means. When true, cause-6 shutdowns are skipped.
- [ ] Find the CC trigger that samples ADC when idle (pending code 0x17, `FUN_400af758`, who posts it), and the real ADC bit width.
- [ ] Check whether the RX113 reports battery/grip temperature (CSV columns `Bat(Temp)`, `Grip(Temp)`) and whether the RX113 can power off on its own at high temperature. Not looked at (`docs/rx113-boot.md` has nothing on this).
- [ ] Check that the other listeners of the 1 s event (AeSensorService 0x40663a34, CaptureBayerService 0x4092d67c, LiveViewService 0x4066f784) do not stop anything. LiveViewService ignores 0x2010002 (`LV::fn_406708ec`); 0x2010003/4 not checked there.
- [ ] Trace whether the movie file is finalized on cause-6 shutdown.
- [ ] Other sources of cause 6 through `FUN_404a8414` (event table at Scheduler+0xc4, `FUN_404e1a34`) were not read.
- [ ] Confirm sensor names (M100, J300) from a board photo or service manual; the Cis, Ccd, Wifi, Sd1, Sd2 order is from the firmware, the board parts are not known.
