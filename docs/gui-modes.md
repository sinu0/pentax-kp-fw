# GUI modes: the CreateMode table (fw 1.31, DC)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. On QEMU: `tests/test_qemu_liveview.py`.

## Where and how

- `GuiModeManager::CreateMode` (`0x406eb600`, `unpacked/decomp/GuiModeManager/CreateMode_406eb600.c`) takes a mode id 1..259. If slot `this + id*4` is empty it runs a switch over the id; every case is `operator_new(size)`, then a constructor `FUN_x()`, and stores the object at `this + id*4`. After the switch it fills the common fields, points `+8` at the mode property block `this + 0x414 + id*0x34`, and calls vtable slot `+0x3c` (start).
- The switch is split by Ghidra into `id == 0x84`, a switch for 0x85..0x103 and a switch for 1..0x83. There are 260 labels (0..259); 253 build an object, 7 go to the default (0, 59, 60, 113, 119, 128, 144), which logs `NoCreateMode %d` and asserts (`GuiModeManager.cpp` line 0x71b).
- Special cases: 257 (0x101) calls the `PlaybackModeBase` ctor `0x406f9e40` itself and stores its own vtable (`0x40e1f0f8`); 259 (0x103, startup) is also stored at `+0x391c`. Every other case calls one ctor; no ctor is shared between ids.
- Each ctor calls a base ctor and then writes its vtable to `+0`. Base ctors (column `base`):

  | Tag | Base ctor | Class | Used by |
  |---|---|---|---|
  | G | `0x406e2cf0` | `GuiModeBase` (inferred: every mode vtable has `GuiModeBase::BuildUp` in slot 39) | dialogs, setup screens, tests |
  | S | `0x405b0c54` | unnamed `GuiModeBase` subclass | shooting: live view, guide, WB/ISO/drive popups, control panels |
  | D | `0x405b06d8` | unnamed `GuiModeBase` subclass | status screen, startup, GPS compass, level |
  | P | `0x406f9e40` | `PlaybackModeBase` (vtable has `PlaybackModeBase::SwitchCardSlot`, `PlaybackModeBase.cpp`) | playback and editing |
  | PS | `0x408fa6d8` | unnamed `PlaybackModeBase` subclass | single-image playback 190..193 |
  | PR | `0x406a01a8` | unnamed `PlaybackModeBase` subclass | RAW development 211, 224..251 |
  | CP | `0x408fb2f0` | unnamed `GuiModeBase` subclass | control-panel item popups 32..73 |
  | M | `0x408f8054` | `MenuModeBase` (vtable methods assert `MenuModeBase.cpp`) | the MENU pages 74..91 |

## How the names were found

Scripts (not in the repo) parsed the switch, read each ctor's vtable from `main.bin`, and kept the vtable entries that belong to that class only (not in any other mode vtable). Evidence, strongest first:

- `vt`: those own methods are named `Class::...` in `index.tsv` or assert with `Class.cpp` (`strings.tsv`). Counted as confident.
- `range`: the code from the ctor to the next ctor holds `Class::` functions or `Class.cpp` asserts. Marked (inferred).
- `emu`: the id was seen in the level-2 emulator log `New Mode Id N` and the ctor in the `--trace` output.
- `cp item`: `FUN_4079eea8` (still, `StillControlPanelMode` vtable method) and `FUN_407a6d30` (movie, `MovieControlPanelMode`) switch over the control-panel item enum (`UserData::GetStillControlPanelItem` / `GetMovieControlPanelItem` of the cursor slot) and pass the popup mode id to `FUN_406e34bc`. The item names are the GUI text-list tables `0x40a687d4` (still, 39 entries 0..38) and `0x40a6a1cc` (movie, 20 entries): `{u16 item, u16 0, u32 text}` entries ending in `0x40eced4c`, read by `FUN_4093fe94` (component `+0x1b8`). Texts are per-language `{len, ptr}` arrays, English first; each byte is the character minus `0x1e`. A row named this way is (confirmed) when the switch maps the item to one id; `LV`/`OVF` variants pick by `+0x92` = `FUN_4070b3e8` (inferred live view: the LV AF Mode popup cycles 2 values, the viewfinder one 3), the movie AF Mode picks 56 or 31 by `+0x47`.
- `Capture/Movie/Playback/Setup line i`: the `*MenuLineParts::SetMenuLineInfo` functions index a line-descriptor table (`0x410001d4` capture, 34 lines; `0x41000340` movie, 12; `0x410003b4` playback, 7; `0x410003e0` setup, 28; pointers at `DAT_408b3d28`, `DAT_408b7a14`, `DAT_40901704`, `DAT_408bb6ac`). Descriptor `+0x10` = line type, `+0x12` = mode id that OK opens (0 = inline value), `+0x14` / `+0x18` = short / long text. Ids also walked in QEMU ([menu-map](menu-map.md), sub-screens table) say so; the walk matches every one of them. The custom-menu table (`DAT_407c2474` -> `0x41023914`, 25 x 0x20) is filled at boot from ROM templates at `0x40a8e2d0`; decoded in [menu-map](menu-map.md#custom-function-table-0x41023914-25-x-0x20): lines open 186 (argument = CF index 0..23), 187 for index 22 (AF Fine Adjustment), 189 for index 24 (Reset).
- `range text` / `opened by`: deeper sub-dialogs, named by the text arrays their code range references (the ctor starts each class's code) and by the parent whose range passes the id to `FUN_406e34bc`. Always (inferred).

All 125 `*Mode.cpp` assert names in the binary that belong to GUI modes are used; about 100 classes have no assert, log or name string at all (header-only or assert-free code), so they stay `unnamed`, with the base and a neighbour hint.

Count: 253 classes; 179 named with confidence, 49 named or described as (inferred) (17 of them the MENU pages 74..90), 25 unnamed. Of the popups 31..73 and dialogs 92..189 only 127 is still unnamed (no strings, no caller with a constant id).

## Table

| id | hex | constructor | class | evidence |
|---|---|---|---|---|
| 1 | 0x1 | `FUN_405b38a4` | StatusDisplayMode | vt: StatusDisplayMode::* methods, StatusDisplayMode.cpp asserts; emu: boot; base D |
| 2 | 0x2 | `FUN_40748ed8` | ShootingGuideMode | range: ShootingGuideMode::DoAcceptFx inside its methods; calls TranceGuideTime; emu: +live enters 2, then 3 after ~3.2 s; base S |
| 3 | 0x3 | `FUN_40516240` | LiveViewMode | vt: LiveViewMode::HandleSwitchDown etc. (LiveImageModeBase subclass); emu: +live; base S |
| 4 | 0x4 | `FUN_4074e3f8` | ImageViewMode | vt: own methods assert ImageViewMode.cpp; base G |
| 5 | 0x5 | `FUN_40783d98` | FileOperationMode | vt: own methods assert FileOperationMode.cpp; base S |
| 6 | 0x6 | `FUN_40787bb0` | OperationWarningMode | vt: own methods assert OperationWarningMode.cpp; base S |
| 7 | 0x7 | `FUN_40528f6c` | WaitProcessMode | vt: own methods assert WaitProcessMode.cpp; base G |
| 8 | 0x8 | `FUN_40788d18` | GpsCompassMode | vt: own methods assert GpsCompassMode.cpp; base D |
| 9 | 0x9 | `FUN_4078d804` | ElectronicLevelDisplayMode | vt: own methods assert ElectronicLevelDisplayMode.cpp; base D |
| 10 | 0xa | `FUN_4052c684` | IntervalShootingMode | vt: own methods assert IntervalShootingMode.cpp; base G |
| 11 | 0xb | `FUN_407496dc` | ShootingGuideUserMode | vt: own methods assert ShootingGuideUserMode.cpp; base S |
| 12 | 0xc | `FUN_40785ce4` | FramingAdjustMode | vt: own methods assert FramingAdjustMode.cpp; base S |
| 13 | 0xd | `FUN_4052df24` | unnamed (G) | code next to IntervalShootingMode; code after IntervalShootingMode; base G |
| 14 | 0xe | `FUN_4052a718` | WLanLiveViewMode | vt: own methods assert WLanLiveViewMode.cpp; base S |
| 15 | 0xf | `FUN_40791800` | AeSensorAfePhaseAdjustMode | vt: own methods assert AeSensorAfePhaseAdjustMode.cpp; adjusts 10 AFE phase registers (`FUN_409cf38c`/`FUN_409cf300`) and exits to `0x106` on OK/MENU; **no caller in fw 1.31** passes mode id `0xf` to `FUN_406e34bc`, `FUN_405524a0`, `FUN_404d06c0`, or any menu/control-panel table (orphaned factory screen); base S |
| 16 | 0x10 | `FUN_4075c1cc` | DriveSetMode | vt: own methods assert DriveSetMode.cpp; base S |
| 17 | 0x11 | `FUN_40764af4` | unnamed (S) | calls GuiModeTool::SetDriveTempSettingParam; code after DriveSetMode; base S |
| 18 | 0x12 | `FUN_4077f85c` | StrobeSetMode | vt: own methods assert StrobeSetMode.cpp; base S |
| 19 | 0x13 | `FUN_4075782c` | WhiteBalanceSetMode | vt: own methods assert WhiteBalanceSetMode.cpp; base S |
| 20 | 0x14 | `FUN_40754c74` | WbFineTuneSetMode | vt: own methods assert WbFineTuneSetMode.cpp; base S |
| 21 | 0x15 | `FUN_40752eb0` | ManualWhiteBalanceSetMode | vt: own methods assert ManualWhiteBalanceSetMode.cpp; base S |
| 22 | 0x16 | `FUN_40766534` | IsoSetMode | cp item: still 7 Sensitivity; vt: own methods assert IsoSetMode.cpp; base S |
| 23 | 0x17 | `FUN_40768d28` | CustomImageMode | cp item: still 1 Custom Image; movie 1 Custom Image; vt: own methods assert CustomImageMode.cpp; base S |
| 24 | 0x18 | `FUN_4076d2f8` | CustomImageParameterMode | vt: own methods assert CustomImageParameterMode.cpp; base S |
| 25 | 0x19 | `FUN_40774b88` | ShootingDigitalFilterMode | cp item: still 20 Digital Filter; movie 12 Digital Filter; vt: own methods assert ShootingDigitalFilterMode.cpp; base S |
| 26 | 0x1a | `FUN_40777164` | ShootingDigitalFilterParameterMode | vt: own methods assert ShootingDigitalFilterParameterMode.cpp; base S |
| 27 | 0x1b | `FUN_40781b34` | ScenePalletMode | vt: own methods assert ScenePalletMode.cpp; base S |
| 28 | 0x1c | `FUN_4079fe90` | StillControlPanelMode | vt: own methods assert StillControlPanelMode.cpp; emu: INFO; base S |
| 29 | 0x1d | `FUN_407a76e0` | MovieControlPanelMode | vt: own method asserts MovieControlPanelMode.cpp; base S |
| 30 | 0x1e | `FUN_407b46b0` | ResetControlPanelMode | vt: own methods assert ResetControlPanelMode.cpp; base G |
| 31 | 0x1f | `FUN_407bce5c` | AF Mode popup (inferred) | cp item: movie 2 AF Mode else; no strings; base G |
| 32 | 0x20 | `FUN_407b07ec` | AF Active Area (live view) popup (inferred) | cp item: still 3 AF Active Area LV; movie 3 AF Active Area; no strings; base CP |
| 33 | 0x21 | `FUN_407b1eec` | ShootingHdrPanelMode | cp item: still 21 HDR Capture; vt: own methods assert ShootingHdrPanelMode.cpp; base CP |
| 34 | 0x22 | `FUN_407a7c10` | Distortion Correction popup (confirmed) | cp item: still 28 Distortion Correction; no strings; base CP |
| 35 | 0x23 | `FUN_4079404c` | Lat-Chromatic-Ab Adj popup (confirmed) | cp item: still 30 Lat-Chromatic-Ab Adj; ctor sits inside StillControlPanelMode.cpp code; base CP |
| 36 | 0x24 | `FUN_407a8584` | Highlight Correction popup (confirmed) | cp item: still 14 Highlight Correction; movie 10 Highlight Correction; no strings; base CP |
| 37 | 0x25 | `FUN_407aefe8` | Shadow Correction popup (confirmed) | cp item: still 15 Shadow Correction; movie 11 Shadow Correction; code after ResolutionPanelMode; base CP |
| 38 | 0x26 | `FUN_407a9310` | TextureEmphasisPanelMode | cp item: still 18 Clarity; vt: own methods assert TextureEmphasisPanelMode.cpp; base CP |
| 39 | 0x27 | `FUN_407ab2f0` | Shake Reduction popup (confirmed) | cp item: still 25 Shake Reduction; movie 13 Movie SR; no strings; base CP |
| 40 | 0x28 | `FUN_407ac218` | File Format popup (confirmed) | cp item: still 11 File Format; no strings; base CP |
| 41 | 0x29 | `FUN_407ae68c` | ResolutionPanelMode | cp item: still 12 JPEG Recorded Pixels; vt: own methods assert ResolutionPanelMode.cpp; base CP |
| 42 | 0x2a | `FUN_407acb70` | JPEG Quality popup (confirmed) | cp item: still 13 JPEG Quality; no strings; base CP |
| 43 | 0x2b | `FUN_407ab828` | AA Filter Simulator popup (confirmed) | cp item: still 24 AA Filter Simulator; no strings; base CP |
| 44 | 0x2c | `FUN_407b92fc` | Outdoor View Setting popup (confirmed) | cp item: still 35 Outdoor View Setting; movie 16 Outdoor View Setting; no strings; base CP |
| 45 | 0x2d | `FUN_407b9fec` | Night Vision LCD Display popup (confirmed) | cp item: still 36 Night Vision LCD Display; movie 17 Night Vision LCD Display; no strings; base CP |
| 46 | 0x2e | `FUN_407b9a84` | External Input Devices popup (confirmed) | cp item: still 38 External Input Devices; movie 19 External Input Devices; no strings; base CP |
| 47 | 0x2f | `FUN_407aa58c` | Recorded Pixels popup (confirmed) | cp item: movie 7 Recorded Pixels; strings "%dx%d", "1234x5678"; code after TextureEmphasisPanelMode; base CP |
| 48 | 0x30 | `FUN_407a9834` | Framerate popup (confirmed) | cp item: movie 8 Framerate; code after TextureEmphasisPanelMode; base CP |
| 49 | 0x31 | `FUN_407af7c8` | AF Active Area (viewfinder) popup (inferred) | cp item: still 3 AF Active Area OVF; code after ResolutionPanelMode; base CP |
| 50 | 0x32 | `FUN_407b15fc` | High-ISO NR popup (confirmed) | cp item: still 17 High-ISO NR; no strings; base CP |
| 51 | 0x33 | `FUN_407ae150` | Slow Shutter Speed NR popup (confirmed) | cp item: still 16 Slow Shutter Speed NR; no strings; base CP |
| 52 | 0x34 | `FUN_407aab4c` | Peripheral Illumin. Corr. popup (confirmed) | cp item: still 29 Peripheral Illumin. Corr.; no strings; base CP |
| 53 | 0x35 | `FUN_407a8ee0` | Diffraction Correction popup (confirmed) | cp item: still 31 Diffraction Correction; no strings; base CP |
| 54 | 0x36 | `FUN_407ad190` | AE Metering popup (confirmed) | cp item: still 6 AE Metering; movie 6 AE Metering; no strings; base CP |
| 55 | 0x37 | `FUN_407ad838` | AF Mode (viewfinder) popup (inferred) | cp item: still 2 AF Mode OVF; no strings; base CP |
| 56 | 0x38 | `FUN_407add3c` | AF Mode (live view) popup (inferred) | cp item: still 2 AF Mode LV; movie 2 AF Mode +0x47=1; no strings; base CP |
| 57 | 0x39 | `FUN_407a77e8` | AF Assist Light popup (confirmed) | cp item: still 5 AF Assist Light; movie 5 AF Assist Light; no strings; base CP |
| 58 | 0x3a | `FUN_407a8040` | Focus Peaking popup (confirmed) | cp item: still 4 Focus Peaking; movie 4 Focus Peaking; no strings; base CP |
| 59 | 0x3b | - | (no case) | NoCreateMode assert |
| 60 | 0x3c | - | (no case) | NoCreateMode assert |
| 61 | 0x3d | `FUN_407bbd14` | Program Line popup (confirmed) | cp item: still 9 Program Line; code after IsoAutoPanelMode; base CP |
| 62 | 0x3e | `FUN_407b4fa8` | Skin Tone popup (confirmed) | cp item: still 19 Skin Tone; code after ResetControlPanelMode; base CP |
| 63 | 0x3f | `FUN_407b5524` | RealResolutionPanelMode | cp item: still 22 Pixel Shift Resolution; vt: own methods assert RealResolutionPanelMode.cpp; base CP |
| 64 | 0x40 | `FUN_407b6714` | ASTROTRACER popup (confirmed) | cp item: still 23 ASTROTRACER; code after RealResolutionPanelMode; base CP |
| 65 | 0x41 | `FUN_407b6b44` | Horizon Correction popup (confirmed) | cp item: still 26 Horizon Correction; code after RealResolutionPanelMode; base CP |
| 66 | 0x42 | `FUN_407bc60c` | Composition Adjust. popup (confirmed) | cp item: still 27 Composition Adjust.; code after IsoAutoPanelMode; base CP |
| 67 | 0x43 | `FUN_407b6f64` | GridLvPanelMode | cp item: still 33 Grid Display; movie 14 Grid Display; vt: own methods assert GridLvPanelMode.cpp; base CP |
| 68 | 0x44 | `FUN_407b8628` | Electronic Level (viewfinder) popup (inferred) | cp item: still 34 Electronic Level OVF; code after GridLvPanelMode; base CP |
| 69 | 0x45 | `FUN_407b8a58` | Electronic Level (live view) popup (inferred) | cp item: still 34 Electronic Level LV; movie 15 Electronic Level; code after GridLvPanelMode; base CP |
| 70 | 0x46 | `FUN_407b8e90` | Wi-Fi popup (confirmed) | cp item: still 37 Wi-Fi; movie 18 Wi-Fi; code after GridLvPanelMode; base CP |
| 71 | 0x47 | `FUN_407b36b8` | Recording Sound Level popup (confirmed) | cp item: movie 9 Recording Sound Level; code after ShootingHdrPanelMode; base CP |
| 72 | 0x48 | `FUN_407bca3c` | Shutter Mode Selection popup (confirmed) | cp item: still 10 Shutter Mode Selection; no strings; base CP |
| 73 | 0x49 | `FUN_407ba4bc` | IsoAutoPanelMode | cp item: still 8 ISO Sensitivity Options; vt: own methods assert IsoAutoPanelMode.cpp; base CP |
| 74 | 0x4a | `FUN_407bd08c` | unnamed MenuModeBase subclass: still-capture menu, page 1 (inferred) | ctor = MenuModeBase ctor 408f8054 + vtable 0x40e0b8c0; BuildUp FUN_407bd0b4 draws the tab bar; slot-74 method FUN_407bd560 fills 7 lines with SetMenuLineInfoCapture; emu: MENU, first line Custom Image; base M |
| 75 | 0x4b | `FUN_407bd6b0` | unnamed MenuModeBase subclass: capture menu page 2 (inferred) | SetMenuLineInfoCapture; base M |
| 76 | 0x4c | `FUN_407bdd2c` | unnamed MenuModeBase subclass: capture menu page 3 (inferred) | SetMenuLineInfoCapture; base M |
| 77 | 0x4d | `FUN_407be32c` | unnamed MenuModeBase subclass: capture menu page 4 (inferred) | SetMenuLineInfoCapture; base M |
| 78 | 0x4e | `FUN_407be92c` | unnamed MenuModeBase subclass: capture menu page 5 (inferred) | SetMenuLineInfoCapture; base M |
| 79 | 0x4f | `FUN_407bef30` | unnamed MenuModeBase subclass: movie menu page 1 (inferred) | SetMenuLineInfoMovie; base M |
| 80 | 0x50 | `FUN_407bf4b0` | unnamed MenuModeBase subclass: movie menu page 2 (inferred) | SetMenuLineInfoMovie; base M |
| 81 | 0x51 | `FUN_407bf9fc` | unnamed MenuModeBase subclass: playback menu page 1 (inferred) | SetMenuLineInfoPlayback; base M |
| 82 | 0x52 | `FUN_407bffd8` | unnamed MenuModeBase subclass: setup menu page 1 (inferred) | SetMenuLineInfoSetup; base M |
| 83 | 0x53 | `FUN_407c05f8` | unnamed MenuModeBase subclass: setup menu page 2 (inferred) | SetMenuLineInfoSetup; base M |
| 84 | 0x54 | `FUN_407c0c1c` | unnamed MenuModeBase subclass: setup menu page 3 (inferred) | SetMenuLineInfoSetup; base M |
| 85 | 0x55 | `FUN_407c125c` | unnamed MenuModeBase subclass: setup menu page 4 (inferred) | SetMenuLineInfoSetup; base M |
| 86 | 0x56 | `FUN_407c186c` | unnamed MenuModeBase subclass: setup menu page 5 (inferred) | SetMenuLineInfoSetup; base M |
| 87 | 0x57 | `FUN_407c1e70` | unnamed MenuModeBase subclass: custom menu page 1 (inferred) | own line table (FUN_407c231c), no SetMenuLineInfo*; base M |
| 88 | 0x58 | `FUN_407c2478` | unnamed MenuModeBase subclass: custom menu page 2 (inferred) | own line table (FUN_407c231c), no SetMenuLineInfo*; base M |
| 89 | 0x59 | `FUN_407c2a80` | unnamed MenuModeBase subclass: custom menu page 3 (inferred) | own line table (FUN_407c231c), no SetMenuLineInfo*; base M |
| 90 | 0x5a | `FUN_407c3090` | unnamed MenuModeBase subclass: custom menu page 4 (inferred) | own line table (FUN_407c231c), no SetMenuLineInfo*; base M |
| 91 | 0x5b | `FUN_407c36a0` | TestMenuMode (hidden 6th MENU tab, Tab 4) | 4 `TestMenuLineParts` lines (`0x33..0x36`, table `0x41000474`) opening modes 183, 182, 185, 184; skipped in `FUN_406ed554` unless `IsDebugMode()` (`FUN_4071c3d8`, `CAMERA_MODE` `DEBUG_MODE`) is enabled; emu: verified via `MENU` + front e-dial; base M |
| 92 | 0x5c | `FUN_407c3a74` | Image Capture Settings sub-screen (confirmed) | Capture line 10 "Image Capture Settings" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 93 | 0x5d | `FUN_407c61ec` | PhaseDetectionAfSettingMode | Capture line 1 "AF with Viewfinder" opens it, confirmed in QEMU (menu-map); vt: own methods assert PhaseDetectionAfSettingMode.cpp; base G |
| 94 | 0x5e | `FUN_407c7e98` | option sub-popup of AF with Viewfinder (93) (inferred) | opened by 93 (`FUN_407c7d28`, arg 0xa6..0xa9 per line), returns to 93 (`FUN_407c94d0`); no strings; base G |
| 95 | 0x5f | `FUN_407c95a8` | ContrastAfSettingMode | Capture line 2 "AF with Live View" opens it, confirmed in QEMU (menu-map); vt: own methods assert ContrastAfSettingMode.cpp; base G |
| 96 | 0x60 | `FUN_407cb36c` | option sub-popup of AF with Live View (95) (inferred) | opened by 95 (`FUN_407cb1d8`), returns to 95 (`FUN_407cc98c`); no strings; base G |
| 97 | 0x61 | `FUN_407fbcc0` | Exposure Mode sub-screen (inferred: line not shown on the KP, menu-map page 1) | Capture line 8 "Exposure Mode" opens it (static, not walked in QEMU); no strings; base G |
| 98 | 0x62 | `FUN_407cca6c` | HDR Capture sub-screen (confirmed) | Capture line 18 "HDR Capture" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 99 | 0x63 | `FUN_407ce200` | LensCorrectionMode | Capture line 25 "Lens Correction" opens it (static, not walked in QEMU); vt: own methods assert LensCorrectionMode.cpp; base G |
| 100 | 0x64 | `FUN_407fcde4` | Shutter Mode Selection sub-screen (confirmed) | Capture line 9 "Shutter Mode Selection" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 101 | 0x65 | `FUN_407cff4c` | D-Range Settings sub-screen (confirmed) | Capture line 13 "D-Range Settings" opens it, confirmed in QEMU (menu-map); code after LensCorrectionMode; base G |
| 102 | 0x66 | `FUN_407d1058` | Noise Reduction sub-screen (confirmed) | Capture line 14 "Noise Reduction" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 103 | 0x67 | `FUN_407d24ec` | High-ISO NR sub-screen of Noise Reduction (102) (inferred) | range text "High-ISO NR"; opened by 102 (`FUN_407d23bc`); no strings; base G |
| 104 | 0x68 | `FUN_407fd948` | Pixel Shift Resolution sub-screen (confirmed) | Capture line 19 "Pixel Shift Resolution" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 105 | 0x69 | `FUN_407d4a4c` | AstroTracerSettingMode | Capture line 20 "ASTROTRACER" opens it, confirmed in QEMU (menu-map); vt: own methods assert AstroTracerSettingMode.cpp; base G |
| 106 | 0x6a | `FUN_407d59b8` | Viewfinder Overlay sub-screen (confirmed) | Capture line 27 "Viewfinder Overlay" opens it, confirmed in QEMU (menu-map); code after AstroTracerSettingMode; base G |
| 107 | 0x6b | `FUN_407d6b44` | Live View sub-screen (confirmed) | Capture line 28 "Live View" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 108 | 0x6c | `FUN_407d872c` | Grid Display sub-screen of Live View (107) (inferred) | range text "Grid Display"; opened by 107 (`FUN_407d85c4`); no strings; base G |
| 109 | 0x6d | `FUN_407dc8a0` | Instant Review sub-screen (confirmed) | Capture line 29 "Instant Review" opens it, confirmed in QEMU (menu-map); code after FocalLengthMode; base G |
| 110 | 0x6e | `FUN_407e0158` | StillButtonCustomizeMode | Capture line 31 "Button Customization" opens it, confirmed in QEMU (menu-map); vt: own methods assert StillButtonCustomizeMode.cpp; base G |
| 111 | 0x6f | `FUN_407e1d98` | StillButtonCustomizeFxMode | vt: own methods assert StillButtonCustomizeFxMode.cpp; base G |
| 112 | 0x70 | `FUN_407e5bfc` | AF/AE-L Button setting (Button Customization) (inferred) | range text "AF/AE-L Button"; opened by 111 (`FUN_407e1b40`); code after StillButtonCustomizeFxMode; base G |
| 113 | 0x71 | - | (no case) | NoCreateMode assert |
| 114 | 0x72 | `FUN_407e673c` | StillEDialCustomizeSelectMode | vt: own methods assert StillEDialCustomizeSelectMode.cpp; base G |
| 115 | 0x73 | `FUN_407e9440` | StillEDialCustomizeSettingMode | vt: own methods assert StillEDialCustomizeSettingMode.cpp; base G |
| 116 | 0x74 | `FUN_407edd44` | E-Dial Rotation Direction (inferred) | range text "Rotation Direction"; opened by 115 (`HandleSwitchDown_407e9178`); code after StillEDialCustomizeSettingMode; base G |
| 117 | 0x75 | `FUN_407eed38` | Function Dial setting (Button Customization) (inferred) | range text "Function Dial"; opened by 111 (`FUN_407e1b40`); no strings; base G |
| 118 | 0x76 | `FUN_407de460` | Memory sub-screen (confirmed) | Capture line 32 "Memory" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 119 | 0x77 | - | (no case) | NoCreateMode assert |
| 120 | 0x78 | `FUN_407da39c` | FocalLengthMode | cp item: still 32 Input Focal Length; vt: own methods assert FocalLengthMode.cpp; base G |
| 121 | 0x79 | `FUN_407f0558` | UserMode | Capture line 33 "Save USER Mode" opens it, confirmed in QEMU (menu-map); vt: own methods assert UserMode.cpp; base G |
| 122 | 0x7a | `FUN_407f11c4` | UserSelectMode | vt: own methods assert UserSelectMode.cpp; base G |
| 123 | 0x7b | `FUN_407f233c` | Save USER Mode: Save Settings (inferred) | range text "Save Settings"; opened by 121 (`FUN_407f2180`); code after UserSelectMode; base G |
| 124 | 0x7c | `FUN_407f2b90` | UserSetConfirmMode | vt: own methods assert UserSetConfirmMode.cpp; base G |
| 125 | 0x7d | `FUN_407f7278` | Save USER Mode: Reset USER Mode (inferred) | range text "Reset USER Mode"; opened by 121 (`FUN_407f2180`); code after UserSetConfirmMode; base G |
| 126 | 0x7e | `FUN_407f8cd8` | IsoAutoSettingMode | Capture line 6 "ISO AUTO Setting" opens it, confirmed in QEMU (menu-map); vt: own methods assert IsoAutoSettingMode.cpp; base G |
| 127 | 0x7f | `FUN_407d98f0` | unnamed (G) | no strings; base G |
| 128 | 0x80 | - | (no case) | NoCreateMode assert |
| 129 | 0x81 | `FUN_407f79e0` | DisplaySetMode | Capture line 30 "Other Display Settings" opens it, confirmed in QEMU (menu-map); vt: own methods assert DisplaySetMode.cpp; base G |
| 130 | 0x82 | `FUN_407fed30` | MovieContrastAfSettingMode | Movie line 0 "AF with Live View" opens it, confirmed in QEMU (menu-map); vt: own methods assert MovieContrastAfSettingMode.cpp; base G |
| 131 | 0x83 | `FUN_40800804` | movie Capture Settings sub-screen (confirmed) | Movie line 3 "Movie Capture Settings" opens it, confirmed in QEMU (menu-map); code after MovieContrastAfSettingMode; base G |
| 132 | 0x84 | `FUN_40801ce0` | movie Recording Sound Level sub-screen (confirmed) | Movie line 5 "Recording Sound Level" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 133 | 0x85 | `FUN_40803168` | movie D-Range Settings sub-screen (confirmed) | Movie line 7 "D-Range Settings" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 134 | 0x86 | `FUN_40805418` | movie Live View sub-screen (confirmed) | Movie line 10 "Live View" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 135 | 0x87 | `FUN_40804254` | movie Grid Display sub-screen of Live View (134) (inferred) | range text "Grid Display"; opened by 134 (`FUN_4080534c`); no strings; base G |
| 136 | 0x88 | `FUN_40807b40` | MovieButtonCustomizeMode | Movie line 11 "Button Customization" opens it, confirmed in QEMU (menu-map); vt: own methods assert MovieButtonCustomizeMode.cpp; base G |
| 137 | 0x89 | `FUN_40807000` | movie AF/AE-L Button setting (inferred) | range text "AF/AE-L Button"; opened by 136 (`FUN_408085a4`); no strings; base G |
| 138 | 0x8a | `FUN_408096c4` | MovieEDialCustomizeSelectMode | vt: own methods assert MovieEDialCustomizeSelectMode.cpp; base G |
| 139 | 0x8b | `FUN_4080c3c8` | MovieEDialCustomizeSettingMode | vt: own methods assert MovieEDialCustomizeSettingMode.cpp; base G |
| 140 | 0x8c | `FUN_408086d0` | movie E-Dial Rotation Direction (inferred) | range text "Rotation Direction"; opened by 139 (`HandleSwitchDown_4080c100`); code after MovieButtonCustomizeMode; base G |
| 141 | 0x8d | `FUN_4083dc78` | ProtectAllMode | Playback line 1 "Protect All Images" opens it (static, not walked in QEMU); vt: own methods assert ProtectAllMode.cpp; base P |
| 142 | 0x8e | `FUN_4083e7c4` | DeleteAllMode | Playback line 2 "Delete All Images" opens it (static, not walked in QEMU); vt: own methods assert DeleteAllMode.cpp; base P |
| 143 | 0x8f | `FUN_4083f658` | SlideShowSettingMode | Playback line 0 "Slideshow" opens it (static, not walked in QEMU); vt: own methods assert SlideShowSettingMode.cpp; base P |
| 144 | 0x90 | - | (no case) | NoCreateMode assert |
| 145 | 0x91 | `FUN_408423b0` | playback LCD Display sub-screen (confirmed) | Playback line 5 "LCD Display" opens it, confirmed in QEMU (menu-map); code after SlideShowSettingMode; base G |
| 146 | 0x92 | `FUN_40843354` | playback Grid Display sub-screen of LCD Display (145) (inferred) | range text "Grid Display"; opened by 145 (`FUN_4084444c`); no strings; base G |
| 147 | 0x93 | `FUN_4082e47c` | initial-setting screen (inferred: first boot) | opens Language 148 (`FUN_40812a30`) and World Time 150 (`FUN_408190d8`), both check "came from 147" (`+0x4e == 0x93`); no strings; code after FormatMode; base G |
| 148 | 0x94 | `FUN_40810040` | LanguageSetMode | Setup line 0 "Language/~" opens it, confirmed in QEMU (menu-map); vt: own methods assert LanguageSetMode.cpp; base G |
| 149 | 0x95 | `FUN_40812ba0` | DateTimeSetMode | Setup line 1 "Date Adjustment" opens it, confirmed in QEMU (menu-map); vt: own methods assert DateTimeSetMode.cpp; base G |
| 150 | 0x96 | `FUN_40816640` | WorldTimeSetMode | Setup line 2 "World Time" opens it, confirmed in QEMU (menu-map); vt: own methods assert WorldTimeSetMode.cpp; base G |
| 151 | 0x97 | `FUN_40817be8` | WorldTimeLocalSetMode | vt: own methods assert WorldTimeLocalSetMode.cpp; base G |
| 152 | 0x98 | `FUN_408192a0` | Sound Effects sub-screen (confirmed) | Setup line 4 "Sound Effects" opens it, confirmed in QEMU (menu-map); code after WorldTimeLocalSetMode; base G |
| 153 | 0x99 | `FUN_4081abc0` | Sound Effects second page / item (inferred) | range text "Sound Effects"; opened by 152 (`FUN_4081a98c`); no strings; base G |
| 154 | 0x9a | `FUN_4083450c` | Indicator Lamps sub-screen (confirmed) | Setup line 8 "Indicator Lamps" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 155 | 0x9b | `FUN_4081bc28` | LCD Display Settings sub-screen (confirmed) | Setup line 5 "LCD Display Settings" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 156 | 0x9c | `FUN_4052f588` | DustAlertMode | vt: own methods assert DustAlertMode.cpp; base G |
| 157 | 0x9d | `FUN_40821e78` | FolderCreateMode | Setup line 15 "Create New Folder" opens it (static, not walked in QEMU); vt: own methods assert FolderCreateMode.cpp; base G |
| 158 | 0x9e | `FUN_4082468c` | CopyrightInfoMode | Setup line 19 "Copyright Information" opens it, confirmed in QEMU (menu-map); vt: own methods assert CopyrightInfoMode.cpp; base G |
| 159 | 0x9f | `FUN_408255fc` | CopyrightInfoSetMode | vt: own methods assert CopyrightInfoSetMode.cpp; base G |
| 160 | 0xa0 | `FUN_4082f6f4` | ResetMode | Setup line 27 "Reset" opens it (static, not walked in QEMU); vt: own methods assert ResetMode.cpp; base G |
| 161 | 0xa1 | `FUN_4083517c` | GPS/E-Compass sub-screen (confirmed) | Setup line 10 "GPS/E-Compass" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 162 | 0xa2 | `FUN_40835d98` | GpsCalibrationMode | vt: own methods assert GpsCalibrationMode.cpp; base G |
| 163 | 0xa3 | `FUN_4052e490` | PixelMappingMode | Setup line 21 "Pixel Mapping" opens it (static, not walked in QEMU); vt: own methods assert PixelMappingMode.cpp; base G |
| 164 | 0xa4 | `FUN_4082b0e4` | Dust Removal sub-screen (confirmed) | Setup line 22 "Dust Removal" opens it (static, not walked in QEMU); code after CopyrightInfoSetMode; base G |
| 165 | 0xa5 | `FUN_405310d8` | SensorCleaningMode | Setup line 23 "Sensor Cleaning" opens it (static, not walked in QEMU); vt: own methods assert SensorCleaningMode.cpp; base G |
| 166 | 0xa6 | `FUN_4082cf58` | FormatMode | Setup line 20 "Format" opens it (static, not walked in QEMU); vt: own methods assert FormatMode.cpp; base G |
| 167 | 0xa7 | `FUN_4082de38` | Firmware Info/Options sub-screen (confirmed) | Setup line 26 "Firmware Info/Options" opens it (static, not walked in QEMU); code after FormatMode; base G |
| 168 | 0xa8 | `FUN_40832f78` | update progress screen (inferred: firmware/lens update) | strings "Ver:%01d.%02d", "NOW LOADING", "UPDATING", "COMPLETE", "ERROR"; code after WirelessAccessCardErrorMode; string "UPDATING"; code after WirelessAccessCardErrorMode; base G |
| 169 | 0xa9 | `FUN_40834224` | Certification Marks sub-screen (confirmed) | Setup line 25 "Certification Marks" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 170 | 0xaa | `FUN_4081d230` | FolderNameMode | Setup line 16 "Folder Name" opens it, confirmed in QEMU (menu-map); vt: own methods assert FolderNameMode.cpp; base G |
| 171 | 0xab | `FUN_408226c4` | File Name sub-screen (confirmed) | Setup line 17 "File Name" opens it, confirmed in QEMU (menu-map); code after FolderCreateMode; base G |
| 172 | 0xac | `FUN_4082be74` | Select Battery sub-screen (confirmed) | Setup line 24 "Select Battery" opens it, confirmed in QEMU (menu-map); no strings; base G |
| 173 | 0xad | `FUN_408233f0` | File No. sub-screen (confirmed) | Setup line 18 "File No." opens it, confirmed in QEMU (menu-map); code after FolderCreateMode; base G |
| 174 | 0xae | `FUN_40823e50` | FileNumberResetMode (inferred) | own method references the string "FileNumberResetMode"; base G |
| 175 | 0xaf | `FUN_4081e0a0` | FileNameUserSetMode | vt: own methods assert FileNameUserSetMode.cpp; base G |
| 176 | 0xb0 | `FUN_408303b8` | Wi-Fi sub-screen (confirmed) | Setup line 9 "Wi-Fi" opens it, confirmed in QEMU (menu-map); code after ResetMode; base G |
| 177 | 0xb1 | `FUN_408313a0` | WirelessAccessInfoMode | vt: own methods assert WirelessAccessInfoMode.cpp; base G |
| 178 | 0xb2 | `FUN_40831d1c` | WirelessAccessInfoP2Mode | vt: own methods assert WirelessAccessInfoP2Mode.cpp; base G |
| 179 | 0xb3 | `FUN_40832414` | Wi-Fi: Reset Settings (inferred) | range text "Reset Settings"; calls ResetWlanSetting; opened by 176 (`FUN_40831250`); calls CaptureAssociatedDataHelper::ResetWlanSetting; code after WirelessAccessInfoP2Mode; base G |
| 180 | 0xb4 | `FUN_40832bdc` | WirelessAccessCardErrorMode | vt: own methods assert WirelessAccessCardErrorMode.cpp; base G |
| 181 | 0xb5 | `FUN_408372d0` | External Input Devices sub-screen (confirmed) | Setup line 13 "External Input Devices" opens it, confirmed in QEMU (menu-map); code after GpsCalibrationMode; base G |
| 182 | 0xb6 | `FUN_408458a8` | AfTestMode | vt: own methods assert AfTestMode.cpp; opened from Mode 91 (`0x5b`) line 1 (`AF TEST`); MENU returns to Mode 91; emu: verified; base G |
| 183 | 0xb7 | `FUN_40844518` | CapSysTestMode | vt: own methods assert CapSysTestMode.cpp; opened from Mode 91 (`0x5b`) line 0 (`CAPTURE SYSTEM TEST`, writes `DebugInfoOfferer` items 0..4 via `FUN_407293f4`); MENU returns to Mode 91; emu: verified; base G |
| 184 | 0xb8 | `FUN_408453d0` | DebugModeDisableMode (inferred) | opened from Mode 91 (`0x5b`) line 3 (`DEBUG MODE DISABLE`); OK calls `CaptureAssociatedDataHelper::EnableDebugMode(0)` clearing all 6 `CAMERA_MODE` flags; MENU returns to Mode 91; emu: verified; base G |
| 185 | 0xb9 | `FUN_408467ac` | BvLightSourceAdjustMode (inferred) | opened from Mode 91 (`0x5b`) line 2 (`BV LIGHT SOURCE ADJUST`); shows `BVAD F4/F3/F5/D4/H4` AF-sensor lines; MENU returns to Mode 91; emu: verified; base G |
| 186 | 0xba | `FUN_408385a8` | CustomSubMenuMode | vt: own methods assert CustomSubMenuMode.cpp; base G |
| 187 | 0xbb | `FUN_40839d34` | AfFineTuningMode | vt: own methods assert AfFineTuningMode.cpp; base G |
| 188 | 0xbc | `FUN_4083ccb4` | AfFineTuningResetMode | vt: own methods assert AfFineTuningResetMode.cpp; base G |
| 189 | 0xbd | `FUN_4083d45c` | CustomResetMode | vt: own methods assert CustomResetMode.cpp; base G |
| 190 | 0xbe | `FUN_408719b0` | PlaybackSingleMode | vt: own methods assert PlaybackSingleMode.cpp; base PS |
| 191 | 0xbf | `FUN_4087502c` | PlaybackZoomMode | vt: own methods assert PlaybackZoomMode.cpp; base PS |
| 192 | 0xc0 | `FUN_4085e4a4` | PlaybackDetailMode | vt: own methods assert PlaybackDetailMode.cpp; base PS |
| 193 | 0xc1 | `FUN_4086d8a0` | playback single-image variant, unnamed (inferred) | base PS (with 190..192); calls GuiHistogram (histogram display?); base PS |
| 194 | 0xc2 | `FUN_40846ff4` | unnamed (P) | code after AfTestMode; base P |
| 195 | 0xc3 | `FUN_40867e14` | unnamed (P) | no strings; base P |
| 196 | 0xc4 | `FUN_4084a054` | unnamed (P) | no strings; base P |
| 197 | 0xc5 | `FUN_40857e34` | unnamed (P) | no strings; base P |
| 198 | 0xc6 | `FUN_40866158` | unnamed (P) | no strings; base P |
| 199 | 0xc7 | `FUN_40847774` | unnamed (P) | no strings; base P |
| 200 | 0xc8 | `FUN_4086bdac` | unnamed (P) | no strings; base P |
| 201 | 0xc9 | `FUN_40864fc0` | unnamed (P) | code after PlaybackDetailMode; base P |
| 202 | 0xca | `FUN_4086f8d8` | PlaybackShootingDateMode | vt: own methods assert PlaybackShootingDateMode.cpp; base P |
| 203 | 0xcb | `FUN_4085a394` | MultipleSelectMode | vt: own methods assert MultipleSelectMode.cpp; base P |
| 204 | 0xcc | `FUN_408695f0` | PlaybackMovieMode | vt: own methods assert PlaybackMovieMode.cpp; base P |
| 205 | 0xcd | `FUN_408a69c4` | SaveMovieFrameMode | vt: own methods assert SaveMovieFrameMode.cpp; base P |
| 206 | 0xce | `FUN_406098cc` | EditMovieMode | vt: own methods assert EditMovieMode.cpp; base P |
| 207 | 0xcf | `FUN_408a7674` | SaveEditMovieMode | vt: own methods assert SaveEditMovieMode.cpp; base P |
| 208 | 0xd0 | `FUN_408674c0` | unnamed (P) | no strings; base P |
| 209 | 0xd1 | `FUN_40874a44` | unnamed (P) | no strings; base P |
| 210 | 0xd2 | `FUN_40856274` | FolderSelectMode | vt: own methods assert FolderSelectMode.cpp; base P |
| 211 | 0xd3 | `FUN_4089c8f0` | unnamed (PR) | code after RawDevelopmentManualWbSetMode; base PR |
| 212 | 0xd4 | `FUN_408a90f4` | unnamed (P) | code after SaveEditMovieMode; base P |
| 213 | 0xd5 | `FUN_408ab168` | unnamed (P) | no strings; base P |
| 214 | 0xd6 | `FUN_40849b78` | unnamed (P) | no strings; base P |
| 215 | 0xd7 | `FUN_40849040` | unnamed (P) | no strings; base P |
| 216 | 0xd8 | `FUN_40876dbc` | unnamed (P) | code after PlaybackZoomMode; base P |
| 217 | 0xd9 | `FUN_4084b4c4` | DigitalFilterMode | vt: own methods assert DigitalFilterMode.cpp; base P |
| 218 | 0xda | `FUN_4061cc90` | DigitalFilterParameterMode (inferred) | range: DigitalFilterParameterMode:: methods follow the ctor (ctor far from other playback modes); base P |
| 219 | 0xdb | `FUN_4084cca8` | DigitalFilterSaveDialogMode | vt: own methods assert DigitalFilterSaveDialogMode.cpp; base P |
| 220 | 0xdc | `FUN_408a56dc` | unnamed (P) | code after RawDevelopmentWhiteBalanceSetMode; base P |
| 221 | 0xdd | `FUN_408a5e28` | ResizeSaveDialogMode | vt: own methods assert ResizeSaveDialogMode.cpp; base P |
| 222 | 0xde | `FUN_408ab5a4` | TrimmingMode | vt: own method asserts TrimmingMode.h; base P |
| 223 | 0xdf | `FUN_408ad028` | TrimmingSaveDialogMode | vt: own methods assert TrimmingSaveDialogMode.cpp; base P |
| 224 | 0xe0 | `FUN_4089d904` | RawDevelopmentParameterSetMode | vt: own methods assert RawDevelopmentParameterSetMode.cpp; base PR |
| 225 | 0xe1 | `FUN_4087e100` | RawDevelopmentCustomImageSetMode | vt: own methods assert RawDevelopmentCustomImageSetMode.cpp; base PR |
| 226 | 0xe2 | `FUN_408589cc` | unnamed (P) | no strings; base P |
| 227 | 0xe3 | `FUN_408a2ba4` | RawDevelopmentWhiteBalanceSetMode | vt: own methods assert RawDevelopmentWhiteBalanceSetMode.cpp; base PR |
| 228 | 0xe4 | `FUN_408901f0` | unnamed (PR) | no strings; base PR |
| 229 | 0xe5 | `FUN_4089a0fc` | RawDevelopmentExecuteMode | vt: own methods assert RawDevelopmentExecuteMode.cpp; base PR |
| 230 | 0xe6 | `FUN_408a139c` | RawDevelopmentWbFineTuneMode | vt: own methods assert RawDevelopmentWbFineTuneMode.cpp; base PR |
| 231 | 0xe7 | `FUN_408775a8` | RawDevelopmentCustomImageParameterSetMode | vt: own methods assert RawDevelopmentCustomImageParameterSetMode.cpp; base PR |
| 232 | 0xe8 | `FUN_40881108` | RawDevelopmentDigitalFilterParameterSetMode | vt: own methods assert RawDevelopmentDigitalFilterParameterSetMode.cpp; base PR |
| 233 | 0xe9 | `FUN_4089b710` | RawDevelopmentManualWbSetMode | vt: own methods assert RawDevelopmentManualWbSetMode.cpp; base PR |
| 234 | 0xea | `FUN_40890e2c` | RawDevelopmentRecordFormatSetMode | vt: own methods assert RawDevelopmentRecordFormatSetMode.cpp; base PR |
| 235 | 0xeb | `FUN_408914f0` | RawDevelopmentRecordSizeSetMode | vt: own methods assert RawDevelopmentRecordSizeSetMode.cpp; base PR |
| 236 | 0xec | `FUN_40892500` | RawDevelopmentImageQualitySetMode | vt: own methods assert RawDevelopmentImageQualitySetMode.cpp; base PR |
| 237 | 0xed | `FUN_40891e04` | RawDevelopmentAspectRatioSetMode | vt: own methods assert RawDevelopmentAspectRatioSetMode.cpp; base PR |
| 238 | 0xee | `FUN_40892bf0` | RawDevelopmentColorSpaceSetMode | vt: own methods assert RawDevelopmentColorSpaceSetMode.cpp; base PR |
| 239 | 0xef | `FUN_40895798` | RawDevelopmentSensitivitySetMode | vt: own methods assert RawDevelopmentSensitivitySetMode.cpp; base PR |
| 240 | 0xf0 | `FUN_40899200` | RawDevelopmentClarityEnhancementSetMode | vt: own methods assert RawDevelopmentClarityEnhancementSetMode.cpp; base PR |
| 241 | 0xf1 | `FUN_4089996c` | RawDevelopmentSkinTextureImprovementSetMode | vt: own methods assert RawDevelopmentSkinTextureImprovementSetMode.cpp; base PR |
| 242 | 0xf2 | `FUN_40896e04` | RawDevelopmentHdrSetMode | vt: own methods assert RawDevelopmentHdrSetMode.cpp; base PR |
| 243 | 0xf3 | `FUN_40897bd0` | RawDevelopmentRrsSetMode | vt: own methods assert RawDevelopmentRrsSetMode.cpp; base PR |
| 244 | 0xf4 | `FUN_40898a64` | RawDevelopmentMultiShotCompositeSetMode | vt: own methods assert RawDevelopmentMultiShotCompositeSetMode.cpp; base PR |
| 245 | 0xf5 | `FUN_40895ebc` | RawDevelopmentShadowCorrectionSetMode | vt: own methods assert RawDevelopmentShadowCorrectionSetMode.cpp; base PR |
| 246 | 0xf6 | `FUN_40896664` | RawDevelopmentHighIsoNrSetMode | vt: own methods assert RawDevelopmentHighIsoNrSetMode.cpp; base PR |
| 247 | 0xf7 | `FUN_408932a0` | RawDevelopmentDistortionCorrectionSetMode | vt: own methods assert RawDevelopmentDistortionCorrectionSetMode.cpp; base PR |
| 248 | 0xf8 | `FUN_408939dc` | RawDevelopmentShadingCorrectionSetMode | vt: own methods assert RawDevelopmentShadingCorrectionSetMode.cpp; base PR |
| 249 | 0xf9 | `FUN_40894184` | RawDevelopmentChromaticCorrectionSetMode | vt: own methods assert RawDevelopmentChromaticCorrectionSetMode.cpp; base PR |
| 250 | 0xfa | `FUN_408948c0` | RawDevelopmentDiffractionCorrectionSetMode | vt: own methods assert RawDevelopmentDiffractionCorrectionSetMode.cpp; base PR |
| 251 | 0xfb | `FUN_40894ffc` | RawDevelopmentFringeCorrectionSetMode | vt: own methods assert RawDevelopmentFringeCorrectionSetMode.cpp; base PR |
| 252 | 0xfc | `FUN_40859790` | MoireReductionSaveDialogMode | vt: own methods assert MoireReductionSaveDialogMode.cpp; base P |
| 253 | 0xfd | `FUN_4084de0c` | unnamed (P) | code after DigitalFilterSaveDialogMode; base P |
| 254 | 0xfe | `FUN_4084e89c` | DigitalFilterHistoryMode | vt: own methods assert DigitalFilterHistoryMode.cpp; base P |
| 255 | 0xff | `FUN_4085582c` | unnamed (P) | code after DigitalFilterHistoryMode; base P |
| 256 | 0x100 | `FUN_408a89d4` | unnamed (P) | code after SaveEditMovieMode; base P |
| 257 | 0x101 | `FUN_406f9e40` | PlaybackModeBase, bare (inferred) | CreateMode calls the PlaybackModeBase ctor 406f9e40 inline and sets vtable 0x40e1f0f8 itself; base G |
| 258 | 0x102 | `FUN_40792fe0` | CardErrorMessageMode | vt: own methods assert CardErrorMessageMode.cpp; base S |
| 259 | 0x103 | `FUN_405b3204` | startup mode, unnamed (inferred) | first mode at boot ("New Mode Id 259"); same base as StatusDisplayMode; CreateMode also stores it at +0x391c; base D |

## Groups

- **Shooting screens** (base S/D): 1 `StatusDisplayMode`, 2 `ShootingGuideMode`, 3 `LiveViewMode`, 4 `ImageViewMode` (instant review), 7 `WaitProcessMode`, 9 `ElectronicLevelDisplayMode`, 10 `IntervalShootingMode`, 14 `WLanLiveViewMode`, 259 startup.
- **Shooting setting popups** (S): 16 `DriveSetMode`, 18 `StrobeSetMode`, 19..21 white balance, 22 `IsoSetMode`, 23/24 custom image, 25/26 digital filter, 27 `ScenePalletMode`.
- **Control panels** (S, G, CP): 28 `StillControlPanelMode`, 29 `MovieControlPanelMode`, 30 `ResetControlPanelMode`; item popups 32..73 (named: 33 `ShootingHdrPanelMode`, 38 `TextureEmphasisPanelMode`, 41 `ResolutionPanelMode`, 63 `RealResolutionPanelMode`, 67 `GridLvPanelMode`, 73 `IsoAutoPanelMode`).
- **MENU pages** (M): 74..78 still capture, 79/80 movie, 81 playback, 82..86 setup (by the `SetMenuLineInfo*` call each page uses), 87..90 custom (inferred, own line table), **91 hidden Debug/Test tab (Tab 4 in `0x40a5f940`, visible only when `DEBUG_MODE` is enabled)**.
- **Menu-line dialogs** (G): 92..131: AF settings (93 `PhaseDetectionAfSettingMode`, 95 `ContrastAfSettingMode`), 99 `LensCorrectionMode`, 105 `AstroTracerSettingMode`, 110..117 button and e-dial customisation, 120 `FocalLengthMode`, 121..125 USER mode save, 126 `IsoAutoSettingMode`, 129 `DisplaySetMode`, 130 `MovieContrastAfSettingMode`; 132..140 movie button/e-dial customisation.
- **Setup** (G): 148..151 language, date/time, world time; 157 `FolderCreateMode`, 158/159 copyright, 160 `ResetMode`, 162 `GpsCalibrationMode`, 163 `PixelMappingMode`, 165 `SensorCleaningMode`, 166 `FormatMode`, 170..175 folder/file names and file-number reset, 177..180 wireless (`WirelessAccessInfoMode`, `WirelessAccessInfoP2Mode`, `WirelessAccessCardErrorMode`), 186..189 custom sub-menu, AF fine tuning, custom reset.
- **Service / test** (G/S): **182 `AfTestMode`, 183 `CapSysTestMode`, 184 `DebugModeDisableMode`, 185 `BvLightSourceAdjustMode`** are the 4 items of hidden MENU Tab 4 (Mode 91 `0x5b`, unlocked when `CAMERA_MODE` `DEBUG_MODE` is enabled; verified in the level-2 emulator). **15 `AeSensorAfePhaseAdjustMode`** is an orphaned factory screen with no UI/command caller in fw 1.31.
- **Playback** (P, PS): 141 `ProtectAllMode`, 142 `DeleteAllMode`, 143 `SlideShowSettingMode`, 190 `PlaybackSingleMode`, 191 `PlaybackZoomMode`, 192 `PlaybackDetailMode`, 202 `PlaybackShootingDateMode`, 203 `MultipleSelectMode`, 204 `PlaybackMovieMode`, 210 `FolderSelectMode`.
- **Editing** (P): 205..207 movie frame save and movie editing, 217..219 digital filter, 221 `ResizeSaveDialogMode`, 222/223 trimming, 252 `MoireReductionSaveDialogMode`, 254 `DigitalFilterHistoryMode`.
- **RAW development** (PR): 224 `RawDevelopmentParameterSetMode`, 225..251 one `RawDevelopment*SetMode` per parameter, 229 `RawDevelopmentExecuteMode`.
- **Warnings** (S): 5 `FileOperationMode`, 6 `OperationWarningMode` ("No image"), 258 `CardErrorMessageMode`.

## Cross-check with the ids seen in the emulator

| id | seen as | table |
|---|---|---|
| 259 | startup | startup mode, unnamed, base D (same base as the status screen) |
| 1 | status screen | `StatusDisplayMode` |
| 74 | MENU | `MenuModeBase` subclass, still-capture page 1 |
| 28 | INFO, control panel | `StillControlPanelMode` |
| 6 | "No image" | `OperationWarningMode` |
| 120 | focal-length prompt | `FocalLengthMode` |
| 4 | instant review | `ImageViewMode` |
| 2 / 3 | "LiveViewMode" | **2 is `ShootingGuideMode`**, 3 is `LiveViewMode`. Re-checked: `soc run --cores 2 --ms 7000 --keys "wait 1500; +live"` logs `New Mode Id 2` at 1551.4 ms (ctor `FUN_40748ed8` in the trace, a progress bar and `TranceGuideTime`) and `New Mode Id 3` at 4757.8 ms. `tests/test_soc_liveview.py` and the handoff call mode 2 `LiveViewMode`; that label is wrong. |
| 190 | single-image playback | `PlaybackSingleMode` |

## Open questions

- Mode-74 class name: no string names it. The 18 menu pages are small `MenuModeBase` subclasses with 5 own methods each and no asserts; a page number per id is inferred from the `SetMenuLineInfo*` variant and the order. Check which ids MENU + left/right tab moves enter.
- 25 classes are unnamed (13, 17, 127, playback and RAW-development helpers). Popups 31..73 and dialogs 92..189 are named from the control-panel and menu-line tables (see "How the names were found"); the deeper sub-dialogs (range text) and the LV/OVF split are inferred and could be checked by opening them in QEMU.
- Bases S, D, PS, PR, CP have no name string.
- Service modes 182..185 are solved (hidden MENU Tab 4 = Mode 91 `0x5b`, unlocked by `DEBUG_MODE` `0x5aa5a55a` in `CAMERA_MODE`, verified in L2 emulator); mode 15 (`AeSensorAfePhaseAdjustMode`) has no caller in fw 1.31.
- Missing ids 59, 60, 113, 119, 128, 144: removed or other-model modes (NoCreateMode).
