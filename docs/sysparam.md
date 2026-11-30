# C:\SYSPARAM.TXT reader (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C: `unpacked/decomp/DebugInfoOfferer/LoadDebugInformation_407271e8.c`.

## Facts

- The string `C:\SYSPARAM.TXT` is at 0x40727380. Only one function uses it.
- Reader: `DebugInfoOfferer::LoadDebugInformation` at 0x407271e8 (source file name `DebugInfoOfferer.cpp`, assert line 0x28b).
- It logs "[DEBUG INFO OFFERER] Get SysParam File Info / Open SysParam File : length = %d / Read SysParam File / ... Read OK" (0x40727390-0x40727424).
- Its only caller is `FUN_40728c40` (0x40728c40). That wrapper returns at once if the "loaded" flag at param+4 is set. Otherwise it calls `FUN_4071c3d8` (0x4071c3d8), waits via `FUN_4074036c(100)`, then calls the reader. If the reader returns non-zero it sets the flag.
- `FUN_40728c40` is called from `FUN_40633c2c` (0x40633c2c), a capture setup routine. It calls `FUN_40725b30`, then `FUN_40728c40`, then `CaptureProcessService::SetupCaptureSystem`. `FUN_40633c2c` is called from `FUN_4049ec1c`, `FUN_404ce41c` and `CAP_stilltest` (0x409ecad4).
- So it is read when the capture system is set up (still or live view), once per flag reset. It is not a menu action. No direct menu call was found.
- The file is read through the file service object (`GetFileService()`, vtable slots +0x14 open with mode arg 1, +0x1c read, +0x18 close; `FUN_40703408` gets file info). At most 0x400 (1024) bytes are read into a heap buffer, which is freed afterwards.

### Text format (parser at 0x407271e8..0x40728bfc)

- Parsing stops at the first `#` or at Ctrl-Z (0x1a) or at the end of the buffer.
- `[KEY]` gives the key name. Up to 128 chars.
- After `]`, values follow separated by `,`. Spaces, CR and LF are skipped. Each value is up to 128 chars.
- `@` ends the entry. Then the key is compared (`FUN_40748604`, string compare) against a fixed list and the values are turned into integers by `FUN_4072fce0` (0x4072fce0, base 10, via `FUN_4030b754`).
- Probable example (guess from the code, no sample file seen): `[STOREBAYER]1@`, `[DA_PARAM]1,10,20@`.

### Keys and what they fill

- The reader fills fields of a debug-parameter object passed in as `param_1`. Typically the first value is an enable flag (byte or bool), the next values are numbers (2 or 4 bytes).
- Keys in this function (strings 0x40727934-0x407280e4): STOREBAYER, STOREGEN, STORECPU, STOREIQWD, FORCE_DARK_SUBTRACT, DISABLE_DARK_SUBTRACT, DISABLE_DPC_SHORT/LONG/BLACK/SERIAL, FORCE_DPC_LEVEL, DISABLE_ALL_NR, DISABLEDPC, DO_DA_CALIB, DAC_SIZE_LIMIT, DA_PARAM, DAC_PARAM, DAC_DUMP, DA_TONE_FLAT, DA_DIS_DAC_CORRECT, DAC_STORE_IMG, ENABLE_PHASE_CTL_GUI, STORE_CAF, STORE_ZAF, STORE_LVAE, DISABLE_SLICE_BULB, LV_MODE, LV_DEBUG_SW, ENABLE_ROLLING_STILL, ENABLE_RELEASE_LAP_TIME_DISPLAY, STORE_TEMP_AD, DISABLE_V_SHADING_CORR, DISABLE_SUBSTRACT_OB, ENABLE_DUMMY_RELEASE, ENABLE_DARK_FRAME_TV_RATIO, ENABLE_STORE_DFS_FRAME, SET_ADDTIONAL_OFFSET, DISABLE_ACT_OB_CORRECT, KILL_LV_AE, LV_INVALID_OFFSET_V, CIS_* and SET_CIS_* / SET_STILL_* sensor settings, CAPTURE_ALL_PIXEL, DIS_ISO_ADJ_GAIN, DIS_RGB_ADJ_GAIN, LIVEVIEW_TEMPERATURE_FREE, DISABLE_SR_TRIGGER, DISABLE_SHUTTER_OPEN, DISABLE_OB_CORRECT_PRO, SELECT_CIS_BIT, DISABLE_PPU_NR/SDPC/DDPC/PDSP/NR_PARAM, TESE0-2.
- Unknown keys go to `FUN_40725b78` (0x40725b78), a second table with more keys (LV_INTEG_TIME, LV_FIXED_GAIN, DEBUG_MOVIE, STILL_ASPECT, SET_STILL_EE_PULSE, MIRROR_DOWN_START_DELAY, READ_OUT_START_DELAY, ...). Strings listed in `unpacked/decomp/strings.tsv`.
- `SELECT_CIS_BIT` is logged as `m_blEnableSelectCisBit:%d` (0x40728c84).
- The exact field offsets are in the decompile; they were not mapped to names.

## Guess

- These are factory / developer debug switches for image capture and live view (dark subtract, defect pixel correction, sensor timing, storing raw frames). "STORE*" keys probably make the camera save debug images or data. Not verified.

## Safety: does this path write to NAND or stored camera settings?

Answer: no evidence of it, but not proven. Short: probably no.

- Evidence for "no": the reader only opens (mode arg 1), reads, and closes the file. No write call and no settings-store call occurs in `LoadDebugInformation`. Parsed values go only into the object passed as `param_1` (RAM). The file lives on drive `C:`, which is not proven to be the SD card or NAND (not checked; the task statement says SD).
- Unknown: whether mode arg 1 means read-only, whether the debug object is later copied to saved settings, and what the STORE* flags make other code write (they may cause other code to write images to the card). The sub-function `FUN_40725b78` was only skimmed; it also appears to only store values into the same object.

## FW_SETTING_SYNC and svc+0x18 staleness (static analysis)

- `FUN_4072fe70` (FW_SETTING_SYNC) is `memcpy(svc+0x18, *(svc+0x10), 0x58c8)`: master store (`*(svc+0x10)`) into the working cache at svc+0x18. It is unlocked. `FUN_4072ff20` compares the two (`FUN_4030b7cc`, 0x58c8 bytes); `FUN_406c5704` syncs only if they differ.
- Callers: about 77 firmware functions, always as "refresh, then read" at the start of a handler (for example `FUN_403563f8`, `FUN_4036bb60`, `FUN_4040fae0`, `FUN_404e46b0`), plus `FUN_40732240` after it writes the svc+0xc store. It is not called on a timer, and not on menu close. The menu change path does not call it.
- Writer `FW_SETTING_SET` (`FUN_407305ec`, 104 callers, the generic menu setter) writes svc+0x18 first (`FUN_4070918c`, or `FUN_40708ad4` for ids >= 0x1ae), then `*(svc+0x10)`, in the same call. The getter `FUN_40731f34` reads svc+0x18 only.
- So a change made through the setter is visible in svc+0x18 immediately (no lag). A reader of svc+0x18 or `FW_SETTING_GET` can be stale only if some other path changes `*(svc+0x10)` or the svc+0xc store without touching svc+0x18. Not seen in the menu path, but not exhaustively excluded: `FUN_409bba40` and `FUN_409bc210` write `FUN_4070918c` on an object they allocate themselves, which is a different store.
- fxhold get-on-press / set-on-release: no stale value is expected from menu changes. A stale restore would need a non-setter write between press and release. The risk of the sync itself (a 22.7 KB memcpy racing the GUI) is worse than the staleness, so keep skipping it in agent, fxhold and Studio.
- Studio `/api/setting` (get/set): same reasoning, get reads svc+0x18, set goes through the dual-writing setter.
- Correction (2026-11-28 review): `UserDataServiceFactory::BuildPackage` (0x40349cf8) creates **6** `UserDataService` instances (0x58ec B each) at factory+4..+0x18, each with its own svc+0x18 cache; the master `*(svc+0x10)` is shared [G: from the review, not re-traced]. The menu (`CameraConfigController`) uses factory+4, the same instance as agent/fxhold/Studio, so menu changes are not stale there. A setter call on another instance (+8 LiveView/BackEnd, +0xc..+0x18) updates its own cache and the master, not factory+4's cache. Reading the byte from `*(svc+0x10)` avoids that without the 22.7 KB sync (open task in `docs/handoff.md`).
- Residual check, only if a stale value is ever seen: in QEMU, change a setting via the menu, then compare `svc+0x18+off` with `*(svc+0x10)+off` immediately and after menu close. A difference means a path writes only the master.

## Exposure compensation: setting 0x2d (2026-11-28)

- [F] Setting **0x2d** (user setting, per user-mode block) is the exposure compensation as an **Xv code: 64 = 0 EV, 8 per EV, lower = brighter** (+). Steps follow setting **0x173** (Custom 1 "EV Steps": 1 = 1/3 EV, 0 = 1/2 EV). 1/3 steps: code = 64 - round(n x 8 / 3) for n thirds (64, 61, 59, 56 = +1.0; 72 = -1.0); 1/2 steps: 64 - 4n. The camera's ±5 EV is 24..104. The display table at 0x40d9ff2c (`FUN_40735a20`, 2 x 129 shorts in tenths, row 0 = 1/2, row 1 = 1/3) maps codes 0..128 to +8.0..-8.0; codes 0x81..0xbf read as 0x80, 0xc0..0xff as 0.
- [F] A writer: `FUN_40713d44` (from `DriveSetMode::SetSettingData` and `GuiModeTool::ReturnBackDriveSetting`) takes the tenths of the chosen step from the table at ctx+0x27a, converts them (`FUN_40735f9c`), writes 0x2d with the setter (`FUN_4070a2e4`) and sends the value to the CC through `FUN_406d31f4` (`CCameraUiService::UpdateModeInfo(ui, 3, code << 24, 0)`). Readers: `CameraInstructionService::BuildUserData` (byte 4 of the user data it sends), the status screen `StatusDisplayMode::RefreshXv` (via `FUN_40713cfc`, which takes the current value from the CC's information block, item 5, not from 0x2d).
- [F, QEMU emu-link, P and Av] EV button (`hold xvavset`) + rear dial: `dial rd 1` 64 -> 61, `rd 2` -> 56, `rd -6` -> 72; the AE information service byte 0x13 (the `ev` of `/api/exposure`) follows, the status-screen scale too. The front dial does nothing with the EV button in P. Exif ExposureCompensation of the shots matches (-2.0 / 0 / +2.0 for codes 80 / 64 / 48, Studio HDR job).
- [F, QEMU 2026-11-30, firmware run unmodified, keys from QEMU and from the agent] The EV button + **rear** dial sets 0x2d in P, Sv, Tv, Av and TAv alike (Studio's `ev_to` dial is right in every mode); the front dial with the EV button changes nothing in these modes. But an EV press that changes nothing (EV button + front dial, or the EV button alone) leaves the camera in an EV-adjust state: the rear dial **alone** then sets 0x2d (Tv: 64 -> 67 -> 69 on two plain `rd -1` 3 s apart), and the **next** EV press ends that state and drops its rear-dial clicks (0x2d unchanged); the press after that works again. The switch block (0x41300020 byte 3 bit 3) shows the release at once, so this is the DC firmware's own state, not the emulator. After the EV button alone the state ended within 3..6 s; after EV + front dial it outlasted 9 s. Not checked on the KP.
- [F, QEMU] **Writing 0x2d with the setter (`setting set`, `/api/setting`) does not change the exposure**: the read-back right after the write is the new value, but the next read (< 250 ms) is the old one again, and the AE byte and the status screen never move. The GUI writes 0x2d back from the CC's value. So Studio's HDR job changes the compensation the camera's own way (EV button + rear dial) and uses 0x2d only to read it back.

## Camera Control settings (2026-11-28, QEMU)

Found by dumping all 0x2F8 settings before and after each change in the camera's own popups, control panel and menu (QEMU emu-link, `setting get`), then writing each one with the setter (`/api/setting`, journaled) and checking the status screen, `/api/exposure` and the Exif of a JPEG shot. Studio's Camera Control card (`studio/server/src/camctl.rs`) writes only the ids marked "setter" in this table.

| Control | Setting | Encoding | Setter write | Path in Studio |
|---|---|---|---|---|
| ISO AUTO | 0x69 | 1 AUTO, 0 manual (P, Tv, Av, AUTO; `exposure::iso_auto`) | sticks; status screen and AE follow at once; Exif ISO follows | setter |
| ISO | 0x6a | Sv code: 32 = ISO 100, 8 per EV (`exposure::SV`), 136 = 819200; the dial steps by 0x174 (0 = 1 EV, 1 = the EV step of 0x173) | sticks; status screen, AE and Exif ISO 400/800/1600/200 follow at once | setter |
| White balance | 0x32 | `exposure::white_balance`: 0 AWB, 17 Multi-AWB, 1 Daylight, 2 Shade, 3 Cloudy, 4/5/6/15 Fl D/N/W/L, 7 Tungsten, 16 CTE, 9..11 Manual 1..3, 12..14 Color temperature K1..K3 | sticks; status screen icon follows. Exif WhiteBalance stays "Auto" in QEMU for every WB, also when set in the camera's WB popup (emulator gap), so the capture side is not checked | setter |
| Kelvin (K1) | 0x55 | index into the table at 0x40da01a2 (89 u16, 2500..10000 K, 100 K and mired steps merged): 34 = 5000 K, 36 = 5200 K, 84 = 9600 K. K2 at 0x58, K3 at 0x5b; the next two bytes of each are the A-B / G-M shift (7 = 0) | sticks; the WB fine-tune screen shows the new value | setter (100 K values only, with WB 12) |
| EV compensation | 0x2d | Xv code, see "Exposure compensation" above | reverted by the GUI within 250 ms | EV button + rear dial (`Ctl::ev_to`), read back from 0x2d; refused in M and B |
| File format | 0xd2 | 0 JPEG, 1 RAW, 2 RAW+JPEG | sticks; status screen and `/api/exposure` follow | setter |
| RAW type | 0xd7 | 0 PEF, 1 DNG | sticks | setter |
| AE metering | 0xda | 0 Multi, 1 Center, 2 Spot (Still 1 menu) | sticks, but the CC keeps its own copy: shots keep the old metering until the push (below); after the push Exif MeteringMode follows (Spot, Center) | setter + push |
| AF mode (viewfinder) | 0xa0 | 1 AF.S, 2 AF.C, 3 AF.A (control panel) | as metering: Exif FocusMode follows after the push (AF-S, AF-C) | setter + push |
| Hold AF Status | 0xa9 | 0 Off, 1 Low (default), 2 Medium, 3 High; user-data byte 0x75 = CC CoreCom 0x181 | as metering: reaches the CC only with the push; QEMU: AF.C hold 0 / 400 / 1200 ms for 0 / 1 / 3 (`docs/af-loop-model.md` 9) | none |
| Drive | 0x0 | 0 Single, 1/2/3 Cont H/M/L, 4 Timer 12 s, 5 Timer 2 s, 21 Timer + Cont, 9 Bracketing, 12 Mirror up, 14 Multi-exposure, 19 Interval. 0x13a follows 0x0 on every popup change; 0x1 keeps the last Cont speed (1..3), 0x2 the last timer (4, 5, 21) | as metering: the status screen, `/api/exposure` drive and Exif DriveMode follow only after the push; without it the drive popup still opens on the CC's drive | setter for 0x0, 0x13a and 0x1 or 0x2 + push (Single, Cont H/M/L, Timer 12 s/2 s only) |
| LV exposure simulation | none | fw 1.31 has no such setting: no GUI text for it, and the Live View menu (Still 5) has only Grid, Electronic Level, Histogram, Highlight Alert, Flicker Reduction | n/a | shown disabled |

- **Push**: `FUN_40711308` = `FW_SETTING_SYNC` + `CameraInstructionService::InitializeUserData` (sends the whole user data, `BuildUserData`, to the CC). Callers include the drive popup (`GuiModeTool::ReturnBackDriveSetting` -> `FUN_40714c68`) and `GuiSwitchState::Set`. Seen in QEMU: opening and closing the control panel (INFO on the status screen, GUI 1 -> 28 -> 1) pushes; re-confirming the same drive in the drive popup did not. Studio does INFO, INFO with a GUI-mode check after each (the first key after a while is sometimes only a wake-up and is lost), only on the status screen, then checks the CC's drive in `/api/exposure`.
- Writing 0x0 without the push leaves the settings and the CC apart (the status screen and drive popup show the CC's drive). Studio never leaves it that way: write and push are one request.
- `/api/exposure` `drive` (ModeInformationService) follows the CC. Its `af_mode` and `metering` came from ModeInformation bytes 2 and 4 and did not match the Exif of the same shots (AF.C showed as AF.A, Spot as Center: the bytes look like the setting values read through a table shifted by one); since 2026-11-29 `exposure.rs` decodes settings 0xa0 and 0xda instead (Exif-checked, and Studio pushes every change). Its `format` (SettingDataService peek) lagged a setter write by one change.
- RAW and RAW+ shots never finish in QEMU (no file, the GUI stops taking keys), also when RAW is set in the camera's own control panel: an emulator gap. Format writes are checked by read-back and the status screen only; JPEG shots after a RAW -> JPEG write work.
- Lost shots in QEMU: in about 35 Studio shots across five QEMU boots, three gave no file and left the GUI on the status screen not taking keys (QEMU restart needed): once after a 0x0 setter write without the push, twice right after format round trips (PEF+JPEG -> JPEG -> DNG -> JPEG + drive change). The same write sequences on fresh boots, and a shot after 4 min idle, worked; cause open (the known emulator lost-shot gap in `docs/kp-shots.md`, or the format writes).
- Not tried on the KP.
