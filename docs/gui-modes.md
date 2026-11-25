# GUI modes: the CreateMode table (fw 1.31, DC)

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
- `opened by control-panel item k`: `FUN_4079eea8` (a `StillControlPanelMode` vtable method) maps control-panel item index k to the popup mode id. The item names behind k were not decoded.

All 125 `*Mode.cpp` assert names in the binary that belong to GUI modes are used; about 100 classes have no assert, log or name string at all (header-only or assert-free code), so they stay `unnamed`, with the base and a neighbour hint.

Count: 253 classes; 123 named with confidence, 26 named or described as (inferred), 104 unnamed.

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
| 22 | 0x16 | `FUN_40766534` | IsoSetMode | vt: own methods assert IsoSetMode.cpp; opened by control-panel item 7; base S |
| 23 | 0x17 | `FUN_40768d28` | CustomImageMode | vt: own methods assert CustomImageMode.cpp; opened by control-panel item 1; base S |
| 24 | 0x18 | `FUN_4076d2f8` | CustomImageParameterMode | vt: own methods assert CustomImageParameterMode.cpp; base S |
| 25 | 0x19 | `FUN_40774b88` | ShootingDigitalFilterMode | vt: own methods assert ShootingDigitalFilterMode.cpp; base S |
| 26 | 0x1a | `FUN_40777164` | ShootingDigitalFilterParameterMode | vt: own methods assert ShootingDigitalFilterParameterMode.cpp; base S |
| 27 | 0x1b | `FUN_40781b34` | ScenePalletMode | vt: own methods assert ScenePalletMode.cpp; base S |
| 28 | 0x1c | `FUN_4079fe90` | StillControlPanelMode | vt: own methods assert StillControlPanelMode.cpp; emu: INFO; base S |
| 29 | 0x1d | `FUN_407a76e0` | MovieControlPanelMode | vt: own method asserts MovieControlPanelMode.cpp; base S |
| 30 | 0x1e | `FUN_407b46b0` | ResetControlPanelMode | vt: own methods assert ResetControlPanelMode.cpp; base G |
| 31 | 0x1f | `FUN_407bce5c` | unnamed (G) | no strings; base G |
| 32 | 0x20 | `FUN_407b07ec` | unnamed (CP) | opened by control-panel item 3; no strings; base CP |
| 33 | 0x21 | `FUN_407b1eec` | ShootingHdrPanelMode | vt: own methods assert ShootingHdrPanelMode.cpp; opened by control-panel item 21; base CP |
| 34 | 0x22 | `FUN_407a7c10` | unnamed (CP) | opened by control-panel item 28; no strings; base CP |
| 35 | 0x23 | `FUN_4079404c` | control-panel popup, unnamed (inferred) | ctor sits inside StillControlPanelMode.cpp code; opened by control-panel item 30; base CP |
| 36 | 0x24 | `FUN_407a8584` | unnamed (CP) | opened by control-panel item 14; no strings; base CP |
| 37 | 0x25 | `FUN_407aefe8` | unnamed (CP) | opened by control-panel item 15; code after ResolutionPanelMode; base CP |
| 38 | 0x26 | `FUN_407a9310` | TextureEmphasisPanelMode | vt: own methods assert TextureEmphasisPanelMode.cpp; opened by control-panel item 18; base CP |
| 39 | 0x27 | `FUN_407ab2f0` | unnamed (CP) | opened by control-panel item 25; no strings; base CP |
| 40 | 0x28 | `FUN_407ac218` | unnamed (CP) | opened by control-panel item 11; no strings; base CP |
| 41 | 0x29 | `FUN_407ae68c` | ResolutionPanelMode | vt: own methods assert ResolutionPanelMode.cpp; opened by control-panel item 12; base CP |
| 42 | 0x2a | `FUN_407acb70` | unnamed (CP) | opened by control-panel item 13; no strings; base CP |
| 43 | 0x2b | `FUN_407ab828` | unnamed (CP) | opened by control-panel item 24; no strings; base CP |
| 44 | 0x2c | `FUN_407b92fc` | unnamed (CP) | opened by control-panel item 35; no strings; base CP |
| 45 | 0x2d | `FUN_407b9fec` | unnamed (CP) | opened by control-panel item 36; no strings; base CP |
| 46 | 0x2e | `FUN_407b9a84` | unnamed (CP) | opened by control-panel item 38; no strings; base CP |
| 47 | 0x2f | `FUN_407aa58c` | unnamed (CP) | strings "%dx%d", "1234x5678"; code after TextureEmphasisPanelMode; base CP |
| 48 | 0x30 | `FUN_407a9834` | unnamed (CP) | code after TextureEmphasisPanelMode; base CP |
| 49 | 0x31 | `FUN_407af7c8` | unnamed (CP) | opened by control-panel item 3; code after ResolutionPanelMode; base CP |
| 50 | 0x32 | `FUN_407b15fc` | unnamed (CP) | opened by control-panel item 17; no strings; base CP |
| 51 | 0x33 | `FUN_407ae150` | unnamed (CP) | opened by control-panel item 16; no strings; base CP |
| 52 | 0x34 | `FUN_407aab4c` | unnamed (CP) | opened by control-panel item 29; no strings; base CP |
| 53 | 0x35 | `FUN_407a8ee0` | unnamed (CP) | opened by control-panel item 31; no strings; base CP |
| 54 | 0x36 | `FUN_407ad190` | unnamed (CP) | opened by control-panel item 6; no strings; base CP |
| 55 | 0x37 | `FUN_407ad838` | unnamed (CP) | opened by control-panel item 2; no strings; base CP |
| 56 | 0x38 | `FUN_407add3c` | unnamed (CP) | opened by control-panel item 2; no strings; base CP |
| 57 | 0x39 | `FUN_407a77e8` | unnamed (CP) | opened by control-panel item 5; no strings; base CP |
| 58 | 0x3a | `FUN_407a8040` | unnamed (CP) | opened by control-panel item 4; no strings; base CP |
| 59 | 0x3b | - | (no case) | NoCreateMode assert |
| 60 | 0x3c | - | (no case) | NoCreateMode assert |
| 61 | 0x3d | `FUN_407bbd14` | unnamed (CP) | opened by control-panel item 9; code after IsoAutoPanelMode; base CP |
| 62 | 0x3e | `FUN_407b4fa8` | unnamed (CP) | opened by control-panel item 19; code after ResetControlPanelMode; base CP |
| 63 | 0x3f | `FUN_407b5524` | RealResolutionPanelMode | vt: own methods assert RealResolutionPanelMode.cpp; opened by control-panel item 22; base CP |
| 64 | 0x40 | `FUN_407b6714` | unnamed (CP) | opened by control-panel item 23; code after RealResolutionPanelMode; base CP |
| 65 | 0x41 | `FUN_407b6b44` | unnamed (CP) | opened by control-panel item 26; code after RealResolutionPanelMode; base CP |
| 66 | 0x42 | `FUN_407bc60c` | unnamed (CP) | opened by control-panel item 27; code after IsoAutoPanelMode; base CP |
| 67 | 0x43 | `FUN_407b6f64` | GridLvPanelMode | vt: own methods assert GridLvPanelMode.cpp; opened by control-panel item 33; base CP |
| 68 | 0x44 | `FUN_407b8628` | unnamed (CP) | opened by control-panel item 34; code after GridLvPanelMode; base CP |
| 69 | 0x45 | `FUN_407b8a58` | unnamed (CP) | opened by control-panel item 34; code after GridLvPanelMode; base CP |
| 70 | 0x46 | `FUN_407b8e90` | unnamed (CP) | opened by control-panel item 37; code after GridLvPanelMode; base CP |
| 71 | 0x47 | `FUN_407b36b8` | unnamed (CP) | code after ShootingHdrPanelMode; base CP |
| 72 | 0x48 | `FUN_407bca3c` | unnamed (CP) | opened by control-panel item 10; no strings; base CP |
| 73 | 0x49 | `FUN_407ba4bc` | IsoAutoPanelMode | vt: own methods assert IsoAutoPanelMode.cpp; opened by control-panel item 8; base CP |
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
| 92 | 0x5c | `FUN_407c3a74` | unnamed (G) | no strings; base G |
| 93 | 0x5d | `FUN_407c61ec` | PhaseDetectionAfSettingMode | vt: own methods assert PhaseDetectionAfSettingMode.cpp; base G |
| 94 | 0x5e | `FUN_407c7e98` | unnamed (G) | no strings; base G |
| 95 | 0x5f | `FUN_407c95a8` | ContrastAfSettingMode | vt: own methods assert ContrastAfSettingMode.cpp; base G |
| 96 | 0x60 | `FUN_407cb36c` | unnamed (G) | no strings; base G |
| 97 | 0x61 | `FUN_407fbcc0` | unnamed (G) | no strings; base G |
| 98 | 0x62 | `FUN_407cca6c` | unnamed (G) | no strings; base G |
| 99 | 0x63 | `FUN_407ce200` | LensCorrectionMode | vt: own methods assert LensCorrectionMode.cpp; base G |
| 100 | 0x64 | `FUN_407fcde4` | unnamed (G) | no strings; base G |
| 101 | 0x65 | `FUN_407cff4c` | unnamed (G) | code after LensCorrectionMode; base G |
| 102 | 0x66 | `FUN_407d1058` | unnamed (G) | no strings; base G |
| 103 | 0x67 | `FUN_407d24ec` | unnamed (G) | no strings; base G |
| 104 | 0x68 | `FUN_407fd948` | unnamed (G) | no strings; base G |
| 105 | 0x69 | `FUN_407d4a4c` | AstroTracerSettingMode | vt: own methods assert AstroTracerSettingMode.cpp; base G |
| 106 | 0x6a | `FUN_407d59b8` | unnamed (G) | code after AstroTracerSettingMode; base G |
| 107 | 0x6b | `FUN_407d6b44` | unnamed (G) | no strings; base G |
| 108 | 0x6c | `FUN_407d872c` | unnamed (G) | no strings; base G |
| 109 | 0x6d | `FUN_407dc8a0` | unnamed (G) | code after FocalLengthMode; base G |
| 110 | 0x6e | `FUN_407e0158` | StillButtonCustomizeMode | vt: own methods assert StillButtonCustomizeMode.cpp; base G |
| 111 | 0x6f | `FUN_407e1d98` | StillButtonCustomizeFxMode | vt: own methods assert StillButtonCustomizeFxMode.cpp; base G |
| 112 | 0x70 | `FUN_407e5bfc` | unnamed (G) | code after StillButtonCustomizeFxMode; base G |
| 113 | 0x71 | - | (no case) | NoCreateMode assert |
| 114 | 0x72 | `FUN_407e673c` | StillEDialCustomizeSelectMode | vt: own methods assert StillEDialCustomizeSelectMode.cpp; base G |
| 115 | 0x73 | `FUN_407e9440` | StillEDialCustomizeSettingMode | vt: own methods assert StillEDialCustomizeSettingMode.cpp; base G |
| 116 | 0x74 | `FUN_407edd44` | unnamed (G) | code after StillEDialCustomizeSettingMode; base G |
| 117 | 0x75 | `FUN_407eed38` | unnamed (G) | no strings; base G |
| 118 | 0x76 | `FUN_407de460` | unnamed (G) | no strings; base G |
| 119 | 0x77 | - | (no case) | NoCreateMode assert |
| 120 | 0x78 | `FUN_407da39c` | FocalLengthMode | vt: own methods assert FocalLengthMode.cpp; opened by control-panel item 32; base G |
| 121 | 0x79 | `FUN_407f0558` | UserMode | vt: own methods assert UserMode.cpp; base G |
| 122 | 0x7a | `FUN_407f11c4` | UserSelectMode | vt: own methods assert UserSelectMode.cpp; base G |
| 123 | 0x7b | `FUN_407f233c` | unnamed (G) | code after UserSelectMode; base G |
| 124 | 0x7c | `FUN_407f2b90` | UserSetConfirmMode | vt: own methods assert UserSetConfirmMode.cpp; base G |
| 125 | 0x7d | `FUN_407f7278` | unnamed (G) | code after UserSetConfirmMode; base G |
| 126 | 0x7e | `FUN_407f8cd8` | IsoAutoSettingMode | vt: own methods assert IsoAutoSettingMode.cpp; base G |
| 127 | 0x7f | `FUN_407d98f0` | unnamed (G) | no strings; base G |
| 128 | 0x80 | - | (no case) | NoCreateMode assert |
| 129 | 0x81 | `FUN_407f79e0` | DisplaySetMode | vt: own methods assert DisplaySetMode.cpp; base G |
| 130 | 0x82 | `FUN_407fed30` | MovieContrastAfSettingMode | vt: own methods assert MovieContrastAfSettingMode.cpp; base G |
| 131 | 0x83 | `FUN_40800804` | unnamed (G) | code after MovieContrastAfSettingMode; base G |
| 132 | 0x84 | `FUN_40801ce0` | unnamed (G) | no strings; base G |
| 133 | 0x85 | `FUN_40803168` | unnamed (G) | no strings; base G |
| 134 | 0x86 | `FUN_40805418` | unnamed (G) | no strings; base G |
| 135 | 0x87 | `FUN_40804254` | unnamed (G) | no strings; base G |
| 136 | 0x88 | `FUN_40807b40` | MovieButtonCustomizeMode | vt: own methods assert MovieButtonCustomizeMode.cpp; base G |
| 137 | 0x89 | `FUN_40807000` | unnamed (G) | no strings; base G |
| 138 | 0x8a | `FUN_408096c4` | MovieEDialCustomizeSelectMode | vt: own methods assert MovieEDialCustomizeSelectMode.cpp; base G |
| 139 | 0x8b | `FUN_4080c3c8` | MovieEDialCustomizeSettingMode | vt: own methods assert MovieEDialCustomizeSettingMode.cpp; base G |
| 140 | 0x8c | `FUN_408086d0` | unnamed (G) | code after MovieButtonCustomizeMode; base G |
| 141 | 0x8d | `FUN_4083dc78` | ProtectAllMode | vt: own methods assert ProtectAllMode.cpp; base P |
| 142 | 0x8e | `FUN_4083e7c4` | DeleteAllMode | vt: own methods assert DeleteAllMode.cpp; base P |
| 143 | 0x8f | `FUN_4083f658` | SlideShowSettingMode | vt: own methods assert SlideShowSettingMode.cpp; base P |
| 144 | 0x90 | - | (no case) | NoCreateMode assert |
| 145 | 0x91 | `FUN_408423b0` | unnamed (G) | code after SlideShowSettingMode; base G |
| 146 | 0x92 | `FUN_40843354` | unnamed (G) | no strings; base G |
| 147 | 0x93 | `FUN_4082e47c` | unnamed (G) | code after FormatMode; base G |
| 148 | 0x94 | `FUN_40810040` | LanguageSetMode | vt: own methods assert LanguageSetMode.cpp; base G |
| 149 | 0x95 | `FUN_40812ba0` | DateTimeSetMode | vt: own methods assert DateTimeSetMode.cpp; base G |
| 150 | 0x96 | `FUN_40816640` | WorldTimeSetMode | vt: own methods assert WorldTimeSetMode.cpp; base G |
| 151 | 0x97 | `FUN_40817be8` | WorldTimeLocalSetMode | vt: own methods assert WorldTimeLocalSetMode.cpp; base G |
| 152 | 0x98 | `FUN_408192a0` | unnamed (G) | code after WorldTimeLocalSetMode; base G |
| 153 | 0x99 | `FUN_4081abc0` | unnamed (G) | no strings; base G |
| 154 | 0x9a | `FUN_4083450c` | unnamed (G) | no strings; base G |
| 155 | 0x9b | `FUN_4081bc28` | unnamed (G) | no strings; base G |
| 156 | 0x9c | `FUN_4052f588` | DustAlertMode | vt: own methods assert DustAlertMode.cpp; base G |
| 157 | 0x9d | `FUN_40821e78` | FolderCreateMode | vt: own methods assert FolderCreateMode.cpp; base G |
| 158 | 0x9e | `FUN_4082468c` | CopyrightInfoMode | vt: own methods assert CopyrightInfoMode.cpp; base G |
| 159 | 0x9f | `FUN_408255fc` | CopyrightInfoSetMode | vt: own methods assert CopyrightInfoSetMode.cpp; base G |
| 160 | 0xa0 | `FUN_4082f6f4` | ResetMode | vt: own methods assert ResetMode.cpp; base G |
| 161 | 0xa1 | `FUN_4083517c` | unnamed (G) | no strings; base G |
| 162 | 0xa2 | `FUN_40835d98` | GpsCalibrationMode | vt: own methods assert GpsCalibrationMode.cpp; base G |
| 163 | 0xa3 | `FUN_4052e490` | PixelMappingMode | vt: own methods assert PixelMappingMode.cpp; base G |
| 164 | 0xa4 | `FUN_4082b0e4` | unnamed (G) | code after CopyrightInfoSetMode; base G |
| 165 | 0xa5 | `FUN_405310d8` | SensorCleaningMode | vt: own methods assert SensorCleaningMode.cpp; base G |
| 166 | 0xa6 | `FUN_4082cf58` | FormatMode | vt: own methods assert FormatMode.cpp; base G |
| 167 | 0xa7 | `FUN_4082de38` | unnamed (G) | code after FormatMode; base G |
| 168 | 0xa8 | `FUN_40832f78` | unnamed (G) | string "UPDATING"; code after WirelessAccessCardErrorMode; base G |
| 169 | 0xa9 | `FUN_40834224` | unnamed (G) | no strings; base G |
| 170 | 0xaa | `FUN_4081d230` | FolderNameMode | vt: own methods assert FolderNameMode.cpp; base G |
| 171 | 0xab | `FUN_408226c4` | unnamed (G) | code after FolderCreateMode; base G |
| 172 | 0xac | `FUN_4082be74` | unnamed (G) | no strings; base G |
| 173 | 0xad | `FUN_408233f0` | unnamed (G) | code after FolderCreateMode; base G |
| 174 | 0xae | `FUN_40823e50` | FileNumberResetMode (inferred) | own method references the string "FileNumberResetMode"; base G |
| 175 | 0xaf | `FUN_4081e0a0` | FileNameUserSetMode | vt: own methods assert FileNameUserSetMode.cpp; base G |
| 176 | 0xb0 | `FUN_408303b8` | unnamed (G) | code after ResetMode; base G |
| 177 | 0xb1 | `FUN_408313a0` | WirelessAccessInfoMode | vt: own methods assert WirelessAccessInfoMode.cpp; base G |
| 178 | 0xb2 | `FUN_40831d1c` | WirelessAccessInfoP2Mode | vt: own methods assert WirelessAccessInfoP2Mode.cpp; base G |
| 179 | 0xb3 | `FUN_40832414` | unnamed (G) | calls CaptureAssociatedDataHelper::ResetWlanSetting; code after WirelessAccessInfoP2Mode; base G |
| 180 | 0xb4 | `FUN_40832bdc` | WirelessAccessCardErrorMode | vt: own methods assert WirelessAccessCardErrorMode.cpp; base G |
| 181 | 0xb5 | `FUN_408372d0` | unnamed (G) | code after GpsCalibrationMode; base G |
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
- About 100 classes are unnamed. Next sources: decode the control-panel item enum (`UserData::GetStillControlPanelItem`) to name popups 32..73, and the menu line tables to name dialogs 92..189.
- Bases S, D, PS, PR, CP have no name string.
- Service modes 182..185 are solved (hidden MENU Tab 4 = Mode 91 `0x5b`, unlocked by `DEBUG_MODE` `0x5aa5a55a` in `CAMERA_MODE`, verified in L2 emulator); mode 15 (`AeSensorAfePhaseAdjustMode`) has no caller in fw 1.31.
- Missing ids 59, 60, 113, 119, 128, 144: removed or other-model modes (NoCreateMode).
