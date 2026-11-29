# Scenarios: what code runs (fw 1.31, level-2 emulator)

> **Historical (retired 2026-11-30, decision #38).** The Python level-2 emulator (`emu/soc`, `kpemu.py soc run`/`soc view`)
> is gone; QEMU (`docs/qemu-plan.md`) does its job. The traces below stay valid as firmware knowledge; `--trace` and `tools/trace_diff.py` went with the emulator. The `emu/soc/...` files named here and in `qemu/` comments
> are in git: `git show 43767fb:emu/soc/<path>`. What QEMU, Studio and the tests still use moved to `emu/kp/`
> (`keys.py`, `frame.py`, `viewer.py`, `fatimage.py`, `nand.py`).

Times in this file (and the `wait 1000` key scripts) were measured before the real-wait change of the timer32 device: the boot is now longer (mode 1 at 1271 ms, keys work from about 1500 ms), so use `wait 1500` and add about 450 ms to the times after the boot. Re-measured: `--keys "wait 1500; menu"` gives `New Mode Id 74` at 1559 ms and the menu frame at 1806 ms; `--keys "wait 1500; info"` gives `New Mode Id 28` at 1559 ms.

Function-entry traces of `soc run --cores 2`, made to find the code behind a screen or a key. Paths are under `unpacked/decomp/`; `first` is the guest ms of the first entry, `hits` the entries in the 2 s run.

## Tracing

```sh
.venv/bin/python -I tools/kpemu.py soc run --cores 2 --ms 2000 --quiet --keys "wait 1000; menu" \
    --trace unpacked/traces/menu.tsv [--trace-window 1000:1500]
.venv/bin/python -I tools/trace_diff.py unpacked/traces/plain.tsv unpacked/traces/menu.tsv [--named]
```

- `--trace OUT.tsv`: every function from `index.tsv` (51k) that each core entered: `core addr name file first_ms hits`, sorted by core and first entry. One block hook per core over all code (`emu/soc/trace.py`); without the flag nothing is installed.
- `--trace-window A:B` also writes `OUT.seq.txt`: entries in that time window in order, `ms core depth name (addr)`. Only the first 20 entries of each function per core are kept (polling loops make 6 M entries per guest second). `depth` comes from the stack pointer and is only a hint: task switches and interrupts move it.
- `trace_diff.py A B`: functions in B that are not in A (by core and address), sorted by first entry. Compare runs of the same length that differ only in the keys.
- Cost: 2 s guest with 2 cores, run alone: 5.3 s without tracing, 18.6 s with `--trace`, 20.0 s with a 500 ms window (about 3.5x). The final screen is the same with and without tracing.
- Limits: a function entered by falling through from the code before it is not counted; it is not the start of a translation block. Timestamps are accurate to one scheduler quantum (0.2 ms). Hit counts of busy helpers vary by a few between runs when the stubs change.

## Boot to the status screen

By 2 s the DC (core 0) has entered 7,071 known functions (1,308 named) and the CC (core 1) 2,349 (210 named). Almost all of them run in the first 0.72 s; after the first frame the DC enters only about 85 new functions.

| ms (DC) | Phase | Key functions (DC unless marked) |
|---|---|---|
| 0–60 | reset, MMU, scatterload, kernel: 456 functions, all unnamed | `main` 59.8 `_global/main_40313a3c.c` |
| 60–65 | `System is started`, `BasicFactory`: tasks, shell, interrupt/timer/DMA/NAND drivers | `RootFactory::SystemBuildPackage_2` `RootFactory/SystemBuildPackage_2_40a4f8a8.c`; `RootFactory::BasicDriverBuildPackage_2` `RootFactory/BasicDriverBuildPackage_2_40a4f7f4.c` |
| 65–251 | file system: NAND B, E mounted at 79 ms; adjust data, makernote/DNG writers built; A: mounted at 250 ms (`FileSystem is started`) | `RootFactory::FileServiceBuildPackage` `RootFactory/FileServiceBuildPackage_40a4f68c.c`; `FileSystemService::MountVolume` `FileSystemService/MountVolume_407038b0.c` |
| 251–315 | services: 2,294 functions, the largest phase (display DMA, LCD, AE sensor, power, switches, WLAN, UI); `Service is initialized`, `RootFactory is started` | `RootFactory::ServiceBuildPackage_2` `RootFactory/ServiceBuildPackage_2_40a4f110.c`; `RootFactory::ServiceInitialize_2` `RootFactory/ServiceInitialize_2_40a4fc24.c`; `PowerManagementService::Initialize` `PowerManagementService/Initialize_4054ed50.c`; `ScreenLcdController::ChangeDisplaySettingOsd` `ScreenLcdController/ChangeDisplaySettingOsd_406c35d8.c`; `GuiApplicationFactory::BuildPackage` `GuiApplicationFactory/BuildPackage_404cd20c.c`; `RootFactory::ApplicationInitialize_2` `RootFactory/ApplicationInitialize_2_40a4f98c.c` |
| 315–384 | USB/PTP/mass-storage factories, information services, SD card; `StartupMode : Normal` | `SwitchService::BuildSwitchInfo` (first at 370) `SwitchService/BuildSwitchInfo_403753fc.c` |
| 384–461 | application switch to the GUI app; CC: AF sensor (31 `AfOperationAccessor` getters) | `ApplicationSwitcher::ChangeApplication` 454.8 `ApplicationSwitcher/ChangeApplication_404de6d4.c`; `GuiApplication::SetupVendorMode` `GuiApplication/SetupVendorMode_4049f950.c`; CC `MainApplication::StatusLcdDisplay` `MainApplication/StatusLcdDisplay_40024574.c` |
| 461–492 | mode 259 (startup), `UiService::Start` | `GuiApplication::UpdateNextModeLastStage` `GuiApplication/UpdateNextModeLastStage_4049d06c.c`; `GuiModeManager::CreateMode` `GuiModeManager/CreateMode_406eb600.c`; `UiService::Start` `UiService/Start_406f1b58.c` |
| 492–723 | mode 1 (status screen) builds its GUI tree; first frame at 723 | `UiService::Operate` `UiService/Operate_406f3948.c`; `StatusDisplayMode::Refresh*` (`RefreshIso`, `RefreshXv`, `RefreshFxButtonGuide` in `StatusDisplayMode/`); `GuiRootCanvas::NotifyDrawRoot` `GuiRootCanvas/NotifyDrawRoot_4093aec4.c` → `GuiRootCanvas::FixedDrawInfoRoot` `GuiRootCanvas/FixedDrawInfoRoot_4093acd4.c` → `GuiComponent::CalcFixDrawInfo` `GuiComponent/CalcFixDrawInfo_406b7210.c` |

`GuiModeManager::CreateMode` is one switch over the mode id that allocates the mode object; its cases are the map from mode id to class constructor.

## Key path (every key)

The CC scans the keys and sends the switch block; on the DC:
`SwitchService::BuildSwitchInfo` (`KeyEmu::fn_4037505c` calls it) → `GuiSwitchState::*` (Fx1–3, smart dial, long push) → `UiService::DoSwitch_2` `UiService/DoSwitch_2_406f37d0.c` → `UiService::DoSwitch` `UiService/DoSwitch_406f3584.c` → `UiSwitchTranslator::Translate` `UiSwitchTranslator/Translate_409763dc.c` (3.9 KB: maps the switch to a mode action) → `GuiApplication::UpdateNextModeLastStage` → `Log("New Mode Id %d")` → `GuiModeManager::CreateMode` → the old mode is torn down (`GuiCanvas::StopAnimation`, `GuiComponent::InActive`, `GuiRootCanvas::ClearGuiComponent`, `GuiCanvas::Reset`) and the new one built. From the press at 1000 ms to `New Mode Id` takes 59 ms: the CC's 42 ms scan plus the debounce. The diff does not show this path, because the initial switch states already run it at 873 ms in the plain run; `OUT.seq.txt` does.

## MENU on the status screen: mode 74

`--keys "wait 1000; menu"` vs plain: 268 new functions, 47 named. Mode 74 is created by `FUN_407bd08c` (`_unnamed/40700000/FUN_407bd08c.c`), which calls `FUN_408f8054` (next to `MenuModeBase::StartModePre`, so most likely the `MenuModeBase` constructor) and sets its own vtable: an unnamed `MenuModeBase` subclass for the still-capture menu. The menu opens with the focus on tab 1, not on a line.

| first | Function | File |
|---|---|---|
| 1059.0 | `UiSwitchTranslator::Translate` → mode 74 | `UiSwitchTranslator/Translate_409763dc.c` |
| 1059.2 | `FUN_407bd08c` mode 74 constructor | `_unnamed/40700000/FUN_407bd08c.c` |
| 1059.2 | `GuiCanvas::StopAnimation`, `GuiComponent::InActive`, `GuiCanvas::Reset` (status screen torn down) | `GuiCanvas/StopAnimation_40972138.c` |
| 1060.4 | `JpegDecoder::LoadEncodedJpegData`, `JpegCodecService::Decode` (background `A:\Jpeg\Menu.jpg`, 104 KB) | `JpegCodecService/Decode_4050904c.c` |
| 1072.2 | `FUN_407bd0b4` (mode 74 method, 1.1 KB) | `_unnamed/40700000/FUN_407bd0b4.c` |
| 1072.6 | `MenuModeBase::StartModePre` | `MenuModeBase/StartModePre_408f8144.c` |
| 1072.6 | `MenuModeBase::SetMenuLineInfoCapture` (7 lines) | `MenuModeBase/SetMenuLineInfoCapture_408f9f90.c` |
| 1073.0 | `CaptureMenuLineParts::SetMenuLineInfo` | `CaptureMenuLineParts/SetMenuLineInfo_408b3a94.c` |
| 1074.2 | `CaptureMenuPopupLineParts::CreatePartsComponent` | `CaptureMenuPopupLineParts/CreatePartsComponent_408b42d4.c` |
| 1081.8 | `MenuPopupPartsBase::SetMenuLineNumber`, `DoStart`, `SearchNextItem` | `MenuPopupPartsBase/` |
| 1101.8 | `MenuModeBase::SearchNextCanvas` | `MenuModeBase/SearchNextCanvas_408fa59c.c` |
| 1102.0 | `GuiCanvas::AddActiveMoveStartAnimation*`, `EnableBigSize` (open animation) | `GuiCanvas/` |
| 1108.8 | `MenuModeBase::OnModeBaseFocus` | `MenuModeBase/OnModeBaseFocus_408f9248.c` |
| 1108.8 | `MenuButtonGuideParts::RefreshMenuGuide`, `OkButtonGuideParts::RefreshOkGuide` (bottom bar) | `MenuButtonGuideParts/`, `OkButtonGuideParts/` |
| 1109.4 | `GuiPopupCanvas::FixedDrawInfo` (132 hits: layout) | `GuiPopupCanvas/FixedDrawInfo_4093bc44.c` |
| 1112.4 | fonts `A:\RT\RT_Latin.bin`, `A:\LE\LE_Latin.bin` loaded | |
| 1144.4 | `GuiCanvas::EnableDraw` | `GuiCanvas/EnableDraw_409733bc.c` |

The menu frame appears at 1306 ms.

## DOWN inside the menu

`--keys "wait 1000; menu; wait 300; down"` vs the MENU run: 17 new functions, 7 named. The press at 1500 ms moves the focus from tab 1 to the first line (Custom Image); the line highlight is in the frame at 1673 ms.

| first | Function | File |
|---|---|---|
| 1556.4 | `GuiComponent::GetNextActiveGuiComponent` | `GuiComponent/GetNextActiveGuiComponent_406b5728.c` |
| 1556.4 | `FUN_408f97a4`, `FUN_408fa4a0` (MenuModeBase area: focus move) | `_unnamed/40800000/FUN_408f97a4.c`, `FUN_408fa4a0.c` |
| 1556.4 | `FUN_408b3d90` (CaptureMenuLineParts area) | `_unnamed/40800000/FUN_408b3d90.c` |
| 1558.2 | `MenuPartsBase::IsVisibleRightCursor`, `GetRightCursorPositionX`, `IsVisibleLeftCursor` (the ▷ on the line) | `MenuPartsBase/IsVisibleRightCursor_408fc860.c` |
| 1558.6 | `GuiCanvas::IsStartingAnimation` | `GuiCanvas/IsStartingAnimation_4097219c.c` |
| 1756.4 | `UiService::ClearFilterButton` (key released) | `UiService/ClearFilterButton_406f24f0.c` |

Most of the navigation code was already used when the menu opened; the diff shows only the focus change.

## INFO on the status screen: mode 28, control panel

`--keys "wait 1000; info"`: `New Mode Id 28` at 1059 ms, 225 new functions, 37 named. The screen is the 4×5 control panel (Custom Image, Bright, ...). Constructor `FUN_4079fe90` (`_unnamed/40700000/FUN_4079fe90.c`), next to `StillControlPanelMode`.

| first | Function | File |
|---|---|---|
| 1071.2 | `GuiComponent::AddNextGuiComponent` (158 hits: building the grid) | `GuiComponent/` |
| 1076.4 | `GreenButtonGuideParts::RefreshGreenGuide`, `MenuButtonGuideParts::RefreshMenuGuide`, `OkButtonGuideParts::RefreshOkGuide` | `GreenButtonGuideParts/` |
| 1077.0 | `StillControlPanelMode::GetItemValue` | `StillControlPanelMode/GetItemValue_40796b6c.c` |
| 1077.2 | `CaptureAssociatedDataHelper::GetCustomImagePanel`, `GetIsoLevelStep` | `CaptureAssociatedDataHelper/` |
| 1077.4 | `UserData::GetStillControlPanelItem` (51 hits: the item list from user settings) | `UserData/GetStillControlPanelItem_407094b8.c` |
| 1077.4 | `StillControlPanelMode::CheckIsoValue` | `StillControlPanelMode/` |
| 1092.8 | `StillControlPanelMode::RefreshTitle`, `GetEnableComponent`, `RefreshTime` | `StillControlPanelMode/RefreshTitle_40794b48.c` |
| 1102.0 | `GuiPopupCanvas::FixedDrawInfo` | `GuiPopupCanvas/FixedDrawInfo_4093bc44.c` |
| 1810.4 | `StillControlPanelMode::RefreshFocalLength`, `TransFocalLength` | `StillControlPanelMode/` |

## Playback key (`disp`) on the status screen: mode 6, "No image"

`--keys "wait 1000; disp"`: 240 new functions, 35 named. The playback service is built, finds no image on the empty SD card and the GUI switches to mode 6, `OperationWarningMode` (constructor `FUN_40787bb0`), which draws "No image". No playback mode is entered; that needs a JPEG in `--sdcard DIR/DCIM/...`.

| first | Function | File |
|---|---|---|
| 1059.0 | `GuiMediaUiState::IsMediaStateEnablePlaybackSd1`, `GetDirectMediaState` | `GuiMediaUiState/IsMediaStateEnablePlaybackSd1_405b03c4.c` |
| 1059.6 | `PlaybackServiceFactory::BuildPackage` (playback services are created on the first press, not at boot) | `PlaybackServiceFactory/BuildPackage_40939790.c` |
| 1059.8 | `PlaybackService::Create`, `PlaybackMovService::Create`, `PlaybackAviService::Create`, `PlaybackAviEditService::Create`, `PlaybackMovieFrameService::Create` | `PlaybackService/` etc. |
| 1060.4 | `PlaybackServiceUtil::MediaSlot2TargetVolume` | `PlaybackServiceUtil/` |
| 1060.4 | `CameraContentsControlService::SearchContents` (finds nothing) | `CameraContentsControlService/SearchContents_4044bc14.c` |
| 1060.6 | `FUN_40787bb0` mode 6 constructor | `_unnamed/40700000/FUN_40787bb0.c` |
| 1061.2 | `OperationWarningMode::UpdateProperty` | `OperationWarningMode/` |
| 1063.0 | `OperationWarningMode::SetStartState`, `RefreshButtonGuide` | `OperationWarningMode/SetStartState_407883c4.c` |

## Playback key (`disp`) with a captured JPEG: mode 190

With an M6-captured `C:\DCIM\100_0101\IMGP0001.JPG` in `--sdcard DIR` and `--keys "wait 1000; disp"`, `CameraContentsControlService::SearchContents` finds the file and the GUI enters **mode 190** (single-image playback):

| Stage | Key functions | Notes |
|---|---|---|
| Open & parse | `StillProcess::DecodeJpegImage` (`0x409b9700`) → `FUN_409b742c` → `JpegCodecService::AnalyzeMarker` (`0x40508e30`) | Reads the 4:2:2 APP7 preview (`720x480`) first; `GET_SAMPLING` (`0x403952a0`) returns `1` (4:2:2, MCU 16×8) vs `2` (4:2:0, MCU 16×16) |
| Decode & clear | `JpegCodecService::DecodeProcess` (`0x405091c0`), `FrameOperationPipeService::FillRectIip` (`0x403b1b00`, stubbed in `dma.py`) | Clears the `736x480` 4:2:0 display buffer to `(Y=0, Cb=128, Cr=128)` via IIP |
| Preview display | `SingleImageService::CreateRotatedImage` (`0x40997f60`), `ResolutionConvertService::ConvertYCbCrResolution` (`0x403bcd04`) | Converts `720x480` 4:2:2 → 4:2:0 into the display layer (`frame 3`) with OSD (`100-0001`, `JPEG 1/180 F2.8 ISO 100`) |
| Full-res refine | `StillProcess::DecodeJpegImage` + `ConvertYCbCrResolution` | Decodes the `6016x4000` 4:2:2 main image and downscales in 5 passes (`6016x4000 → 4672x3104 → 2400x1600 → 1248x832 → 864x576 → 720x480` 4:2:0, `frame 4`) |

## Notes

- Mode ids seen: 259 startup, 1 status screen, 74 still-capture menu, 28 control panel, 6 operation warning. `GuiModeManager::CreateMode` has about 260 cases.
- `assert` (`_global/assert_40742290.c`) is a function that tests its condition, not a macro: 340,000 calls in 2 s on the DC, 13 % of the DC's 2.5 million function entries.
- The CC's busiest functions are `FUN_400b42a0` and `FUN_400e28c8` (about 0.9 million entries each in 2 s): a getter that copies bytes from a table indexed by id (ids up to 0x66), called once per flag by `AfOperationAccessor::IsBackup*` through `FUN_400b3560`.
- Redrawing is costly: `GuiComponent::CalcFixDrawInfo` runs 20,700 times in the plain 2 s run, for a screen that hardly changes.
- The DC already runs `UiService::DoSwitch` 14 times at 873 ms without any key: those are the CC's first switch scans.
