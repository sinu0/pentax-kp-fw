# When the camera enters the Developers application (fw 1.31)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. The same check on QEMU: `tests/test_qemu_save_nandfs.py`.

All addresses are in main.bin (base 0x40000000). Pseudo-C is in `unpacked/decomp/`. Read `docs/modeset-file.md` first.

**Short answer:** On a **100% stock camera** (all debug flags off), placing `C:\00078380.581` and `C:\DEVELOP.MOD` (10-byte Key A/B) on the SD card is **not** enough on a normal closed-door boot — **AND** flipping the power switch from standby with the card door open is rejected by the RX113 (`boot_factor_eval` -> `0xfc` `Boot trigger Error`, `get_door_p17() == 0`). **Verified on real Pentax KP fw 1.31 hardware:** perform a **cold battery-insert boot with the power switch already ON and the SD card door OPEN** — RX113's `init_power_check` skips `get_door_p17()`, sets `boot_factor = 0`, powers the M-7M DSP with the door open, and enters `DevelopersApplication` cleanly! Once `[DEBUG_MODE EN]` or `[SW_DEBUG_MENU EN]` is persisted to NAND (`CAMERA_MODE`), the camera can also enter with the card door closed (either via the card files or via **OK + Playback** at power-on).

## Real-hardware verification (Pentax KP, fw 1.31, 2026-11-25)

- **Cold boot entry confirmed:** battery removed -> SD card (exFAT, cleanly unmounted) with `DEVELOP.MOD` (10 B Key A `07 01 2c 1f 10 03 1e 16 05 2d`) and `00078380.581` inserted, **SD card door OPEN** -> main switch set **ON** -> insert battery.
- `[INFORMATION]\r\n` displayed verbatim: `PENTAX KP / DSP VER:1.31.20.11 / REGION CODE : 00 / DEBUG MODE: DIS` (exact match with the emulator).
- `[OPEN_DEBUG_MENU]\r\n` opened `Development Menu1..9`.
  - **Menu 7 (`BOARD VER` / `DSP CHIP VER`):** confirmed **`BOARD VER = 0x0000000F` (`0x0F`)** and **`DSP CHIP VER = 0x00000003` (`0x03`)**.
  - **Menu 2 (`CAMERA=>SD`):** dumped per-camera calibration backups cleanly (`KB581.ADJ` 25.9 MB, `KB581CPU.ADJ` 16 KB, `KB581NF.ADJ` 1.14 MB, `KB581WiF.DAT` 192 B, `KB581CAM.LOG` 256 B).
  - **Menu 8 (`MEMORY DUMP CAMERA=>SD`):** passing on-chip SRAM `0x01000000..0x01008000` created `KB581.DMP` (0 B) and hung SDHCI DMA (`FileSystemService::Write` passes the buffer pointer directly to SDHCI DMA, which cannot access on-chip SRAM `0x01000000` — only DRAM `0x40000000+`). Consequently `mods/assets/kphb/loader.c` now copies `0x01000000` via CPU into a DRAM Pool-0 bounce buffer before calling `file_write`.

## Facts: who decides (`FUN_404e1770`)

- Call chain at start-up: `Scheduler::Perform` (0x404aa510) -> `FUN_404aa170` (0x404aa170, logs `StartupMode : ...`) -> `FUN_404e1770` (0x404e1770). `FUN_404e1770` is the **only** caller of `SchedulerDispatchControl::BuildOrderDevelopers` (0x404e1680) in the firmware.
- `param_3 + 4` (`piVar2`) passed into `FUN_404e1770` is the start-up `SwitchInformation` snapshot. Its vtable slot `+8` checks whether a switch ID is active (pressed / open):
  - `0x00` = **OK** (CC key matrix row 0 bit 0)
  - `0x31` = **Playback / `disp`** (RX113 switch byte 0 bit 2, active low)
  - `0x34` = **SD card door open** (RX113 switch byte 0 bit 7 = `0x80`, 1 = closed -> active/true when 0 = **open**; confirmed in `subcpu.bin` `switch_scan` P1.7 and `emu/kp/keys.py`)
- The flag block queried by `FUN_404e66bc` / `FUN_404e66c4` / `FUN_404e66e0` / `FUN_404e66f0` is **`CameraModeData`** inside `FlashMemoryService` record 3 (`pcCameraModeInfo`, `FUN_40737d00(flash, 3)` -> `FUN_404171f0`), **not** external shared memory (earlier guess corrected; `m_pcSharedMemory` is a separate field `this+0x4c` in `DebugService`).
  - Storage (`FUN_40a335bc`, 0x40a335bc): raw NAND sector **`0x1108`** (header `"CAMERA_MODE"`, 1 sector) with backup file **`B:\Mode.bin`**.
  - Magic values: `0x5aa5a55a` = enabled, `0xffffffff` (or `0`) = disabled.
  - Offsets inside `CameraModeData`:
    - `+0x04`: `DEBUG_MODE` (`FUN_40416d3c`/`FUN_40416d50`, scheduler wrapper `FUN_404e66bc`)
    - `+0x08`: `CFDOOR_OPEN` (`FUN_40416d68`/`FUN_40416d7c`, wrapper `FUN_404e66c4`) — suppresses shutdown when the card door is open
    - `+0x0c`: `WRITE_CF_VNDR` (`FUN_40416d94`/`FUN_40416da8`)
    - `+0x10`: `SCRIPT_EN_MODE` (`FUN_40416dc0`/`FUN_40416dd4`, wrapper `FUN_404e66e0`)
    - `+0x14`: `AUTO_TEST_MODE` (`FUN_40416dec`/`FUN_40416e00`)
    - `+0x18`: `SW_DEBUG_MENU` (`FUN_40416e18`/`FUN_40416e2c`, wrapper `FUN_404e66f0`)

### Entry path 1: Card door OPEN + card files (works on a stock camera)

1. At power-on with the **SD card door open** (`switch 0x34 == 1`):
   - `FUN_404e0ee0` returns `0` (disables `HighSpeed` startup), so `FUN_404e14f0` takes `StartupMode : Normal` (0).
   - `FUN_404aa170` waits for the SD card to mount (`SchedulerCardControl::WaitRequest(..., 1, 2)`), then calls `FUN_404e15b8` (firmware update check on MENU key `0x22`), then calls `FUN_404e1770`.
2. In `FUN_404e1770` branch 2:
   - Gate: returns early **only if** `SCRIPT_EN_MODE == 0 && DEBUG_MODE == 0 && switch_is_on(0x34) == 0`.
   - With the card door open (`0x34 == 1`), it passes the gate even when all `CameraModeData` flags are 0.
   - It skips the script / TTL-script sub-branches (both require `SCRIPT_EN_MODE`), then calls `FUN_404ddf60` -> `FUN_40532028` -> `FUN_4055491c`.
3. `FUN_4055491c` checks:
   - `C:\00078380.581` exists (any size), **and**
   - `C:\DEVELOP.MOD` exists, is exactly 10 bytes, and matches Key A or Key B (`FUN_408ce7bc`).
   - Disassembly of `0x40532028` confirms `r0` (return value of `FUN_4055491c`, 0 or 1) is preserved and returned to `FUN_404ddf60`; on match it also writes `*out = 1`.
4. If `FUN_4055491c` returns 1:
   - `FUN_404e1770` stores `*(order + 8) = 1` (`ModeSetOperation`) and calls `BuildOrderDevelopers(sched, order, 0)` (passing `0` skips `FUN_404e1650`, keeping `*(order + 8) = 1` and setting `*(order + 4) = 1` = `DevelopersApplication`).
   - Back in `FUN_404aa170`, `FUN_404e1914` checks whether to abort for an open card door (`door_open && !CFDOOR_OPEN && startupMode < 3 && *(order + 4) != 1`). Because `*(order + 4) == 1`, it does **not** shut down, and `Scheduler::TriggerDispatch` starts `DevelopersApplication` in state 1 (`ModeSetOperation`).
   - `ModeSetOperation` (`FUN_405548b4`) parses `C:\00078380.581` (`AnalyzeModeSetFile`) and executes the tokens in `FUN_40554af4`.
   - If the files are missing or `DEVELOP.MOD` is invalid, `*(order + 4)` stays non-1, `FUN_404e1914` returns 1, and `FUN_404aa170` calls `TriggerShutDown(3)`.

### Entry path 2: Persistent `DEBUG_MODE` (card door closed + card files)

- After running `[DEBUG_MODE EN]` once via path 1 (which persists `0x5aa5a55a` at `CameraModeData+0x04` in NAND sector `0x1108` and `B:\Mode.bin` via `FUN_405e7080` -> `FUN_4073a754`), branch 2 of `FUN_404e1770` passes even with the **card door closed**:
  - With valid `C:\00078380.581` + `C:\DEVELOP.MOD` on the card, the camera boots straight into `ModeSetOperation`.
  - Without those files, the camera boots normally into the shooting GUI with a red **`DebugMode`** banner in the bottom-right corner.

### Entry path 3: Persistent `SW_DEBUG_MENU` + OK + Playback at power-on (no card files needed)

- After running `[SW_DEBUG_MENU EN]` once (persists `0x5aa5a55a` at `CameraModeData+0x18`), branch 1 of `FUN_404e1770` checks:
  - `FUN_404e66f0` (`SW_DEBUG_MENU` == ON) **and**
  - `FUN_404ddf90` -> `FUN_40532050`: **OK (`0x00`)** and **Playback (`0x31`)** both held at power-on.
- It calls `BuildOrderDevelopers(sched, order, 1)` + `BuildSubOrderIdle`.
- Correction to earlier notes: `BuildOrderDevelopers(..., 1)` calls `FUN_404e1650(sched, 1)` which maps `1 -> 0`, `2 -> 1`, `3 -> 2`, `4 -> 3`. So branch 1 enters **Developers state 0 = `DisplayVersion`** (`FUN_405529a0` / `FUN_40552830`), **not** `ModeSetOperation`.
- `DisplayVersion` shows `PENTAX KP / DSP VER / CPU VER` for 5 seconds (`FUN_40552a74`) and runs a `PasswordState` key sequence (`FUN_40552830` / `FUN_40904f5c`): pressing **Playback (`0x31`), Playback (`0x31`), INFO (`0x05`), MENU (`0x22`)** transitions to **`Development Menu1`** (`FUN_408ce8a4`), which is linked in a ring with Menus 1..9 (`DevelopersApplicationFactory::BuildPackage`, 0x4053252c).

## Facts: `C:\DEVELOP.MOD` (reader `FUN_4055491c`, 0x4055491c)

- Gate 1: `C:\00078380.581` must exist (file info only, any size). Gate 2: `C:\DEVELOP.MOD` must exist and have a non-zero size.
- `FUN_408ce7ac` copies the data into the singleton at `0x4102445c` (`FUN_408ce764`) only if the size is **exactly 10 bytes**.
- `FUN_408ce7bc` compares (`memcmp`, `FUN_4030b7cc`) those raw 10 bytes with two fixed 10-byte keys in `main.bin` (literal pointers at `0x408ce830` and `0x408ce834`):
  - **Key A** (`0x40a9266b`): `07 01 2c 1f 10 03 1e 16 05 2d` -> stores `1` at `obj+0xe`, returns `1`.
  - **Key B** (`0x40a92675`): `07 1a 02 0a 19 18 1b 1c 05 11` -> stores `2` at `obj+0xe`, returns `1`.
  - Anything else stores `0` and returns `0`.
- Nothing else in `main.bin` reads `0x4102445c` or `obj+0xe` (only `BuildPackage` and `FUN_4055491c` call `FUN_408ce764`), so Key A and Key B behave identically in fw 1.31.

## Facts: verified in the level-2 emulator

1. **Card door CLOSED, stock flags (all 0):**
   - Empty card, `00078380.581` only, or `00078380.581` + `DEVELOP.MOD` (Key A or Key B): all four runs are identical normal boots (`New Mode Id 259` -> `New Mode Id 1`); `FUN_404ddf60` and `FUN_4055491c` are never entered.
2. **Card door OPEN (`rx113.info[CMD_SWITCH][0] &= ~SWITCH_DOOR_CLOSED`), stock flags (all 0):**
   - Empty card, `00078380.581` without `DEVELOP.MOD`, or `00078380.581` + wrong 10-byte `DEVELOP.MOD`: `FUN_404e1770` -> `FUN_404ddf60` -> `FUN_4055491c` returns 0 -> `TriggerShutDown(3)!` (camera powers off).
   - `00078380.581` = `[INFORMATION]\r\n` + `DEVELOP.MOD` = Key A (or Key B): enters `BuildOrderDevelopers` -> `ModeSetOperation` -> `AnalyzeModeSetFile` -> `FUN_40554af4`, and renders on the 720×480 LCD:
     ```
     PENTAX KP
     DSP VER:1.31.20.11
     REGION CODE : 00
     DEBUG  MODE: DIS
     ```
   - `00078380.581` = `[OPEN_DEBUG_MENU]\r\n` + `DEVELOP.MOD` = Key A: enters `ModeSetOperation` and opens **`Development Menu1`** (`DEBUG MODE <DIS>`, `CARDDOOR OPEN <DIS>`, `WRITE CARD VNDR <DIS>`, `SCRIPT EN MODE <DIS>`, `AUTO TEST MODE <DIS>`, `USER DATA CLEAR`, `REGION CODE <00>`, `[MENU]Cancel [OK]OK`).
3. **Persistence (`[DEBUG_MODE EN]\r\n[SW_DEBUG_MENU EN]\r\n`, note the space before `EN`!) with `--flash`:**
   - Run 1 (door open + files): `FUN_405e7080` flushes `CAMERA_MODE` to raw NAND sector `0x1108` and `B:\Mode.bin`, then exits and shuts down (door open, no hold screen).
   - Run 2 (door **closed**, same `--flash`, `[INFORMATION]\r\n` + `DEVELOP.MOD`): enters `ModeSetOperation` with the door closed and renders `DEBUG  MODE: ENA`.
   - Run 3 (door **closed**, same `--flash`, empty card): boots into the normal shooting status screen (Mode 1) with a red **`DebugMode`** label in the bottom-right corner.
   - Run 4 (door **closed**, same `--flash`, empty card, **OK + Playback** held at power-on): enters `DisplayVersion` (`PENTAX KP / DSP VER:1.31.20.11 / CPU VER:0.00.00.00`), and entering **Playback, Playback, INFO, MENU** (`PasswordState`) opens **`Development Menu1`** showing `DEBUG MODE <EN>`. (Emulator timing quirk: CC's first key-matrix scan debounces `ok` one cycle after `Scheduler` snapshots `param_3+4`, so `snap[0]` had to be synced with live `0x41300020[0]` = `0xfe` at `0x404e1770`.)
4. **Dump tokens note (`[SAVE_NANDFS]`, `[FW_CODE_AREA_DUMP]`, `[NAND_TMP_AREA_READ]`):**
   - `[SAVE_NANDFS]` with door open + `DEVELOP.MOD` enters `DebugService::SaveNandFsImage` (0x405ecd94). Driver geometry (`FUN_4062db40` -> driver+0x40): +0x40 blocks, +0x44 pages per block, +0x48 sectors per page, +0x4c bytes per page. The stubs had 2048 in +0x48, which overflowed the allocation size to 0; fixed (`4`, `2048` in +0x4c), see "Emulator run" below.
   - On real hardware, `SaveNandFsImage` reads `(N - 0xc0)` blocks through the FTL (logical sectors 0..end), which **excludes** physical blocks `0..0xbf` (the `FUJITSU!` block-0 boot header and compressed firmware stream); it dumps the FTL / FAT / parameter partitions, not block 0.
   - `[FW_CODE_AREA_DUMP]` (`FUN_405f0a64`) writes `C:\KB581.DMP` from RAM `0x40020000..0x41300000` (CC+DC image).
   - `[NAND_TMP_AREA_READ]` (`FUN_405ecc70`) writes `C:\KB581TMP.BIN` (0x2d blocks from logical sector `0x100`).
5. **Hidden MENU Tab 4 (Mode 91 `0x5b`) and service modes 15, 182–185:**
   - Enabling `DEBUG_MODE` (`[DEBUG_MODE EN]`, persisted in `CAMERA_MODE+0x04`) makes `FUN_4071c3d8()` (`IsDebugMode`) return 1.
   - In `MenuModeBase::HandleSwitchDown` (`FUN_408f9b60`) -> `FUN_406ed554`, MENU tab index **4** (`Mode 91`, `0x5b`, table `0x40a5f940`) is skipped whenever `IsDebugMode() == 0` and becomes reachable via the front e-dial (`MENU` -> `fd-` -> Mode 87 Custom -> `fd-` -> **Mode 91**) when `DEBUG_MODE` is ON.
   - Mode 91 (`TestMenuLineParts`, table `0x41000474`) exposes 4 items (all verified live in the level-2 emulator):
     - Line 0 -> **Mode 183 (`0xb7`, `CapSysTestMode`)** — `CAPTURE SYSTEM TEST` (edits 5 `DebugInfoOfferer` test items via `FUN_407293f4`).
     - Line 1 -> **Mode 182 (`0xb6`, `AfTestMode`)** — `AF TEST`.
     - Line 2 -> **Mode 185 (`0xb9`, `BV LIGHT SOURCE ADJUST`)** — live `BVAD F4/F3/F5/D4/H4` AF-sensor readout.
     - Line 3 -> **Mode 184 (`0xb8`, `DEBUG MODE DISABLE`)** — OK calls `CaptureAssociatedDataHelper::EnableDebugMode(0)` (`0x4071c3f8`), clearing all 6 `CAMERA_MODE` flags in NAND sector `0x1108`.
   - **Mode 15 (`0xf`, `AeSensorAfePhaseAdjustMode`):** registered in `GuiModeManager::CreateMode` (`FUN_40791800`) and exits cleanly to `0x106` on OK/MENU, but has **no caller** anywhere in fw 1.31 (`FUN_406e34bc`, `FUN_405524a0`, `FUN_404d06c0`, menu/control-panel tables, or debug shell commands) — orphaned factory screen.

## Summary: how service modes and Development Menus are reached

Re-checked in the decomp and `main.bin` (static only). Nothing new contradicts the sections above.

**Development Menu1/2 (Developers application)**
- Entry A, door open: `FUN_404aa170` -> `FUN_404e1770` -> `FUN_404ddf60` -> `FUN_40532028` -> `FUN_4055491c` (needs `C:\00078380.581` + valid `C:\DEVELOP.MOD`) -> `BuildOrderDevelopers(..,0)` -> `ModeSetOperation` (`FUN_405548b4`). Token `[OPEN_DEBUG_MENU]` then opens Menu1 (`FUN_408ce8a4`).
- Entry B, no card files: set `SW_DEBUG_MENU` once. Then at power-on hold OK + Playback: `FUN_404e1770` -> `FUN_404e66f0` + `FUN_404ddf90` -> `BuildOrderDevelopers(..,1)` -> `DisplayVersion` (`FUN_405529a0`) -> keys Playback, Playback, INFO, MENU (`FUN_40552830`) -> Menu1.
- Menu2 (`FUN_405565e0`) is the next state in the Menu ring built by `BuildPackage` (0x4053252c). Which key steps from Menu1 to Menu2 was not traced [G: the same ring keys used on the camera to reach Menus 2..9].
- Gate at the top of `FUN_404e1770`, spot-checked: it returns early unless `SCRIPT_EN_MODE`, `DEBUG_MODE` or card door (`0x34`) is set.

**Service modes**
- 182, 183, 185 and 184: `DEBUG_MODE` on -> `FUN_4071c3d8` (IsDebugMode) -> MENU tab step `FUN_406ed554` no longer skips tab 4 -> Mode 91 (`0x5b`) -> line 0/1/2/3 -> 183/182/185/184.
- Spot-check: in `FUN_406ed554`, tab 4 is skipped only when its `param_6` (debug flag) is 0. The tab table at `main.bin` 0x40a5f940 (10-byte entries) holds mode ids `4a 4f 51 52 5b 57`, so entry 4 = `0x5b` = Mode 91.
- 15 (`AeSensorAfePhaseAdjustMode`): no caller found in fw 1.31 [G: unused factory screen; a call through a data table that was not recognised cannot be excluded].

## SAVE_NANDFS as a stock read-only dump path (static check, 2026-11-28)

- **Name:** `C:\%08ld.%03ld` is filled from two constant words in main.bin (`*0x412fff14` = Pentax EXIF model id, `*0x412fff10` = project number; `docs/modeset-file.md`). No serial number, date or key goes into it, so the name is the same on every KP with fw 1.31.
- **When:** only at power-on, in `FUN_404e1770` (entry A above): door open (or `DEBUG_MODE`/`SCRIPT_EN_MODE` already in NAND), the mode-set file present and `C:\DEVELOP.MOD` = the 10-byte Key A or Key B, which are constants in main.bin. There is no menu entry or key combo for the file itself.
- **Content:** text lines ended by CR LF; each `[TOKEN]` sets one byte in a flag block that `FUN_405548b4` clears first; `!` or `;` starts a comment. For a dump the file holds only `[SAVE_NANDFS]`.
- **One action per boot:** `FUN_40554af4` runs `USR_DAT_CLEAR` (+4) first, whatever else is set. Then one if-chain picks a single action: +5, +0x22, +0xb, +0x12, +0x10, +0x14, +0x11, +0x13, +0x15, +0x16, +0x20, +0x1b, +0x2a, +0x2b, +0x2d, +0x2f, +0x30, then +0x3a `SAVE_NANDFS`. Any earlier flag wins and the dump is skipped. The EN/DIS and value tokens, with the `CAMERA_MODE` flush `FUN_405e7080`, sit in the `+0x3a == 0` branch, so they do not run together with `SAVE_NANDFS`.
- **The dump reads only:** `SaveNandFsImage` -> `FUN_40357a70` -> `FUN_4062d378`. That function is the sector read entry; `FUN_4062d47c` is the write entry, see `emu/soc/stubs/flash.py`. Its call tree (`FUN_4062c5b8`, `c358`, `b190`, `b264`, `b4f0`, `b400`, `b1d8`, `f6bc`, `f5e0`, `ac80`, `af6c`, `a66c` and their leaves) never reaches the sector write `FUN_4062cd74`, the page program `FUN_4062b5a8` or the erase `FUN_4062b9dc`. Every request it builds has the direction word (request +8) = 0; the program function is the one that sets it to 1. The only file it writes is `C:\NANDFS.IMG` on the card (open mode 0).
- **Limits of the check:** indirect calls (for example the cache hook in `FUN_406d70c8`) were not followed. What a normal power-off writes after the dump was not traced; a stock camera does that on every power-off anyway. The whole image is first allocated in RAM, (N - 0xc0) * A * B * 512 bytes. If that allocation fails, an assert stops the camera: a hang, not damage.
- **Not yet checked on hardware.**

**Emulator run (2026-11-28, level-2 Python emulator; emulator evidence, not hardware).** `tests/test_soc_save_nandfs.py`: card with only the mode-set file (`[SAVE_NANDFS]\r\n`) and `DEVELOP.MOD` (Key A), door open at power-on, NAND store primed by one normal boot. `Saving NAND FS image...` at 1.4 s, `Complete!` at 1.8 s; `C:\NANDFS.IMG` = 109051904 bytes = (1024 - 0xc0) * 64 * 4 * 512 with the model geometry, holding the store's logical sectors from 0 (USER_DATA at 0x100). The screen then waits (`FUN_406d7940`); the main switch off runs the normal power-off up to "PPU and DC/DC Shut Down" (`FUN_4054f9ac`, the supply cut) and 1 s past it. Counts on the DC over the whole run:
- Before the power-off: 0 calls of the sector write entry `FUN_4062d47c`; 0 for `FUN_4062cd74`, page program `FUN_4062b5a8`, erase `FUN_4062b9dc`, raw page write `0x4062d710`, library erase `0x4062d128`; 0 program and 0 erase commands at the controller model; no create, write, delete or mkdir on A:, B: or E:. Nothing touched sector `0x1108` or `B:\Mode.bin`.
- The power-off: 9 calls of `FUN_4062d47c` (USER_DATA sector 0x100 twice plus once as 45 sectors, 0x180 three times, 0x1c0 three times) and `B:\LogData.bin` created. A normal boot (door closed, empty card) with the same store and the same power-off makes exactly the same calls, and both stores end byte-identical (sectors 0x11a..0x129 of USER_DATA change). So the dump adds no NAND write; the power-off writes what every power-off writes.
- Limits: the NAND library is stubbed at its entry points (`emu/soc/stubs/flash.py`, `nand.py`) and the FAT drives are host directories, so this shows which writes the firmware asks for, not what the real controller or FTL does. The 109 MB allocation fits in the emulator; on the KP it depends on the real block count (more blocks: a bigger buffer; if `MemoryPool::Alloc_2` fails, the assert hangs the camera). On an empty store the first boot writes 108 default-record sectors; a set-up camera has them already. The Python power-off needed the PPU handshake answer that QEMU already had (`emu/soc/stubs/ppu.py`: PP_Hs low at `FUN_4054f888`).

**QEMU run (2026-11-28, `tests/test_qemu_save_nandfs.py`; emulator evidence, not hardware).** New machine pieces: `kp-keys` property `door-open` (sets the RX113 switch byte bit 7 low, as the Python test does with `rx113.info[0x41]`), `-machine kp,flash=FILE` (the NAND sector store kept between runs, so the test primes it with one boot), and stderr lines from the stubs: `flash write: sector S count N` at `FUN_4062d47c` (`kp-stub-flash.c`), `nand lib:` at raw page write `0x4062d710` and erase `0x4062d128` (`kp-stub-nand.c`), and the existing `files:` lines. Same card, same power-off (main switch off, wait for "PPU and DC/DC Shut Down", 1 s more). Result: `C:\NANDFS.IMG` = 109051904 bytes with USER_DATA at sector 0x100; 0 flash writes and 0 library calls from boot to the power-off; the power-off makes 9 flash writes (sectors 0x100, 0x180, 0x1c0) and creates `B:\LogData.bin`, identical to a normal boot's (door closed, empty card), and both stores end byte-identical; no write covers sector 0x1108. Limits as above (stubbed NAND library, host-directory FAT drives). The `kp-nandc` controller model is not on this path (the stubs sit above it), so program/erase commands at the controller are not counted here.

**DANGEROUS (writes NAND, flashes a chip or changes adjustment data; never put these in a mode-set file or press OK on them):**
- Token `USR_DAT_CLEAR` (runs before any other action) and the Menu1 line `USER DATA CLEAR`.
- Every EN/DIS and value token (`DEBUG_MODE`, `CFDOOR_OPEN`, `SW_DEBUG_MENU`, `REGION_CODE`, `RELEASE_COUNT`, ...) and the Menu1 toggles. They write `CAMERA_MODE` to NAND sector `0x1108` and `B:\Mode.bin`. Mode 184 `DEBUG MODE DISABLE` writes the same sector.
- Tokens `CPU_ADJ_DAT_WRITE`, `DSP_ADJ_DAT_WRITE`, `DSP_USR_DAT_WRITE`, `DSP_ROM_STORE`, `ICCD_PINT_OFF_CLEAR`, `COLOR_PINT_COR_CLEAR`, `USR_CLEAR_CAM_DISP`. They are not traced one by one; their names say adjustment or user data is written or cleared.
- Tokens `LENS_CPU_FIRMUP` and `HDMI_FW_UPDATE`, and Menu5 `LENS CPU FWUP`. They flash another chip.
- Menu2 `SD=>CAMERA` (DSP ADJ, CPU ADJ, Wi-Fi). It overwrites the `E:` adjustment files and `B:\Mode.bin` (`docs/soc.md`).
