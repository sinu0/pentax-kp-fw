# Pentax KP Homebrew Launcher Menu & App Ecosystem — Plan

**Target:** 100% zero-flash on stock official **Pentax KP fw 1.31** (`C:\script\startup.ttl` → `loader_ram.bin` at `0x48F00000`).
**Status (2026-12-23):** Phase 1 is built and in use, with five tabs (Apps, Mods, Info, Crash, Scripts) and 22 entries in `APPS.INI`; sections 2 to 5 are the original design, and "Phase 1 as built" and the dated notes after it are what exists. For the photographer: [apps](apps.md).

---

## 1. Proven Real-Hardware Building Blocks (Verified 2026-11-25/26 on Board `0x0F`)

Everything in this plan rests on primitives already proven live on the physical Pentax KP (fw 1.31, `BOARD VER = 0x0F`, `DSP CHIP VER = 0x03`):

| Primitive | Verified mechanism | Key hardware lesson |
|---|---|---|
| Zero-flash code entry | `SCRIPT_EN_MODE` + `C:\script\startup.ttl` + `SYS_rcftb` + `SYS_rcf` (`CMD.TXT`) | Touches zero firmware `.text` bytes at boot; zero NAND writes. |
| Live `.text`/`.rodata` patching | Live ARMv7-A MMU L1 remapping `VA 0xB0000000..0xB0FFFFFF → PA 0x40000000..0x40FFFFFF` (`AP=3, TEX=4, CB=0`) via `0x01000000` | **`PA 0xC0000000` does NOT alias DRAM on real M-7M silicon** (`0xB0000000` MMU L1 window verified `19/19 OK`). |
| Cache maintenance | `SVC #12`/`#13` (L1 D-cache) + `0x4031246C` (PL310 Clean `0x7BC`) / `0x403124A0` (PL310 Clean+Inv `0x7FC`) | Do NOT use `0x7FC` per frame; use `0x7BC` for OSD1 framebuffer flush. |
| Task isolation | Suspend/resume 10 DC UI/shutter tasks via `FUN_407402c8` (`0x407402C8`), `FUN_403c348c` (`0x403C348C`), `rsm_tsk` (`0x403E4690`) | Stops background menus/shutter/OSD conflicts while CC (`0x41300020`) and `FileSystemService` stay live. Verified smooth with real Doom + clean `ERASE` exit. |
| Display & Input | LCD OSD1 `720×480` RGBA8888 (`0x200C7000`) + 17-byte CC switch block (`0x41300020`) | Always compile apps with `-mfloat-abi=soft` (**zero VFP**, `FPEXC.EN=0` in created tasks). |
| Memory & SD I/O | Pool 0 (`MemoryPool::Alloc_2`, 946 MB; `0x44CC0000..0x5F400000` = 423 MB untouched) + `FileSystemService` (`C:\`) | Never DMA directly from on-chip SRAM `0x01000000` to SDHCI (always bounce via DRAM). |

---

## 2. How to Open the Extra Menu (Entry Trigger)

### Recommended: **Magic-Lantern-style Hotkey Daemon (Zero Stock-GUI Hacking)**
Instead of immediately launching one hardcoded `AUTOEXEC.BIN` (Doom *or* Patcher), boot does:
1. **`loader_ram.bin`** runs `C:\KPHB\PATCHER.KPHB` synchronously (`KPHB_FLAG_SYNC`) if `C:\KPHB\MODS.INI` exists — so video bitrate, 25-min removal, zebra, AF, and banner mods are **always active** during normal shooting.
2. **`loader_ram.bin`** then spawns one tiny resident task: **`C:\KPHB\MENU.KPHB`** (~8–12 KB, low priority `22`, sleeping `sleep_ms(50)` in a loop → ~0% CPU, zero interference with shooting/LiveView/playback).
3. **Opening the menu from anywhere:**
   - **Hotkey:** hold the **AF mode button + `INFO`** for ~300 ms, or `GREEN + INFO` (ignored while `SWS`/`SWR` is down). The AF mode button alone does nothing in the firmware; GREEN alone sets the program line in M, and ERASE is Fx2 (Electronic Level) (QEMU, 2026-12-23). INFO still opens the control panel; the launcher closes it.
   - **Settings of the apps:** `kphb_prefs.h` has the table (INI key, label, values), `menu.c` `settings()` the screen. AF mode button (or GREEN) on an app; in live view the AF mode button alone, when an app with settings has the box. An app reads its file again after `kphb_menu_closed()`.
   - **The box of the apps:** `kphb_hud.h` (two lines of 32 characters, one place, three colours), drawn through `hud_show()` of `kphb_lvosd.h`.
   - **Boot shortcut (optional):** hold **`INFO`** while turning the camera ON to open the menu immediately after boot.
4. When triggered:
   - `MENU.KPHB` saves current OSD1 FB (`osd_get_fb`), pauses the 10 stock UI/shutter tasks (`api->camera_pause(1)`), and draws the **KPHB Launcher Menu** on a Pool-0 RGBA8888 framebuffer (`720×480`).
   - Pressing **`MENU`** or **`ERASE`** (or flipping the power switch **`OFF`**) restores the original OSD1 FB, frees the overlay buffer, and calls `api->camera_pause(0)` → instant return to normal Pentax KP camera!

> **Why NOT hook Pentax's native Setup Menu tab first?**
> Pentax's native menu (`GuiApplicationBase` / `Menu4`) relies on static widget tables, mode-ID state machines, and localized string IDs. Hooking it is brittle and unnecessary for Phase 1. A Magic-Lantern-style hotkey overlay works from any mode, touches zero GUI internals, and is 100% reversible by removing the SD card. Native menu integration can remain a Phase 4 stretch goal.

---

## 3. SD Card Layout & App Manifest (`C:\KPHB\`)

```text
C:\
├── script\startup.ttl          # Stock SCRIPT_EN_MODE bootstrap (unchanged)
└── KPHB\
    ├── LOADER.BIN              # loader_ram.bin (0x48F00000) + KPHB API v2
    ├── CMD.TXT                 # kphb_l2 + kphb_go
    ├── PATCHER.KPHB            # Auto-run sync at every boot if MODS.INI exists
    ├── MODS.INI                # Runtime mods config (editable on PC or in-camera!)
    ├── MENU.KPHB               # Resident hotkey daemon + OSD1 Launcher UI
    ├── APPS.INI                # App list (no FAT dir-enumeration required for MVP)
    └── APPS\
        ├── DOOM.KPHB           # Doom (reads C:\KPHB\DOOM1.WAD)
        ├── HELLO.KPHB          # OSD1/SD sanity test
        └── ...                 # Future apps (emulators, photo tools, etc.)
```

`bg=1` = the app runs beside the camera, up to three at once; the Apps tab marks a running one with `ON`, OK stops it.
`uses=` says what such an app needs for itself: `screen` (it draws over live view), `raw` (it listens to the RAW key), both
(`uses=screen,raw`) or `none`. Two apps that share one do not run together, and an app without the line needs both. With
`auto=1` it starts by itself 1.5 s after the camera is up. That is left out in safe mode, after a fault in this start, and while GREEN is held.
Without a `MODS.INI` there is no safe mode, so GREEN (or the card on a computer) is the way out of an app that hangs the start.

Example `C:\KPHB\APPS.INI`:
```ini
[Doom]
bin=C:\KPHB\APPS\DOOM.KPHB
desc=Doom Shareware (arrows=move, AF/RAW/SWR=fire, ERASE=back)

[Hello]
bin=C:\KPHB\APPS\HELLO.KPHB
desc=OSD1 Color & Button Test

[Live Mods]
builtin=mods
desc=Edit MODS.INI & apply zebra / bitrate / AF / banner live

[System Info]
builtin=sysinfo
desc=Board ID, live switch tester, RAM/NAND info & dump
```

---

## 4. KPHB API v2 Upgrades (`kphb_api.h` + `loader.c`)

Extend `kphb_api_t` backward-compatibly (`version = 2`, keeping all v1 fields in identical offsets so existing v1 apps keep working):

1. **`void (*camera_pause)(int pause)`**
   - Centralizes suspending/resuming the 10 stock DC tasks (`ReleaseDriveService`, `ReleaseCheckService`, `SwitchService`, `Scheduler`, `AppSwitcher`, `CameraUiService`, `GuiApp`, `SchdlrGui`, `SchedulerUi`, `AESwitchDial`) with refcounting so nested `Menu → App → Menu → Camera` transitions never double-suspend or leave tasks stuck.
   - Waits for `SWR`/`SWS` release on resume so no stray shutter event fires.
2. **`int (*exec_kphb)(const char *path, int *exit_code_out)`**
   - Loads any `.kphb` file from SD, runs it (in its own task with an event-flag join so the Menu waits cleanly until the app exits), frees its stack/heap, and returns control to the Launcher Menu.
3. **Solving L1 I-Cache Invalidation for Multi-App Reloads (Critical on Real Cortex-A9!):**
   - Loading *two* different fixed-address apps at `0x48000000` in the same boot without `ICIALLU` risks stale Cortex-A9 L1 I-cache lines.
   - **Approach A (Immediate, zero kernel tricks):** Compile new apps as PIC (`load_addr == 0`, allocated from Pool 0) OR assign distinct fixed 4 MB slots in the 423 MB free zone (`0x48000000` Doom, `0x48400000` Menu, `0x48800000` App slot, etc.).
   - **Approach B (Universal — works even when relaunching the same slot):** The live SVC dispatch table at `0x01004240` lives in writable + executable SRAM (`0x01000000`, `AP=3, XN=0`). We can install a 4-instruction `ICIALLU` stub (`mcr p15, 0, r0, c7, c5, 0; dsb; isb; movs pc, lr`) into an unused SVC slot (`svc #22`) and call it inside `api->icache_invalidate()`, verified first on real QEMU Cortex-A9.
4. **`uint32_t (*fw_rw_base)(void)`**
   - Exposes the verified live MMU L1 `0xB0000000 → PA 0x40000000` RW window (with `0xC0000000` fallback on L2) so both `patcher.kphb` and the Launcher's **Live Mods** tab share one implementation.
5. **Clean Resource Teardown on App Exit:**
   - Track open `FILE*` handles in `kp_libc.c` and `fclose()` all of them in `kp_doom_exit()` so `DOOM1.WAD` is never left open when returning to the camera.
   - Ensure Doom (and all future apps) check `g_main_was_on && !key_is_down(KPHB_KEY_MAIN)` so flipping the power switch OFF always exits cleanly and lets the camera power down normally.

---

## 5. Launcher UI Design (`mods/assets/kphb/menu.c`)

- **Size & footprint:** Single freestanding C file + embedded 8×16 ASCII bitmap font (~4 KB) → `< 15 KB` `.kphb` binary, compiled with `-mfloat-abi=soft` (zero VFP).
- **Resolution:** Native `720×480` RGBA8888 on Pool-0 buffer (`api->dcache_clean` via PL310 Clean-only `0x4031246C`).
- **Controls inside Menu:**
  - `↑ / ↓` — move selection
  - `← / →` — switch tab or adjust numeric value (e.g. zebra threshold `235`, AF speed `1250`)
  - `OK` — launch app / toggle mod / apply & save `MODS.INI`
  - `MENU` or `ERASE` — close menu and resume normal camera
- **Built-in tabs (MVP):**
  1. **Apps** — parsed from `C:\KPHB\APPS.INI` (`Doom`, `Hello`, future apps).
  2. **Mods** — live toggles & sliders for `MODS.INI` (`bitrate_factor_pct`, `no_25min_limit`, `zebra_high`, `zebra_low`, `movie_af_speed`, `movie_af_wobble_pct`, `debug_banner`); saves back to `C:\KPHB\MODS.INI` and patches RAM live via `0xB0000000`!
  3. **Tools / SysInfo** — real-time switch/dial visualizer (`0x41300020`, great for testing buttons & dials!), board/chip version, uptime, and one-click NAND/LOWRAM backup trigger.

---

## 6. Roadmap & Phased Rollout

### Phase 1 — Resident Launcher MVP (1–2 sessions)
- [x] Upgrade `loader.c` / `kphb_api.h` to API v2: add `camera_pause()`, `exec_kphb()`, `fw_rw_base()`, and boot chain (`run_stage4_dump()` → sync `PATCHER.KPHB` → async `MENU.KPHB`, keeping `AUTOEXEC.BIN` fallback for existing tests).
- [x] Fix `kp_libc.c` to close all open `FILE*` handles on `kp_doom_exit()`, and update `doomgeneric_kp.c` to use `api->camera_pause()` (and return cleanly to Launcher instead of orphaned task when launched from Menu).
- [x] Write `mods/assets/kphb/menu.c` (hotkey daemon `GREEN + INFO`, embedded 8×16 font, Apps tab from `APPS.INI`, SysInfo/key-tester tab).
- [x] Update `tools/zeroflash_sd.py` with `--mode launcher` (stages `PATCHER.KPHB`, `MODS.INI`, `MENU.KPHB`, `APPS.INI`, `APPS/DOOM.KPHB`, `APPS/HELLO.KPHB`) and wire into `./kp card`.
- [x] Add `tests/test_qemu_launcher.py` (QEMU MTTCG: boot → normal camera Mode 1 → `GREEN+INFO` opens menu → `OK` launches Doom → `ERASE` returns to menu → `MENU` returns to stock camera → `MENU` opens Pentax Mode 74).
- [ ] Live test on physical Pentax KP.
- [x] Choose a menu hotkey the stock GUI ignores: AF mode button + INFO beside GREEN + INFO (decision #50; to be checked on the KP). Before: INFO of GREEN+INFO opens the control panel (mode 28) before the menu pauses the GUI, so the camera returns there (since 2026-12-23 the launcher closes that panel with MENU when it closes itself, so the camera is back where it was; not before a script, which presses MENU itself)
- [ ] Add `fw_rw_base()` to the API (moved out of phase 1: the patcher keeps its own 0xB0000000 window until the Mods tab needs it)

**File names (2026-12-23):** on the card the apps are `.KPH`, not `.KPHB`: on a FAT32 card the KP opens only 8.3 names (GitHub issue #2). The loader tries `X.KPH` first, then `X.KPHB`, so `APPS.INI` and older cards keep working. New files on the card need 8.3 names too.

**Phase 1 as built (2026-11-26):** loader API v2 = `camera_pause(pause)` (nested, waits for shutter release) and
`exec_kphb(path)` (0 ok, -1 busy, -2 bad file, -3 slot held other code this boot); no exit code. Apps had fixed slots
(`build.py` `SLOTS`: Doom 0x48000000, Hello 0x48800000, Menu 0x48A00000, Patcher 0x48C00000, loader 0x48F00000) and the
loader refuses a slot that held different code in this power cycle (no ICIALLU from user mode), so no I-cache trick is
needed yet. Since 2026-11-27 the slots are only link addresses: the firmware's pool hands them out too (movie buffers
overwrote MENU on the KP), so every app and the loader itself are relocated into pool blocks kept for the power cycle
(`docs/stage4-stage6.md`, "Relocated modules"). Boot: dump -> PATCHER.KPHB if MODS.INI -> MENU.KPHB, else AUTOEXEC.BIN. Doom frees its heap and closes
its files on exit (`kp_libc_cleanup`). Card: `./kp card SD --mode launcher [--mods]`; emulator: `./kp app launcher`.
**`camera_paused()` (2026-12-23):** a background app asks this before it uses keys or the shutter (`gui_paused` in `kphb_lens.h`).
Before, it asked with `camera_pause(1)` and `(0)`, which stopped the ten tasks, the shutter's among them, several times a second.
Apps still do that on a card with an older loader.

**`camera_pause(1)` stops nobody who holds a lock (2026-12-23, QEMU):** the ten tasks were suspended wherever they were. When RAW
opened the focus keys of Fine Focus and Stack, `ReleaseCheckService` was still handling that key and held the mutex `AESwitchDial`:
`AEFlashDataAssist` waited for it, `FocusService` for that one, and the app's lens move never came back. The launcher could be hit
the same way. Now the loader looks at the tasks' states and at who holds each mutex (`ref_tsk`, `ref_mtx`), and if a stopped task
was at work or holds one, it lets all of them go on for 5 ms and tries again, 100 times at most. The log line has the number of tries.

**Scripts tab (2026-12-23, `menu.c`):** lists `C:\script\*.TTL` (8.3 names, at most 20 files of 4 KB). OK checks the whole
file first; one bad line and nothing runs (the tab shows `refused, line N: ...`; `STARTUP.TTL` itself is always refused).
Then the menu closes and a task of its own runs the lines beside the camera: `camctl_*` commands wait without a timeout
for tasks that the open menu keeps suspended, so inside the menu they would hang. If the menu is opened meanwhile, the
script waits before its next line; OK on the tab stops it, and so does the power switch. The tab shows how the last
script ended, not what its commands print. A command that never returns blocks the tab until a power cycle, not the menu
or the camera.

- Statements: `sendln "command"` (or `'...'`), `mpause MS` (at most 99999), `;` comments. No other TTL.
- Commands: they must pass the agent's filter (`kphb_shell.h`) and be on a short list: `camctl_drivefocus`,
  `camctl_rlvaf`, `camctl_rlvmag`, `SW_sws`, `SW_swr`, `SW_menu`. Not `rlsdrv_rls` (decision #43).
- `SW_x 0` holds a key down, `1` is up, `255` gives it back to the hardware; leave 50 ms between them. All three keys are
  released when the script ends. While a script holds `SW_sws` or `SW_swr` the menu does not open: stop it with the power switch. GREEN+INFO leaves the camera in its control panel, so a live-view script presses MENU first:

```
; two focus steps in live view
mpause 500
sendln "SW_menu 0"
mpause 150
sendln "SW_menu 1"
mpause 50
sendln "SW_menu 255"
mpause 2500
sendln "camctl_drivefocus 600"
mpause 500
sendln "camctl_drivefocus 600"
```

A picture: `SW_sws 0`, `mpause 1500`, `SW_swr 0`, `mpause 300`.

Adding an app = copy the `.kphb` to `C:\KPHB\APPS\` and add `[Name]` / `bin=` / `desc=` to `APPS.INI`; the order of
the sections is the order in the menu.

### Phase 2 — Live Mods Editor + Multi-Launch I-Cache Safety
- [ ] Verify `ICIALLU` (`svc` stub in SRAM `0x01004240` or PIC Pool-0 dynamic loading) on QEMU Cortex-A9 so multiple apps can be launched/closed repeatedly in one power cycle without rebooting.
- [x] Add **Mods tab** to `menu.c` (edit & save `MODS.INI` on camera; applied at the next start)
- [x] Apply Mods-tab changes live without a restart (`docs/mods.md` "Live switching")
- [ ] Investigate `DebugMode` banner timing/source (check `0x40e31370` on fast boot without `DUMP.REQ`, and check `0x40e31754` / status-screen redraw if needed).

### Phase 3 — Audio & Future Apps
- [x] **Doom sound** (built, `mods/assets/kphb/doom/kp_sound.c`; gaps on the KP are an open handoff task): Reverse-engineer `AudioService` (`0x408d63d8` / `0x408d6588`, already seen in `Scheduler::Create`) / speaker PCM DMA so Doom & emulators get real sound through the camera speaker.
- [ ] **Retro emulators:** CHIP-8 / Game Boy (`Peanut-GB`, single-header pure C!) / NES — all integer-only, tiny memory, great fit for the KP's D-pad + rear buttons.
- [ ] **Magic-Lantern-style photo tools:**
  - Advanced intervalometer / astro bulb timer / exposure bracketing
  - Live-view overlays (focus peaking, false color, histogram/waveform from LiveView YUV ring buffer)
  - Directory browser (hook `FileSystemService` `FindFirst`/`FindNext` so dropping any `.kphb` into `C:\KPHB\APPS\` auto-appears without editing `APPS.INI`).

---

## 7. Non-Negotiable Safety Guardrails (Apply to Every Phase)

1. **100% Zero-Flash default:** All features run from SD via `C:\script\startup.ttl` on stock fw 1.31. Never require NAND flashing.
2. **Zero VFP (`-mfloat-abi=soft`):** Verify `VFP_COUNT=0` in build scripts for every `.kphb` binary.
3. **Never write to `0xC0000000` on real silicon:** Always go through the MMU L1 `0xB0000000` window (`api->fw_rw_base()`).
4. **Always test in QEMU MTTCG before real camera:** Every launcher transition (`Camera → Menu → App → Menu → Camera`, plus `SWR`/`MENU` isolation and power-off exit) must have an automated QEMU acceptance test.
5. **Power switch always wins:** Both the Menu and every launched app must exit cleanly and call `camera_pause(0)` whenever `!key_is_down(KPHB_KEY_MAIN)`.
