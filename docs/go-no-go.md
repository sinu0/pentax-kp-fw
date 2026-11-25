# Pre-Flash Go/No-Go Checklist & Verified Mod Bundles (fw 1.31)

**Rule (decisions #5, #24):** Nothing is ever flashed to a camera automatically. Flashing is always a manual owner action using Ricoh's official update procedure (`fwdc232b.bin` on the root of a fresh FAT32 card, hold `MENU` while switching on).

---

## 1. Verified Mod Bundles (`tools/kpmod.py`)

All three bundles below were built from stock `download/fwdc232b.bin` (sha256 `6c3cb030...734bb3`), checked with `pfw.check`, verified against the camera's own updater validation routine (`0x405f6ae4`), diff-verified against the manifest, and tested with every mod's `verify(emu)` (`tests/test_kpmod.py`, `tests/test_soc_dump.py`, `tests/test_soc_homebrew.py`):

| Bundle | Mods included | Patch ranges | RELC blocks reused / encoded | Verified SHA-256 (fw 1.31) | Recommended stage |
|---|---|---:|---:|---|---|
| **Stage 4 dump-only (FIRST FLASH)** | `dump` | 2 (`0x404aa268` + `0x40ff0000`) | **807 / 811** (4 encoded) | `d63bfef182e24f11e45b0ccbe48fb37755d95ff8a9db9b7fb6bc1de203af09c2` | **First install**: minimal diff, read-only dump + KPHB loader; identical to stock without `C:\DUMP.REQ` / `C:\KPHB\AUTOEXEC.BIN` |
| **Video / AF / Zebra pack** | `bitrate_x1_5`, `no_25min_limit`, `movie_af_speed`, `movie_af_wobble`, `zebra` | 14 | **801 / 811** (10 encoded) | `e328cbd0d6f264ec786a327b0985c59e93806a0f99e8f69d4550b614c535ef9c` | After Stage 4 dump & Stage 5 bootloader verification |
| **CFW all-in-one** | `dump`, `bitrate_x1_5`, `no_25min_limit`, `movie_af_speed`, `movie_af_wobble`, `zebra` | 16 | **797 / 811** (14 encoded) | `69fef818826f6c8c249b06764ae4d5ffe1eeeef439c6a89562b9a9d93b6af6bf` | After Stage 4 dump & Stage 5 bootloader verification |

Build commands (output always verified before writing):
```sh
# 1. Stage 4 read-only dump + KPHB loader (recommended first flash)
.venv/bin/python -I tools/kpmod.py build dump --out /tmp/fwdc232b_stage4_dump.bin
.venv/bin/python -I tools/kpmod.py verify /tmp/fwdc232b_stage4_dump.bin

# 2. Video + Movie AF + Zebra bundle
.venv/bin/python -I tools/kpmod.py build bitrate_x1_5 no_25min_limit movie_af_speed movie_af_wobble zebra --out /tmp/fwdc232b_video_af_zebra.bin

# 3. All-in-one CFW bundle (loader + video/AF/zebra)
.venv/bin/python -I tools/kpmod.py build dump bitrate_x1_5 no_25min_limit movie_af_speed movie_af_wobble zebra --out /tmp/fwdc232b_cfw_all.bin
```

All three bundles leave the first ~199 RELC blocks (SD Writer, CC image, DC reset, `main`, button check, RTOS kernel) **100% byte-identical** to stock fw 1.31.

> **Recommended runtime workflow (no second flash needed):** once **Stage 4 dump-only (`dump`)** is flashed once, copy `mods/assets/kphb/patcher.kphb` to `C:\KPHB\AUTOEXEC.BIN` and configure `C:\KPHB\MODS.INI` on the SD card to toggle bitrate (`bitrate_factor_pct`), 25-minute limit (`no_25min_limit`), dual-band zebra (`zebra_high`, `zebra_low`), movie AF speed/wobble (`movie_af_speed`, `movie_af_wobble_pct`), and arbitrary `patch32`/`patch16` Q7 AF-C parameters dynamically at boot without ever re-flashing NAND. Removing the SD card (or renaming `MODS.INI`) instantly reverts the camera to 100% stock behaviour.

---

## 2. Go / No-Go Checklist Before First Flash (Stage 4: `dump` only)

Every item below must be **YES** (owner decides):

### Emulator & build gates (already verified in repo)
- [x] **Stage 1 (SD Writer):** `tests/test_soc_sdwriter.py` passes — SD Writer writes NAND cleanly and `rom_nand_boot` boots to Mode 1.
- [x] **Stage 2 (Physical trigger — emulator):** `tests/test_soc_sdwriter_entry.py` passes; no-card SD Writer hangs safely before `FUN_400012c8`.
- [x] **Stage 4 (Dump mod — L2 + QEMU):** `tests/test_soc_dump.py` and `tests/test_qemu_dump.py` (MTTCG + icount) pass — raw NAND blocks 0..4, `LOWRAM.BIN`, `INFO.TXT` match; without `C:\DUMP.REQ` and without SD card, boot matches stock.
- [x] **Stage 6 (KPHB loader & runtime patcher — L2 + QEMU):** `tests/test_soc_homebrew.py`, `tests/test_qemu_homebrew.py` (`hello.kphb` + Doom), and `tests/test_qemu_patcher.py` (18 runtime patches via `0xC0000000` RW alias) all pass cleanly.
- [x] **Early blocks untouched:** `mods/dump.py` reuses 807/811 Pentax RELC blocks; first stream blocks (SD Writer + DC reset + `main`) are byte-identical to stock.
- [x] **Read-only guarantee:** `mods/dump.py` never writes to NAND, never alters `subcpu.bin`, and does nothing when `C:\DUMP.REQ` and `C:\KPHB\AUTOEXEC.BIN` are absent.
- [x] **`kpmod.py verify` green** on the exact file and SHA-256 recorded (`d63bfef182e24f11e45b0ccbe48fb37755d95ff8a9db9b7fb6bc1de203af09c2`).

### Owner / hardware gates (on the real Pentax KP)
- [ ] **Stage 2 read-only button check (NO SD card!):** remove SD card, hold **Shutter full press + AF/AE-L** while switching ON — test once with card door **open** and once **closed**. Record whether the green card-access LED blinks **twice** (confirms SD Writer entry and P9.1 polarity; remove battery to exit). *Never insert an SD card with `NAND.PAR`/`DATA.BIN` during this test.*
- [ ] **Stock fw 1.31 recovery copy ready:** official `download/fwdc232b.bin` (sha256 `6c3cb030...734bb3`) saved on host and ready to copy onto the SD card to re-flash stock right after the dump.
- [ ] **Power & media:** battery charged to 100% (or AC adapter), fresh FAT32-formatted SD card with **only** `fwdc232b.bin` during the update step (no `DUMP.REQ`, no `KPHB/` yet), SHA-256 verified **on the SD card** after copying (`sha256sum /mnt/sd/fwdc232b.bin`).
- [ ] **Explicit owner approval:** owner understands the remaining unverified risk (Stage 5 risk register: real hardware RELC decoder on the 4 re-encoded late blocks + unseen first-stage loader behaviour) and explicitly chooses to proceed.

---

## 3. Post-Flash Dump & Recovery-Card Procedure (Stage 4 -> Stage 5)

1. After flashing `stage4_dump_only` (`fwdc232b.bin`) via normal MENU+Power update and confirming the camera boots normally to the stock shooting screen:
2. Remove `fwdc232b.bin` from the card and create an empty file **`C:\DUMP.REQ`** on the SD card root.
3. Insert the card and switch the camera ON. The hook dumps `NAND_B0.BIN` (128 KiB), `NAND_STM.BIN` (16.25 MiB), `LOWRAM.BIN` (32 KiB), `BOOTROM.BIN` (if mapped), and `INFO.TXT` to **`C:\DUMP\`**, then boots normally to the status screen.
4. Power off, copy `C:\DUMP\` to the PC, and run:
   ```sh
   .venv/bin/python -I tools/analyze_dump.py /path/to/DUMP --build-recovery /path/to/RECOVERY_CARD
   ```
5. Review the analyzer output (real `SDRAM.PAR`/`NAND.PAR` values, Hypothesis A vs B on the page 1 SRAM LUT, first-stage loader disassembly, and `BOOTROM.BIN`). Keep the verified recovery files (`SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`, `SHA256SUMS.txt`) archived before installing any further mod bundle (`video_af_zebra` or `cfw_all_in_one`).
