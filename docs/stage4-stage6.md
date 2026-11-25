# Stage 4 (Read-Only Dump Mod) & Stage 6 (Homebrew Loader + Doom) — fw 1.31

All addresses are in `main.bin` (base `0x40000000`). Both stages share **one** firmware patch (`mods/dump.py`) that adds a unified loader + API stub to a late DC block while keeping the first ~199 RELC blocks (SD Writer, CC image, DC reset, `main`, RTOS kernel) **100% byte-identical** to Pentax's stock firmware.

## 1. Firmware memory, cache, and API facts (verified in L2 emulator)

### Executable code cave & hook site
- **Hook site:** `0x404AA268` inside `FUN_404aa170` (`StartupMode : Normal`, right after `SchedulerCardControl::WaitRequest(..., 1, 2)` mounts the SD card `C:` and before GUI starts).
  - Original instruction: `0xEB00DD40` (`bl 0x404e1770`, Developers/Script startup check).
  - Patched instruction: `bl 0x40FF0000` (`kphb_boot_hook`). The hook always calls `0x404e1770` first, and skips payloads if Developers mode was entered (`*(uint8_t *)(order + 4) == 1`).
- **Code cave:** `0x40FF0000` inside the 636 KB zero-filled tail (`0x40F64964..0x41000000`) of the 13 MB read-only executable DC section (`0x40300000..0x41000000`, MMU L1 `XN=0`, `TEX=5`, `CB=1`).
  - Not zeroed by `__scatterload`; zero valid DC pointers reference it.
  - Because `0x40300000..0x41000000` is mapped read-only, `loader.c` uses **zero** `.data`/`.bss` (all state is on the stack or in Pool 0 allocations).
  - `kpmod.py build dump` reuses **807 / 811** Pentax RELC blocks verbatim (only 4 blocks re-encoded).

### RAM & `MemoryPool` layout (`0x41083B50`, 11 pools)
Live inspection (`0x40D9DE18` config table, names at `0x41011F90`) and runtime profiling (`pget_mpl` / `rel_mpl` taps across Idle, Live View, 24 MP Capture, and Playback on 2-core `lens=kaf`) confirm 1 GB of DRAM (`0x40000000..0x80000000`, mapped RWX `XN=0` from `0x41400000` up) divided into 11 REALOS pools:

| Pool | Name | Range | Capacity | Peak delta (LV / Capture / Playback) | Touched range |
|---|---|---|---|---|---|
| 0 | `IMAGE` | `0x44CC0000..0x7FFA0000` | 946.88 MB | **309.88 MB** (LV) / **47.41 MB** (Capture) / 5.27 MB (PB) | `0x5F422C00..0x7FFA0000` |
| 1 | `PPU` | `0x44CA0000..0x44CC0000` | 0.12 MB | 0.01 MB | `0x44CB87F4..0x44CBAAA2` |
| 2 | `IQ` | `0x44BA0000..0x44CA0000` | 1.00 MB | 0.00 MB | — |
| 3 | `FACEDETECT` | `0x447A0000..0x44BA0000` | 4.00 MB | 0.00 MB | — |
| 4 | `CAPTURERECIPE` | `0x43FA0000..0x447A0000` | 8.00 MB | 0.06 MB | `0x4477B000..0x447894D0` |
| 5 | `WLAN` | `0x436A0000..0x43FA0000` | 9.00 MB | 0.00 MB (Wi-Fi off) | — |
| 6 | `USB` | `0x43620000..0x436A0000` | 0.50 MB | 0.00 MB | — |
| 7 | `FILE` | `0x432A0000..0x43620000` | 3.50 MB | 0.10 MB | `0x4346B308..0x434858E8` |
| 8 | `AUDIO` | `0x43220000..0x432A0000` | 0.50 MB | 0.00 MB | — |
| 9 | `NEWOPERATOR` | `0x42A20000..0x43220000` | 8.00 MB | 0.36 MB | `0x42EFC4D4..0x42F635B0` |
| 10 | `SYSTEM` | `0x42920000..0x42A20000` | 1.00 MB | 0.05 MB | `0x42985A00..0x42993A00` |

- **Free-RAM proof:** REALOS allocates `IMAGE` (Pool 0) top-down from `0x7FFA0000`. Even at peak Live View (+309.88 MB) and 24 MP Capture (+47.41 MB), the lowest address ever touched is **`0x5F422C00`**, leaving **`0x44CC0000..0x5F400000` (~423 MB) completely untouched**. Fixed-address KPHB apps at **`0x48000000`** have **~372 MB of headroom** below the firmware's peak working set.
- `MemoryPool::Alloc_2` (`0x4073D680`) and `FUN_4073D7D0` (Free) provide safe dynamic allocation from Pool 0 (`pool_idx = 0`) for buffers, stacks, and homebrew heaps.
- **L1 I-cache note (verified in `main.bin`):** the firmware's 16-entry SVC table (`0x4108EDC0`, `svc #0..#15`) does **not** expose `ICIALLU` (`mcr p15,0,rX,c7,c5,0` exists only in reset/shutdown routines `0x40300020`, `0x40442A20`). Loading once into fresh unused RAM (`0x48000000`) has no stale I-cache lines; a future multi-app launcher reloading without reboot should either allocate a fresh Pool-0 region per launch (PIC) or add a 2-instruction `ICIALLU` SVC in the cave.

### USR-mode cache maintenance (SVC table `0x01004240`, copied from `0x4108EDC0`)
REALOS tasks run in USR mode (direct `mcr p15` faults on real Cortex-A9). Decoded firmware SVCs (`svc 6..21`):
- `svc 8` / `9` / `10`: Invalidate / Clean / Clean+Invalidate all L1 D-cache (by set/way + `dsb`).
- `svc 11` / `12` / `13`: Invalidate / Clean / Clean+Invalidate L1 D-cache range (`r0 = addr`, `r1 = len` + `dsb`).
- `svc 14`: `dsb; dmb`; `svc 15`: CPU ID; `svc 16`: read `TTBR0`; `svc 17/18`: MMU/D-cache off/on; `svc 19`: write `VBAR`.
- L2 cache (PL310 at `0xF8102000`, mapped RW): `FUN_403124A0` cleans all PL310 ways (`+0x7FC`); `FUN_4031246C` cleans+invalidates all ways (`+0x7BC`).
- `api->dcache_clean(addr, len)` invokes `svc 12` + `FUN_403124A0()` + `dsb; isb`.

### Key firmware APIs used by the loader
- **File I/O (`GetFileService` `0x4073F0C0` -> `*(ret + 0x10)` = `FileSystemService*`):**
  - Open `0x40702BF4`, Close `0x40702CE8`, Read `0x40702D74`, Write `0x40702E3C`, Seek `0x40702ED0`, Size `0x40702FE8`, Delete `0x407030E0`, Mkdir `0x40703160`.
- **RTOS tasks (µITRON 4.0):**
  - `acre_tsk` (`0x40326ECC`, `T_CTSK` `{tskatr=2 (TA_ACT), exinf, task, itskpri, stksz, stk}`), `sta_tsk` (`0x40426938`), `dly_tsk` (`0x4046C478`), `ext_tsk` (`0x40316B74`), 1 ms tick counter `*(uint32_t *)0x410120C8`.
- **Raw NAND read:** `FUN_4062D5F8(block, page, count, buf)` (2048-byte pages, 64 pages/block, takes internal NAND semaphore).
- **LCD OSD1 (`0x200C7000`):** 720×480 RGBA8888 (`0xAABBGGRR`, stride `0xB40`). Apps wait for `LCD_OUT_TRG` (`0x200C5100`) & 3 == 3 and `LCD_OUT_FDOEN` (`0x200C5410`) & 1 == 0, save `LCD_OSD1_SA0` (`0x200C7440`), point `SA0` to their own Pool-0 RGBA8888 buffer (latching via `RPGCTL` `0x200C7110 = 1`), and restore the saved `SA0` on exit so the stock GUI resumes untouched.
- **Keys:** live 17-byte CC switch block at `0x41300020`, decoded via the firmware's own switch table at `0x40AA74E0` (8 bytes per ID: `{u32 byte_idx, u32 mask}`, active-low).

---

## 2. Stage 4: Read-only dump mod (`mods/dump.py`)

Triggered **only** when `C:\DUMP.REQ` exists on the SD card (without it, the hook returns immediately and boot is identical to stock). Never writes to NAND.

Dumps to `C:\DUMP\`:
- `NAND_B0.BIN` (128 KB): raw NAND physical block 0 via `0x4062D5F8` (`FUJITSU!` header + camera's real `SDRAM.PAR` + `NAND.PAR` + LUTs).
- `NAND_STM.BIN`: raw NAND physical blocks `1..N` (default `N = 130` = 16.25 MB, covering sram code + compressed main stream slot; `C:\DUMP.REQ` may contain a decimal block count to dump fewer blocks in tests).
- `LOWRAM.BIN` (32 KB): `0x01000000` (live MMU L1 page table + exception vectors & trampolines).
- `BOOTROM.BIN` (64 KB): safe read of `0xFFFF0000` **only** if its L1 descriptor at `0x01000000` is a mapped section with non-zero AP bits (avoids Data Abort on unmapped regions).
- `INFO.TXT`: `board_ver` (`0x41011B61`), chip mode pins (`0xD0000000`), L1 descriptors for `0x00000000`, `0x12000000`, `0xFFF00000`, and per-file dump status.

Build and verify:
```sh
.venv/bin/python -I mods/assets/kphb/build.py
.venv/bin/python -I tools/kpmod.py build dump --out /tmp/kp_dump.bin
.venv/bin/python -I tests/test_soc_dump.py
```

---

## 3. Stage 6: KPHB Homebrew Loader, Hello App & Doom

### KPHB v1 binary format (`C:\KPHB\AUTOEXEC.BIN`)
Defined in `mods/assets/kphb/kphb_api.h`:
- 32-byte header: `magic = "KPHB"`, `api_ver = 1`, `load_addr` (e.g. `0x48000000`, or `0` for dynamic Pool-0 allocation), `image_size`, `bss_size`, `entry` (bit 0 = 1 for Thumb), `flags` (`bit 0 = KPHB_FLAG_SYNC`, `0` = launch as µITRON task via `acre_tsk`), `stack_size`.
- Loader reads the image, zeroes `.bss`, runs `api->dcache_clean`, and calls `entry(&g_kphb_api)` (either synchronously or as a new µITRON task with `itskpri = 20`).

### Apps
- **Hello app** (`mods/assets/kphb/hello.c` -> `hello.kphb`, 936 bytes): draws a 720×480 RGBA8888 border + RGB bars on LCD OSD1, writes `C:\KPHB\HELLO.TXT`, exits on `OK` restoring the stock GUI (`tests/test_soc_homebrew.py`).
- **Doom** (`mods/assets/kphb/doom/` -> `doom.kphb`, ~290 KB): full `doomgeneric` port (320×200 scaled 2× to 640×400 centered on 720×480 LCD OSD1), freestanding ARMv7-A Thumb-2 (`VFPv3-D16 softfp`) with minimal `kp_libc.c` backed by `kphb_api_t`. Reads `C:\KPHB\DOOM1.WAD` from the SD card.
  - Controls: D-pad (`UP`/`DOWN`/`LEFT`/`RIGHT`) = move/turn, `OK` = Enter, `MENU` = Escape, `INFO`/`GREEN` = Use, Shutter (`SWR`/`SWS`)/`AFSTART` = Fire, `ERASE` = quit cleanly back to stock Pentax GUI.

Build and run:
```sh
.venv/bin/python -I mods/assets/kphb/build.py
.venv/bin/python -I mods/assets/kphb/doom/build_doom.py
.venv/bin/python -I tests/test_soc_homebrew.py
```

Captured LCD frames from the level-2 emulator: `docs/img/doom-title.png` (241 colours, title screen) and `docs/img/doom-e1m1.png` (154 colours, E1M1 Hangar after scripted `OK` presses, followed by clean `ERASE` exit back to stock GUI `MENU` mode 74).

---

## 4. QEMU compatibility & items to watch out for

The patched firmware (`mods/dump.py`) and KPHB payloads (`hello.kphb`, `doom.kphb`) need **no ARM binary changes** to run on QEMU (`-M kp`): same memory map (`0x01000000`, `0x40000000`, `0x200C0000`), same `FatFileSystemWrapper` and raw-NAND hook addresses, and full Cortex-A9 + VFPv3-D16 support.

### QEMU-side prerequisites (currently being finished in Q2–Q5)
- [ ] **`C:` host-directory mapping (`sdcard=DIR`) in `qemu/hw/misc/kp-stub-files.c`:** currently `C:` is always an empty temp directory removed on exit. Needs a machine/device property so tests and `qemu view` can pass `DUMP.REQ`, `KPHB/AUTOEXEC.BIN`, `DOOM1.WAD` and read back `C:\DUMP\*`.
- [ ] **Wire `kp-disp` and `kp-keys` in `qemu/hw/arm/kp.c` (`kp_init`):** both devices already exist (`kp-disp.c`, `kp-keys.c`), but until wired into `kp.c` (Q2/Q3), KPHB apps will not see active LCD output (`LCD_OUT_TRG == 3`, `LCD_OUT_FDOEN == 0`) or button presses.
- [ ] **Wire raw NAND backing file behind `0x4062D5F8` (`qemu/hw/misc/kp-stub-nand.c` / `kp-nandc.c`, Q5):** currently `read_raw` returns erased `0xFF` pages. Dump mod runs without it, but `NAND_B0.BIN` / `NAND_STM.BIN` will be all `0xFF` until wired.

### Loader / runtime checks on first QEMU run (and before real hardware)
- [ ] **`BOOTROM.BIN` probe under real QEMU MMU (`loader.c`):** verify that the L1 descriptor check (`0x01000000`) cleanly skips `0xFFFF0000` / `0x00000000` on QEMU without taking a Data Abort (since `kp.c` maps no memory there).
- [ ] **PL310 L2 clean (`FUN_403124A0`) against QEMU `l2x0`:** verify `api_dcache_clean()` (`svc #12` + `FUN_403124A0`) completes cleanly against QEMU's `l2x0` model (doesn't spin on sync/way-clean status bits).
- [ ] **L1 I-cache invalidation for future in-place reload (real hardware):** `api_dcache_clean()` currently cleans L1 D-cache (`svc #12`) and L2 PL310, which is safe for QEMU TCG (tracks code writes automatically) and for a first-time load to unused RAM (`0x48000000`) on real Cortex-A9. If a future launcher reloads a second `.kphb` into the *same* address without rebooting, check whether a firmware SVC exposes `ICIALLU` (USR mode cannot execute `mcr p15` directly).
- [ ] **Run `tests/test_soc_dump.py` and `tests/test_soc_homebrew.py` on QEMU (Q6):** plus verify interactive real-time Doom in `kpemu.py qemu view`.
