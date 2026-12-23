# Stage 4 (Read-Only Dump Mod) & Stage 6 (Homebrew Loader + Doom) — fw 1.31

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. The same checks on QEMU: `tests/test_qemu_dump.py`, `test_qemu_homebrew.py`.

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
- **Movie REC start (QEMU, 2026-11-27, `tools/qemu_pool_probe.py`):** movie standby allocates the same IMAGE blocks as live view (lowest `0x5F422C00`). A REC start adds three blocks from `AllocateMovieBuffer` (callers `0x4054DBFC` 52.9 MB at `0x5BF43000`, `0x4054DC40` 3.0 MB, `0x4054DD04` 0.35 MB) and the codec unit data from `MovieService::CreateUnitData` (2 × 2.4 MB, caller `0x408E6AD4`, at `0x5B946C00` and lowest `0x5B6E9800`). Re-run 2026-11-28 with the fixed probe (the first run used the buggy one with stale duplicate lines): lowest address, block addresses, sizes and callers are all unchanged; only the codec-data caller was added. So a REC start reaches down to **`0x5B6E9800`**, still ~299 MB above the KPHB slots' end `0x49C00000`. Limit: the encoder does not run in QEMU yet (no `StartH264Encode`), the default movie size was used, and later allocations during a long recording are not seen.
- **Past the codec boot (QEMU, 2026-11-30, `tools/qemu_movie_af_probe.py`, `CODEC=1`):** gdb returns at once from `BootH264Codec`'s two waits for MovieService flag 0x200 (`EventFlag::WaitOr_2` 0x40741154 from 0x408e6510 and 0x408e6644: codec booted, encode started), so `StartH264Encode` runs and the GUI's `OnActionRequest(7)` returns (`StartContrastAfMovieRec` follows when mode information field 4 is forced to 2). Same IMAGE-pool blocks as above, lowest still **`0x5B6E9800`**, and **no IMAGE allocation at all in the 9 s after `StartH264Encode`**. Still not the steady state: the codec does nothing, so no frame is encoded and `MovieService::UpdateStream` never runs; a long clip at other sizes needs the codec model (`docs/movie-qemu-plan.md` S1 step 3).
- `MemoryPool::Alloc_2` (`0x4073D680`) and `FUN_4073D7D0` (Free) provide safe dynamic allocation from Pool 0 (`pool_idx = 0`) for buffers, stacks, and homebrew heaps.
- **Live view after movie overwrites the KPHB slots (QEMU, 2026-11-27):** the free-RAM proof above is wrong for LV → movie → LV. Leaving movie standby for live view, `IMAGE` (Pool 0, `MemoryPool::Alloc_2` 0x4073d680) hands out blocks all the way down: 3 × 4 MB at `0x47a09400..0x485fd410` (caller `0x4054d678`), many 16 KB blocks at `0x4847e400..`, single 4 MB blocks up to `0x49deb000` (caller `0x4054d538`) and a 57 MB block at `0x450dfc00` (caller `0x406f0cc4`). So Pool 0 manages `0x44CC0000..` and the fixed KPHB slots `0x48000000..0x49C00000` are not reserved. With any resident module loaded (AGENT or MENU alone is enough) the camera then takes a Data Abort and hangs; the dump shows the sleeping module task's context (`Last Running Task` 128/129), and the faulting PC and address change from run to run. Without modules the same lever sequence runs on. Repro: launcher card, `hold live`, then `release live` + `hold movie`, then `release movie` + `hold live` (icount, deterministic). **The real KP does not (2026-11-27):** with AGENT and MENU resident, 4 cycles of LV -> movie -> LV through agent lever holds left both modules' code and MENU's `api` pointer unchanged in RAM (read back with `./kp usb peek`), and the camera returned to live view and the status screen. So the low allocations are an emulator fault, most likely movie blocks that QEMU's stubbed movie path never frees; the fixed slots are still not reserved, so heavy pool use could reach them on the camera too. **It does on the KP too (2026-11-27):** in movie standby, opening the KPHB menu (GREEN+INFO) crashed the menu task twice (prefetch abort at 0, then a data abort reported on a `beq`). Read back: the firmware writes an image (256 bytes per row, pitch 1920 = 0x780, luma-like) over at least `0x489fac80..0x48c0xxxx`, so MENU's code (0x48A00000) and the patcher's image (0x48C00000) hold picture stripes; AGENT (0x48D00000) and the loader (0x48F00000) were intact. The 4-cycle check above passed only because nothing ran MENU code while in movie mode. The fixed slots must be reserved or the apps loaded into memory the firmware hands out.
- **No emulator leak behind the low allocations (QEMU, 2026-11-28):** a gdb tap on `MemoryPool::Alloc_2` pool 0 and its free `FUN_4073d7d0`, plus the pool's free list read at each step, over status -> LV -> movie -> LV -> movie -> LV: the free total is the same in every LV and movie standby step (611756032 bytes stock, 591602688 with the launcher card), and the blocks tracked from the first LV stay at 262 MB (peak 272 MB in a transition). So nothing in the stubbed movie path keeps a block. The walk down is the firmware's pool policy: `pget_mpl` is first fit over an address-ordered free list and carves from the top of the block it picks, so once a transition frees a high range while a lower block is still held, the next buffers (LV/movie YCC buffers `FUN_4054d118`, 3-15 MB; capture buffers `FUN_406f0d24` -> `FUN_406f0c94`, 3 x 51-56 MB, retried every 10 ms until they fit) go below the lowest held block. With the QEMU lever (`q.hold`) the frees come in an order that merges the pool again (lowest stays 0x5F422C00, `tests/test_qemu_pool_cycles.py`); with the agent's `release live` + `hold movie` the movie YCC buffers land at 0x46984000..0x4995a800 (a 4 MB `0x4054d538` block at 0x48969800, the stripes MENU saw on the KP) and the next LV at 0x473F5400. That matches the KP's movie-standby overwrite above, so the earlier "emulator fault" reading is wrong; relocating the apps into pool blocks (next item) is the fix. Probe: `tools/qemu_pool_probe.py` (now also logs frees; its old one-shot return breakpoints were never deleted and printed stale duplicate lines).
- **Relocated modules (2026-11-27):** a µITRON variable pool (`pget_mpl`) cannot be asked for an address, so the slots cannot be reserved; the apps go into pool blocks instead. `build.py` links each app at its old slot address with `--emit-relocs` and appends a table to the `.kphb` (`KPHB_FLAG_RELOC`: per place the image offset and the kind: 32-bit address, Thumb MOVT, ARM MOVT); it links a second time 0x01230000 higher and checks that the table turns one image into the other. The loader takes a 64 KB-aligned pool block, so a move changes only absolute words and MOVT high halves. The RAM loader does the same to itself first: `kphb_ram_entry` copies the image `SYS_rcftb` put at 0x48F00000 into a pool block with the table at `__kphb_end` and runs on from there. Blocks are never freed: an app gets its earlier block again (by name and size, from the module table), so an address never holds other code within a power cycle (I-cache). The loader's shared words (`api->shared`) hold the crash mark (was 0x48FFFFE0) and the module table (name, base, image + bss bytes), which the agent prints with `kphb`. QEMU: loader 0x72A00000, AGENT 0x729D0000, MENU 0x729B0000 (`tests/test_qemu_kphb_reloc.py`). The QEMU hostlink mark at 0x48FFFFF0 stays: the agent only reads it.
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
- `LOWRAM.BIN` (32 KB): `0x01000000` (live MMU L1 page table + exception vectors & trampolines), copied via CPU into a DRAM Pool-0 bounce buffer before `file_write` (real-hardware finding: SDHCI DMA cannot read on-chip SRAM `0x01000000` directly).
- `INFO.TXT`: `board_ver` (`0x41011B61`), chip mode pins (`0xD0000000`), L1 descriptors for `0x00000000`, `0x12000000`, `0xFFF00000`, and per-file dump status — written **before** any optional Boot ROM probe.
- `BOOTROM.BIN` (64 KB, **opt-in**): safe read of `0xFFFF0000` **only** if `C:\DUMP.REQ` contains `rom` (e.g. `130 rom`) AND its L1 descriptor at `0x01000000` is a mapped section with non-zero AP bits (avoids any External Data Abort risk during the default Stage 4 dump).

Build and verify:
```sh
.venv/bin/python -I mods/assets/kphb/build.py
.venv/bin/python -I tools/kpmod.py build dump --out /tmp/kp_dump.bin
.venv/bin/python -I tests/test_qemu_dump.py
```

---

## 3. Stage 6: KPHB Homebrew Loader, Hello App & Doom

### KPHB v1 binary format (`C:\KPHB\AUTOEXEC.BIN`)
Defined in `mods/assets/kphb/kphb_api.h`:
- 32-byte header: `magic = "KPHB"`, `api_ver = 1`, `load_addr` (e.g. `0x48000000`, or `0` for dynamic Pool-0 allocation), `image_size`, `bss_size`, `entry` (bit 0 = 1 for Thumb), `flags` (`bit 0 = KPHB_FLAG_SYNC`, `0` = launch as µITRON task via `acre_tsk`), `stack_size`.
- Loader reads the image, zeroes `.bss`, runs `api->dcache_clean`, and calls `entry(&g_kphb_api)` (either synchronously or as a new µITRON task with `itskpri = 20`).

### Apps
- **Hello app** (`mods/assets/kphb/hello.c` -> `hello.kphb`, 936 bytes): draws a 720×480 RGBA8888 border + RGB bars on LCD OSD1, writes `C:\KPHB\HELLO.TXT`, exits on `OK` restoring the stock GUI (`tests/test_soc_homebrew.py`, `tests/test_qemu_homebrew.py`).
- **Runtime Mod Patcher** (`mods/assets/kphb/patcher.c` -> `patcher.kphb`, 5409 bytes, `KPHB_FLAG_SYNC`, pure integer / no VFP so it is safe inside `Scheduler` where `FPEXC.EN = 0`):
  - Uses the **hardware non-cacheable RW DRAM alias** at `0xC0000000..0xC1000000` (verified in live QEMU `LOWRAM.BIN` MMU L1 table: `VA 0x40300000` is `AP=6` RO cached, while `VA 0xC0300000` is `AP=3` USR RW, `CB=0` non-cacheable, aliased to `0x40000000` DRAM in both real M-7M hardware and `qemu/hw/arm/kp.c`), followed by `svc #13` (L1 D-cache clean+invalidate range) + `FUN_4031246C` (PL310 L2 clean+invalidate all) + `dsb; isb`.
  - Runs synchronously at boot (`0x404AA268`) **before** GUI, Live View, Movie, or AF start, reads `C:\KPHB\MODS.INI`, verifies every expected original word before writing, logs every patch to UART and `C:\KPHB\PATCHER.LOG`, and returns to stock boot — **zero firmware re-flashing needed** after flashing `mods/dump.py` once!
  - Supported `C:\KPHB\MODS.INI` keys:
    - `bitrate_factor_pct=100..200` (e.g. `150` -> 31.5 / 21 / 12 Mbit/s at `0x409AAA2C`/`0x409AAA18`/`0x409AAA24`)
    - `no_25min_limit=1` (lifts 1500 s clip cap `150000000` -> `0x7FFFFFFF` at `0x408E7524`/`0x408E910C`)
    - `zebra_high=1..255` (highlights blink red, stock 254; patches `0x4052255C` & `0x40527260`)
    - `zebra_low=0..254` (shadows blink yellow, stock 0=off; patches `0x40522554` & `0x40527258`)
    - `movie_af_speed=400..2500` (pulses/s, stock 800; patches lens speed table `0x40AAA740..0x40AAA760` + defaults `0x406CA02C`/`0x406CA0D4`)
    - `movie_af_wobble_pct=25..150` (% of stock `1275.0f` at `0x4091E7B0`, computed in exact integer IEEE-754 without VFP)
    - `patch32=0xADDR,0xOLD,0xNEW` and `patch16=0xADDR,0xOLD,0xNEW` — generic runtime patching hooks ready for Q7 AF-C thresholds/hold times, custom button bindings, and table tuning directly from SD.
- **Doom** (`mods/assets/kphb/doom/` -> `doom.kphb`, ~290 KB): full `doomgeneric` port (320×200 scaled 2× to 640×400 centered on 720×480 LCD OSD1), freestanding ARMv7-A Thumb-2 (`VFPv3-D16 softfp`) with minimal `kp_libc.c` backed by `kphb_api_t`. Reads `C:\KPHB\DOOM1.WAD` from the SD card.
  - Controls: D-pad (`UP`/`DOWN`/`LEFT`/`RIGHT`) = move/turn, `OK` = Enter, `MENU` = Escape, `INFO`/`GREEN` = Use, Shutter (`SWR`/`SWS`)/`AFSTART` = Fire, `ERASE` = quit cleanly back to stock Pentax GUI.

Build and run:
```sh
.venv/bin/python -I mods/assets/kphb/build.py
.venv/bin/python -I mods/assets/kphb/doom/build_doom.py
.venv/bin/python -I tests/test_qemu_dump.py
.venv/bin/python -I tests/test_qemu_homebrew.py
.venv/bin/python -I tests/test_qemu_patcher.py
```

Captured LCD frames from the level-2 emulator: `docs/img/doom-title.png` (241 colours, title screen) and `docs/img/doom-e1m1.png` (154 colours, E1M1 Hangar after scripted `OK` presses, followed by clean `ERASE` exit back to stock GUI `MENU` mode 74).

---

## 4. QEMU compatibility & verification results (`-M kp`, MTTCG + icount)

The patched firmware (`mods/dump.py`) and KPHB payloads (`hello.kphb`, `patcher.kphb`, `doom.kphb`) run directly on real-time QEMU (`-M kp`) with **no ARM binary changes to `loader.bin`**, using the same memory map (`0x01000000`, `0x40000000`, `0xC0000000`, `0x200C0000`), real Cortex-A9 MMU, GIC, PL310 (`l2x0`), `kp-disp`, `kp-keys`, and `kp-stub-files` (`sdcard=DIR`).

### Verified on QEMU (`tests/test_qemu_dump.py`, `tests/test_qemu_homebrew.py`, `tests/test_qemu_patcher.py`)
- [x] **`C:` host-directory mapping (`sdcard=DIR`) in `qemu/hw/misc/kp-stub-files.c`:** wired (`Session(sdcard=...)` passes `DUMP.REQ`, `KPHB/AUTOEXEC.BIN`, `MODS.INI`, `DOOM1.WAD` and reads back `C:\DUMP\*`, `HELLO.TXT`, `PATCHER.LOG`).
- [x] **`kp-disp` and `kp-keys` wired in `qemu/hw/arm/kp.c`:** `hello.kphb` and `doom.kphb` render to LCD OSD1 (`q.screendump`), respond to `ok` / `erase` / `menu` presses, and restore the stock GUI cleanly.
- [x] **Stage 4 dump on QEMU (`tests/test_qemu_dump.py`):** passes in both **MTTCG** and **icount** modes (`NAND_B0.BIN`, `NAND_STM.BIN`, `LOWRAM.BIN`, `BOOTROM.BIN`, `INFO.TXT`) plus clean stock boot without `DUMP.REQ`.
- [x] **`BOOTROM.BIN` probe & PL310 L2 clean under real QEMU MMU / `l2x0`:** confirmed no Data Abort on `0xFFFF0000`, `LOWRAM.BIN` confirms live MMU L1 entries (`0x40300000 AP=6`, `0xC0300000 AP=3 CB=0`), and `api_dcache_clean()` (`svc #12` + `FUN_403124A0`) / `cache_sync_range()` (`svc #13` + `FUN_4031246C`) complete cleanly without hanging.
- [x] **Stage 6 homebrew & real Doom on QEMU (`tests/test_qemu_homebrew.py`):** `hello.kphb` (OSD1 pixels + `HELLO.TXT` + `OK` exit + `MENU` Mode 74) and real `doom.kphb` + `DOOM1.WAD` (title screen -> scripted `OK` into E1M1 -> `ERASE` exit -> `MENU` Mode 74) pass in real-time MTTCG.
- [x] **Runtime mod patcher on QEMU (`tests/test_qemu_patcher.py`):** caught & fixed a real Cortex-A9 hardware issue (`Scheduler` task ID 116 runs with `FPEXC.EN = 0`, so `KPHB_FLAG_SYNC` apps must not emit VFP instructions — fixed with pure-integer IEEE-754 conversion in `patcher.c`). All 18 runtime patches from `C:\KPHB\MODS.INI` (bitrate x1.5, no 25-min limit, dual-band zebra HIGH+LOW, movie AF speed + wobble, plus generic `patch32`/`patch16`) verified live in QEMU RAM via QMP `xp` with clean boot to Mode 1 and MENU Mode 74.

### Remaining items (for Q5 / real hardware)
- [ ] **Wire raw NAND backing file behind `0x4062D5F8` (`qemu/hw/misc/kp-stub-nand.c` / `kp-nandc.c`, Q5):** currently QEMU's `read_raw` returns erased `0xFF` pages (the Python L2 test `tests/test_soc_dump.py` verifies real `NAND_B0.BIN` / `NAND_STM.BIN` contents byte-for-byte).
- [ ] **L1 I-cache invalidation for future in-place reload (real hardware):** `api_dcache_clean()` cleans L1 D-cache (`svc #12`) and L2 PL310, which is safe for first-time load to unused RAM (`0x48000000`) and for `patcher.kphb` (runs before GUI/Movie/AF code is ever fetched into I-cache). A future multi-app launcher reloading a second `.kphb` into the *same* address without rebooting should allocate a fresh Pool-0 address (PIC) or add a 2-instruction `ICIALLU` SVC.
- [ ] **Interactive real-time Doom check in `kpemu.py qemu view`.**
- [x] **Keep app key presses away from the stock GUI while an app runs.** (Doom suspends the stock UI tasks; loader API v2 `camera_pause`; `tests/test_qemu_launcher.py` checks no mode change and no picture while the menu or an app runs) Seen on QEMU (2026-11-25, GTK window): pressing OK (Enter) in Doom shows the camera's own menu for a few milliseconds before Doom's next frame covers it. The stock DC GUI still receives the same switch-block events as the app. On a real camera this can change settings or switch modes, and Shutter/AF = Fire can make the firmware take real pictures (shutter wear). The loader or the app API must suspend the stock GUI's key handling (and its OSD drawing) for the app's lifetime and restore it on exit; check it on QEMU: no mode change, no `New Mode Id`, no capture while an app runs.

---

## 5. Zero-Flash Entry Point on 100% Stock fw 1.31 (`C:\script\startup.ttl`)

Instead of flashing `mods/dump.py` into NAND, Pentax's own built-in `SCRIPT_EN_MODE` (`Development Menu1` -> `SCRIPT EN MODE <EN>`, or `[SCRIPT_EN_MODE EN]` in `00078380.581`) executes **`C:\script\startup.ttl`** (TeraTerm Language) in the background at every boot while the stock GUI continues normally:

1. `SYS_rcftb C:\KPHB\LOADER.BIN 0x48F00000 0x4000` loads the 4 KiB-padded `mods/assets/kphb/loader_ram.bin` (12288 B, linked at `0x48F00000`) directly into RWX DRAM.
2. `SYS_reg set` writes a 4-word trampoline over the never-called `SYS_mm` shell command (`0x4055D590`) via the non-cacheable RW DRAM alias `0xC055D590`: `svc #10` (Clean+Invalidate ALL L1 D-cache + DSB), `isb`, `ldr pc, [pc, #-4]`, `0x48F00000`.
3. `SYS_reg set 0xF81027BC 4 0x000000FF` + `mpause 20` cleans+invalidates all 8 PL310 L2 ways.
4. `SYS_mm` jumps to `kphb_ram_entry` at `0x48F00000`, which restores the 4 original `SYS_mm` words and runs `run_stage4_dump()` + `run_kphb_loader()`.

Helper & full end-to-end verification (`tests/test_zeroflash.py` — **PASSED** on 100% unmodified stock `main.bin` in L2 + real QEMU Cortex-A9 + PL310, covering Stage 4 dump, 16-patch `patcher.kphb`, `hello.kphb`, and real Doom):
```sh
.venv/bin/python -I tools/zeroflash_sd.py /path/to/SD --enable-script-mode
.venv/bin/python -I tools/zeroflash_sd.py /path/to/SD --mode dump      # or hello / patcher / doom
.venv/bin/python -I tests/test_zeroflash.py
```
