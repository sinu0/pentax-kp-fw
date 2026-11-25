# Mode set file `C:\%08ld.%03ld` (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C is in `unpacked/decomp/`. Files without a path are in `_unnamed/40500000/`.

## Facts: name and reader

- Format string `C:\%08ld.%03ld` is at 0x405547c0. Two functions use it: `ModeSetOperation::AnalyzeModeSetFile` (0x405545fc) and `FUN_4055491c` (0x4055491c).
- Both build the name with `sprintf(buf, fmt, FUN_4073aeac(), FUN_4073aea0())`. So the 8-digit part is `*0x412fff14` and the 3-digit part is `*0x412fff10`. The getters are at 0x4073aeac and 0x4073aea0; they read the words through literal pointers at 0x4073b084 and 0x4073b080. (`FUN_4073ae98` and `FUN_4073ae9c` are empty.)
- No setting, date or serial number is used by the code. The numbers are two fixed words in a RAM block at 0x412fff10..0x412fff24 (more getters at 0x4073b088-0x4073b09c point into it). Correction (main session, 2026-11-25): the block is inside main.bin (it ends at 0x412fffe8). `*0x412fff14` = 0x1322c (78380, the KP's Pentax EXIF model id, also in the update header +0x1c) and `*0x412fff10` = 0x245 (581, the project number KB581, header +0x18); read from main.bin and from the emulator's RAM after boot. So the file name is `C:\00078380.581`.
- The same two words are used elsewhere:
  - 0x412fff10 names the log files `C:\KB%03ld.DMP` (0x408d3abc in `fn_408d3804`, and `FUN_40554af4`) and `C:\KB%03ldTMP.BIN`.
  - 0x412fff14 is copied into the shooting info at +0x156c (`ShootingInformation::Update1st`, 0x40457f68, next to manufacture info and camera serial). It is compared as value/10 with a PTP value in `FUN_40a23390` and in `FUN_4073b010`/`FUN_4073b018`.
- Guess: these are a model/firmware-compatibility id (a number and a sub-number), the same for all cameras of this model. This is only inferred from use, not proven.
- `AnalyzeModeSetFile(state, flags)`:
  - Checks that the file exists (`FUN_40703408`, file info), opens it via the file service (`GetFileService()+0x10`, vtable +0x14, mode 1), reads the whole file (size from file info, assert `pszFileDataBuf`, ModeSetOperation.cpp line 0x153), closes it (+0x18).
  - Splits into lines (`FUN_405f0050` at 0x405f0050: a line ends at CR, the next 2 bytes are skipped as CR LF).
  - In a line it scans for `[TOKEN]`. Each token is passed to `FUN_405536ec(state, token, flags)`. A line scan stops at `!` or `;` (comment). One line may hold several tokens.
  - Returns the read result; 0 if the file is missing or cannot be opened.
- Second reader `FUN_4055491c`: if the mode set file exists, it decodes a second name from 16 bytes at 0x40554cd0 (`~b ^ 0xd6`, 15 bytes). I decoded it offline: `C:\DEVELOP.MOD`. It reads that file whole and gives it to the object from `FUN_408ce764`/`FUN_408ce7ac`/`FUN_408ce7bc` (what it parses was not checked). It returns the result of `FUN_408ce7bc`.

## Facts: when it runs

- `AnalyzeModeSetFile` has one caller: `FUN_405548b4` (0x405548b4). Its address is slot 1 (0x40e0cf34) of the vtable that starts at 0x40e0cf30. It clears the flag block, calls `AnalyzeModeSetFile(this, this+0x8d)`, and if that returns non-zero clears two bytes and calls `FUN_406d7948`/`FUN_40741084`. It looks like the "state enter" function.
- That vtable belongs to class `ModeSetOperation`, a subclass of `DevelopersState`. Proof: constructor `FUN_40553244` (0x40553244) calls `DevelopersState::CDevelopersState` (0x406d7cf8), stores the vtable pointer from literal 0x40553480 (= 0x40e0cf30), creates an event flag and a task named `ModeSetOperation` (`Task::CreateTask_2(.., 0x10, 0x1000, 10)`).
- So 0x40e0cf34/0x40e0cf48 are not a plain DevelopersState vtable. 0x40e0cf48 is the second table (task side): its entry is `FUN_40556360` (0x40556360), the task loop. It waits for event bits 1/2. On bit 1 it runs `FUN_40554af4` (executes the flags, see below). Bit 2 ends the loop.
- Singleton getter: `FUN_40553344` (0x40553344) lazily builds the ModeSetOperation object.
- It runs when the Developers application enters the ModeSetOperation state, not at normal start-up: `DevelopersApplicationFactory::BuildPackage` (0x4053252c) calls `FUN_40553344`. The app start routine `FUN_40532260` (0x40532260) picks the first state by a mode number: 0 = `FUN_405529a0`, 1 = ModeSetOperation (`FUN_40553344`), 2 = `FUN_408d06ec`, 3 = `FUN_408ce8a4`, 4 = `FUN_40559498`, 5 = `FUN_40552dc4`. The mode number is `eDevelopersMode` (assert `eDevelopersMode < eDevelopersMode_Max`, max 5, in `SchedulerDispatchControl::BuildOrderDevelopers`, 0x404e1680).

## Facts: how Developers mode is chosen

- `FUN_404e1770` (0x404e1770, scheduler code, same file area as `BuildOrderDevelopers`):
  - If `FUN_404ddf90(..)` is true, it calls `BuildOrderDevelopers(.., mode 1)`. Mode 1 is the ModeSetOperation state. What `FUN_404ddf90` tests was not checked.
  - Else, after the idle/script branches, it calls `FUN_404ddf60` (0x404ddf60). That calls `FUN_40532028` (0x40532028), which calls `FUN_40553344` and `FUN_4055491c`. If the mode set file (and `C:\DEVELOP.MOD`) is accepted, the out value is 1 and `BuildOrderDevelopers(.., mode = out value, 0)` is called.
- `BuildPackage` also creates `DevelopersApplication` (`FUN_40531e08`, assert `m_pcDevelopersApplication`) and links the menu states into a ring with `FUN_406d7960`/`FUN_406d7968` (prev/next guess): `FUN_405529a0`, `FUN_408ce8a4` (Development Menu1, string at 0x408cecd0 area), `FUN_405565e0` (Menu2, 0x40556b08), `FUN_408cf17c` (Menu3), `FUN_40556e40` (Menu4), `FUN_405575fc` (Menu5), `FUN_40557b44` (Menu6), `FUN_4055844c` (Menu7), `FUN_40558940` (Menu8), `FUN_40558f08` (Menu9). The Menu-N to function pairing is from the string/function addresses and the ring order; it was not checked in detail.
- Callers: `BuildOrderDevelopers` is called from `FUN_404e1770` only (one level checked). I stopped there: who calls `FUN_404e1770` and what physical action (key combo, menu) makes `FUN_404ddf90` true is not traced.

## Tokens (`FUN_405536ec`, 0x405536ec)

`AnalyzeModeSetFile` only sets bytes in the flag block (`this+0x8d`); nothing is executed there. Unknown token: returns 0, ignored. **Important:** tokens with arguments (`EN`/`DIS`, `ON`/`OFF`, numbers, log levels) use a **space** before the argument in `main.bin`, e.g. `[DEBUG_MODE EN]`, `[SW_DEBUG_MENU EN]`, `[REGION_CODE 0]`, `[WIFI_ADJ ON]` (Ghidra's symbol names replaced spaces with underscores). Flag offsets below are in that block.

- Enable/disable pairs (byte = 1 for ` EN`/` ON`, 2 for ` DIS`/` OFF`; setters 0x405534a8-0x405536d8). RAM only in the parser. At run time `FUN_40554af4` passes them to `DebugService` (`this+4`), updates `CameraModeData` (`FlashMemoryService` record 3, NAND sector `0x1108` / `B:\Mode.bin`) and flushes to NAND (`FUN_405e7080`):
  - +0 `DEBUG_MODE EN/DIS`, +1 `CFDOOR_OPEN EN/DIS`, +2 `WRITE_CF_VNDR EN/DIS`, +3 `SCRIPT_EN_MODE EN/DIS`, +0x1d `SW_DEBUG_MENU EN/DIS`, +0x26 `LIVE_VIEW_TEST_MODE EN/DIS`, +0x27 `OP1_MODE EN/DIS`, +0x28 `DBG_LOG_STORE_EN_MODE EN/DIS`, +0x2c `SERIAL_INPUT_EN_MODE EN/DIS`, +0x31 `THERMAL_SHUTDOWN EN/DIS`, +0x32 `STROBE_MELT_MEASURES EN/DIS`, +0x33 `SLIMPORT_UART EN/DIS`, +0x34 `WIFI_ADJ ON/OFF`.
- Value tokens (store a number; 0xff = unset):
  - +0x1e `REGION_CODE 0`/`1`/`3` (note: check `2` if needed) = 0..3.
  - +0x25 `RELEASE_COUNT 0/10/25/50/100` = 0/10/25/50/100.
  - +0x29 `DBG_LOG_STORE_LV DEBUG/PRINT/WARNING/CRIT/ASSERT` = 0..4.
- Action flags (byte = 1; run once by `FUN_40554af4`). Parser is RAM only; the action is the second column.
  - Write a file (seen in code): +0x3a `SAVE_NANDFS` writes `C:\NANDFS.IMG` (see `docs/nandfs-img.md`). +0x2f `FW_CODE_AREA_DUMP` and +0x30 `NAND_TMP_AREA_READ` write `C:\KB%03ld.DMP` (`FUN_405f0a64`) and `C:\KB%03ldTMP.BIN` (`FUN_405ecc70`) by the order of the if-chain; the pairing of token and file is a guess from that order. +0x20 `CAM_LOG_DAT_READ`, +0x2a `DEBUG_LOG_READ`, +0x2b `EXCEPTION_LOG_READ` call service functions, not traced.
  - Names suggest writes to NAND or other chips, not traced: +4 `USR_DAT_CLEAR`, +0xb `DSP_ROM_STORE`, +0xd `ICCD_PINT_OFF_CLEAR`, +0xe `COLOR_PINT_COR_CLEAR`, +0x11 `CPU_ADJ_DAT_WRITE`, +0x13 `DSP_ADJ_DAT_WRITE`, +0x16 `DSP_USR_DAT_WRITE`, +0x22 `USR_CLEAR_CAM_DISP`, +0x1b `LENS_CPU_FIRMUP`, +0x23 `HDMI_FW_UPDATE`.
  - Read/check/test screens: +5 `INFORMATION`, +6 `SWITCH_TEST`, +7 `AUDIO_TEST`, +8 `DISPLAY_TEST`, +9 `MEMORY_TEST`, +0xa `RELEASE_AGING`, +0xc `AF_PINT_DISP`, +0xf `SI_ALL_ON`, +0x10 `CPU_ADJ_DAT_READ`, +0x12 `DSP_ADJ_DAT_READ`, +0x14 `ALL_ADJ_DAT_READ`, +0x15 `DSP_USR_DAT_READ`, +0x1f `DISP_REGION_CODE`, +0x21 `CAM_LOG_DISP`, +0x2d `CHK_ADJUST_FLAG`, +0x2e `ELECTRICLEVEL_CHECK`.
  - Drive/lens/AF modes: +0x17 `SR_BULB`, +0x18 `DIS_AF_F28` (OSD says "AF F5.6 Only"), +0x19 `ONLY_AF_F28` ("AF F2.8 Only"), +0x1a `VLENS_CTRL`, +0x24 `NOLENS_G200_EN`, +0x35 `G200_UP_CHECK`, +0x36 `ONLY_AF_HORIZONTAL`, +0x37 `ONLY_AF_VERTICAL`, +0x38 `LENS_AMPERE_LIMIT`, +0x3b `SR_PWM_OFF`, +0x3c `SR_TRIPODCHECK_OFF`.
  - +0x1c `OPEN_DEBUG_MENU` opens the debug menu state (`FUN_408ce8a4` is the likely target; guess from the if-chain order). +0x39 `WAIT_S1` waits for S1 ("Press S1 to continue").

## Not done

- [x] Values of 0x412fff10/14: 78380 and 581, from main.bin.
- [x] What triggers `FUN_404ddf90` and who calls `FUN_404e1770` (see `docs/developers-mode.md`: card door open `0x34` on stock camera, or `CAMERA_MODE` flags in NAND sector `0x1108` / `B:\Mode.bin`, plus OK + Playback for `DisplayVersion`).
- [x] Content format of `C:\DEVELOP.MOD` (10-byte raw binary Key A or Key B; see `docs/developers-mode.md`).
- Per-token trace of what the `_WRITE`/`_CLEAR` actions write.
