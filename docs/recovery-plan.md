# Recovery path plan (decision #24)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. On QEMU: `kp-nandc.c`, `kp-romboot.c`, `kp-stub-rx113.c` in `qemu/hw/misc/`, and `tests/test_qemu_sdwriter.py`, `test_qemu_sdwriter_entry.py`, `test_qemu_dump.py`, `test_qemu_homebrew.py`.

Goal: before anything is installed on the real camera, have a verified way to bring back a KP that does not start. Then use the same mechanism for homebrew code (decision #26).

Nothing in this plan is installed on the camera without the owner's explicit approval. Every stage ends in the emulator, never on the camera, except where a stage says "owner, on the camera" and that step is read-only.

## What a first look at the SD Writer code already shows (2026-11-25)

A short sample of the Ghidra output (`unpacked/decomp/_unnamed/40000000/`, 190 functions) changes the picture in four ways. Each needs confirming in stage 1.

**Stage 1 steps 1–4 are done; `docs/sdwriter.md` has the result and corrects this list.** `SDRAM.PAR` is not applied, only stored in NAND block 0 page 0. `DATA.BIN` is sdram code first, sram code last. Both the SD Writer and the updater start at physical block 1; the LUTs in block 0 say where the code is. A no-card run never reaches `FUN_400012c8`, but with a card one error does not stop the write.

- **The SD Writer is a full factory NAND writer, including the first-stage loader.** Its main flow is `FUN_40006adc`:
  1. It reads a mode value `[0xd0000000] & 7` into `0x40016af8` and only continues when it is 0 or 4 (else error 9).
  2. It starts the SD card (`FUN_40002d84`, error `0xfff20003` makes it retry on the other bus), then reads `SDRAM.PAR` into `0x40016b60` and applies it (`FUN_4000088c`). The name suggests DRAM controller settings.
  3. It reads the FAT boot sector and FAT (`FUN_40002ce4`; byte +0x16 == 2 picks a FAT32-like branch).
  4. It reads `NAND.PAR` and parses it (`FUN_400016f4`, error 7). The parsed data lands near `0x40012500`; `+0x80` is a size, `+0x78` a parameter used later.
  5. It reads `DATA.BIN` to `0x40d20000` (error 5). The first `[0x40012500+0x80]` bytes and the rest are handled separately.
  6. `FUN_400012c8` writes "sram code" from **NAND block 1**, at most 0x80000 bytes, then "sdram code", at most 16 MB, in the blocks after it. It builds a block table ("make lut"), writes the table ("write lut", `FUN_40001024`) and prints "complete".
  7. Errors go to `FUN_40000b54(index)`, which prints `Error occur! Index : 0x%x`. Success makes it blink 50 times.
- **"sram code" is very likely the first-stage loader** that we have never seen (refuted by the stage 4 dump: on the camera it is four stream chunks; see "The real block 0"). The "sdram code" is the main stream. So a correct `DATA.BIN` would restore both, and the dump in stage 4 is what makes such a `DATA.BIN` possible.
- **The user updater also writes the main stream "into blocks 1..0xbe"** (`docs/fw-format.md`). Both cannot start at physical block 1, so one of the two counts blocks through the table (LUT). This has to be settled before we trust either one.
- **The SD Writer is inside `main.bin`.** It can only start when the first-stage loader and the start of the main stream decode and run. A broken first-stage loader or a broken first stream block cannot be fixed this way. Only the ROM path in stage 3 could do that. Rule for every mod from now on: **leave the first stream blocks (SD Writer + DC reset code + `main` with its button check) byte-identical to Pentax's**, which the packer already does for unchanged blocks (decision #18).

## Stage 1: SD Writer in the emulator

**Goal.** Know exactly what the SD Writer reads and writes. Run it in the emulator against a model NAND, then boot the emulator from that NAND.

**Method.**
1. Run `soc run --set boot_pins=0 --set uart=- --set sdcard=DIR` with an empty card. Log which file it asks for first and which error index it reaches.
2. Decode the three file formats from the readers:
   - `FUN_40007724`: read a whole file by its 8.3 name;
   - `FUN_40007048`: read with a size out, using a work buffer at `0x40500000..0x40900000`;
   - `FUN_4000088c`: how `SDRAM.PAR` is applied;
   - `FUN_400016f4`: how `NAND.PAR` is parsed;
   - the split of `DATA.BIN` at `+0x80` of the parsed header.
3. Decode what is written where:
   - `FUN_40000e68(start block, count, table, source)`: the block writer and its bad-block skipping;
   - the LUT format and the block that holds it (`FUN_40001024`);
   - the block 0 boot parameters (header+0xc0 in the factory updater path).
4. Compare with the user updater's NAND write (`0x405f5a98`, `0x405f5c08`) to settle the "block 1" question.
5. Add a raw-NAND model: one host file of blocks × pages × (2048 + spare). The SD Writer path and the firmware's raw read (`0x4062D5F8`, today stubbed as erased in `emu/soc/stubs/nand.py`) both go through it. Model the controller at `0x32800000` only as far as the SD Writer's own driver needs; it does not use the firmware's `CNandFlashDriver`.
6. Build the files:
   - `SDRAM.PAR` and `NAND.PAR`: look for their contents as tables in `main.bin` or in the factory paths of the updater (types 0, 1, 3, 4 in `docs/fw-format.md`); otherwise write them from the decoded layouts;
   - `DATA.BIN`: sram code + the main stream taken from `download/fwdc232b.bin` with `tools/pfw.py`;
   - the sram code part stays a placeholder until the stage 4 dump.
7. Write a small "NAND boot" in the emulator: it reads the LUT and the sdram code back from the model NAND, decodes the RELC stream into `0x40000000` and starts the normal level-2 boot. **Corrected:** the sram code does not look like a first-stage loader, so this step models the boot ROM (`emu/kp/nand.py`), which reads block 0 and the tables itself. It is our model of an unseen ROM.

**Files and tools.** `emu/soc/stubs/nand.py`, a new `emu/soc/devices/nandc.py`, `emu/soc/devices/sdhci.py`, `emu/targets/soc.py`, `tools/pfw.py` (a new `sdwriter` subcommand that builds the three files), `docs/sdwriter.md`.

**Acceptance.** `tests/test_soc_sdwriter.py`:
- (a) with no card, the SD Writer stops with a known error index;
- (b) with files built from fw 1.31, it prints "complete" and the model NAND holds the stream at the decoded blocks with a valid LUT;
- (c) the emulator boots from that NAND to the status screen (same check as `test_soc_storage.py`);
- (d) a damaged `DATA.BIN` is refused, or at least never reported as "complete". **Result:** the SD Writer cannot refuse it and does report "complete"; the test asserts that and that the boot then fails (`docs/sdwriter.md`).

**Effort.** L (formats S–M, NAND model M, boot-from-NAND M).

**Parallel.** Steps 1–4 (reading code) can run beside stages 2 and 3. Step 5 can run beside step 2.

- [x] Run the SD Writer with an empty card and record its UART log and error index
- [x] Decode the SDRAM.PAR, NAND.PAR and DATA.BIN formats from their readers
- [x] Decode the block writer, the LUT format and where the LUT is stored
- [x] Settle whether "block 1" in the updater and in the SD Writer is physical or through the LUT
- [x] Find whether the PAR contents exist as tables in main.bin or the factory update paths
- [x] Add a raw-NAND model with spare area, shared by the SD Writer and the raw read stub (`emu/soc/devices/nandc.py`, plus an SD card in `sdhci.py`)
- [x] Add `pfw.py sdwriter` to build the three files from the official update (PAR values and sram code are placeholders)
- [x] Add an emulator boot-from-NAND step (`rom_nand_boot`, our model of the boot ROM)
- [x] Write `tests/test_soc_sdwriter.py` covering no card, success, boot from NAND, a damaged file and bad blocks
- [x] Write `docs/sdwriter.md` with the formats and the NAND layout

## Stage 2: the physical trigger

**Goal.** Know how the owner would enter the SD Writer on the real KP, and what the camera shows when it does.

**Method.**
1. Read `get_board_version` (`0x408f66dc`, straps PA0, PA1, PB3, PB4). Find the board value most likely for production:
   - the pin setups chosen for 0..3 (`0x403141a8`, `0x40314750`, `0x40314cf8`) against the common path `0x40313c00`;
   - which of the about 30 version tests change behaviour a buyer would notice.
2. Map the pins:
   - P0.5 should be the shutter full press;
   - PD.1 should be AF/AE-L;
   - P9.1: look at what `port_init_production` sets for it (pull, direction) and whether any other code reads it, for example a lens, a grip or a test pad.
   - Confirm the button meanings in the CC switch block (`emu/kp/keys.py`). If the CC rather than the DC reads those keys, the DC pins are separate test lines.
3. LED on P9.2: blinks twice, then the SD Writer. Find which LED it is (card-access LED or self-timer LED) from other P9.2 users.
4. Owner, on the camera, read-only: hold shutter + AF/AE-L while switching on, with no card, and report the LED. Two blinks mean the button path is reachable on this board version. Otherwise P9.1 is a test pad. With no card the SD Writer stops with an error before the first write, **provided the error path really stops it**: the error routine `FUN_40000b54` prints the index, calls `FUN_40000b24` (prints `ShutDown`, sets bit 3 of a register, probably the power hold) and then **returns**, and `FUN_40006adc` carries on after every error. If that bit does not cut power at once, the flow can reach the writer `FUN_400012c8` with whatever is in the buffers. Gate: ask the owner only after the emulator shows that a no-card run never reaches `FUN_400012c8`, and after the bit's register is identified.

**Files.** `unpacked/decomp` (GPIO users), `docs/mmio.md` (Board version section), `emu/soc/devices/gpio.py`.

**Acceptance.**
- An emulator test for each board version: the boot reaches the SD Writer only for the documented pin combination, and the LED toggles twice on P9.2.
- One test proves the normal boot with the buttons released never enters it.

**Effort.** S (code) + one owner check on the camera.

**Parallel.** Independent of stages 1 and 3.

**Stage 2 results (2026-11-25; details in `docs/mmio.md`, Board version section).**

Facts (code and emulator):
- The trigger is shutter full press (P0.5, `m_pcPortSwR`) + AF/AE-L (PD.1, `m_pcPortSwAf`) + on board versions 2..15 P9.1 (`m_pcPortCardDoor`, the card door switch). Versions 0 and 1 ignore P9.1.
- The CC (core 1 of the same SoC) reads P0.5, PD.1 and P9.1 itself for its switch block (byte 5 bits 1 and 0, byte 7 bit 2), and the DC reads P0.5 and PD.1 too. So these are the real buttons, not separate test lines.
- P9.1 has a pull-up on versions 0, 2 and up (output on version 1). Its only readers are `main` and the CC `SwitchService`; the DC never asks for it. The switch block bit has no DC switch id.
- P9.2 is the card access LED (`CardLedDriver`, GPIO driver 0x69, its only user). It blinks twice (about 2 x 0x2741 private-timer counts per phase), then the SD Writer starts.
- `tests/test_soc_sdwriter_entry.py` passes: 16 versions x 8 pin combinations (entry only for P0.5 + PD.1 low and, on versions 2..15, P9.1 low; P9.2 rises twice), normal boots never enter, and the CC switch block carries the three pins.

Hypotheses (not proven):
- Production board version is most likely 0x0F (open straps with pull-ups), then 4..0xE. Version 0 and 1 look like bring-up boards.
- P9.1 is low when the card door is open. The polarity is not proven.

What the owner's check must change: the combination needs the card door state. Hold shutter + AF/AE-L while switching on, **with the card door open, and again with it closed**, no card. Two blinks of the green card LED in one of the two cases means the combination works (door state tells the P9.1 polarity). No blink in either case means P9.1 is wired differently, or the board version is 0 or 1 and P9.1 does not matter. The check stays gated on the no-card checks below.

- [x] Rank board versions 0..15 by how plausible each is for a production KP
- [x] List every reader of P9.1 and its pin setup per board version
- [x] Confirm that P0.5 and PD.1 are the shutter and AF/AE-L buttons
- [x] Identify the LED on P9.2
- [x] Add an emulator test for the SD Writer entry per board version and pin combination
- [x] Confirm in the emulator that a no-card SD Writer run never reaches `FUN_400012c8`, and identify the register bit `FUN_40000b24` sets
- [ ] Ask the owner for the no-card button test on the camera (only after the check above) and record the LED result

## Stage 3: RX113 handshake and the SD-start hypothesis

**Goal.** Confirm or reject this: when the M-7M does not finish its start-up handshake, the RX113 restarts it with the ROM's SD-card start selected. If confirmed, that path can recover even a broken first-stage loader.

**Method.**
1. Disassemble `unpacked/subcpu.bin` (Renesas RX, Ghidra's RX processor) around the strings:
   - `0x86d4` "Boot trigger Error.";
   - `0x872a` "HS error, SD BOOT mode.";
   - `0x88de`, `0x8920`, `0x894d` "HS Timeout, waiting for DSP_TO_CPU_n ...";
   - `0x8bac` "Error - FW loader Timeout.";
   - `0x8bf6` "Waiting for DSP FW write.";
   - `0x100` `FirmwareLoaderService_UpdateCpuDspFirmware`.
   Find which RX113 port pins drive the M-7M reset and the boot-mode straps, and what happens after "SD BOOT mode": how many tries, whether an SD-start mode is held until the next power cycle, any button combination.
2. Check the DC side:
   - what `CpuHandShakeService::HandShake` (stubbed in `emu/soc/stubs/rx113.py`) does on the wires (MSHS on PB5, SSHS on external interrupt 17);
   - whether the SD Writer's mode value `[0xd0000000] & 7` (0 or 4) is the ROM's boot-source register. If it is, the SD Writer was designed to also run under the ROM's SD start, as the factory tool, and the files the ROM wants are likely the same three.
3. What the ROM may expect on the card. The ROM is not available; collect evidence:
   - header field 0x38 (unknown, never read by the updater);
   - the SD Writer's own file names and where it is linked;
   - public Milbeaut M-7M / MB86S7x boot notes, if any;
   - Pentax factory file names (`KB581*.BIN` types).
   Write it down as hypotheses, not facts.
4. Emulator: Unicorn has no RX core, so running the RX113 code itself needs a small RX interpreter; build one only if step 1 shows logic worth running. Otherwise model only its observable output in `rx113.py`: "after N handshake timeouts, set the SD-start strap, reset the SoC". The SoC ROM cannot be emulated; the model stops at "ROM would now read the card".

**Files.** `unpacked/subcpu.bin`, `tools/ghidra/` (an RX import script), `emu/soc/stubs/rx113.py`, `docs/rx113-boot.md`.

**Acceptance.**
- A documented RX113 state machine with addresses.
- An emulator test where a DC that never answers the handshake makes the RX113 model log "HS error, SD BOOT mode." and assert the SD-start line.
- What the ROM then does stays marked unverified.

**Effort.** M (RX disassembly) to L (if an RX interpreter is needed).

**Parallel.** Runs beside stages 1 and 2.

- [x] Import subcpu.bin into Ghidra as Renesas RX and name the boot handshake functions
- [x] Trace the path from "HS Timeout" to "HS error, SD BOOT mode." and the pins it drives
- [x] Check whether `[0xd0000000] & 7` is the SoC boot-source register
- [x] Map the DC side of the handshake (MSHS PB5, SSHS INT17)
- [x] Collect evidence on what the ROM's SD start reads, including header 0x38
- [x] Add an RX113 model test for the handshake timeout and the SD-start signal
- [x] Write `docs/rx113-boot.md` with the state machine and the open hypotheses
- [ ] Find what RX113 P1.0 is (it ends the SD BOOT hold)
- [ ] Find which mode pins set `[0xd0000000]` bits 0..2 on the KP board (bit 2 selects the card, by a boot ROM dump reported in GitHub issue #1: `docs/rx113-boot.md`, "Boot ROM")

Result (2026-11-25, `docs/rx113-boot.md`): the hypothesis is rejected. On a failed handshake the RX113 drives no strap and does not reset the M-7M; it keeps the DSP powered with no time limit until its P1.0 goes low and high, then resets itself. There is no SD-start line, so the test checks the log and the hold. `[0xd0000000] & 7` is very likely latched mode pins (the NAND driver reads bits 0..1); bit 2 as boot source: confirmed by a reported ROM dump (2026-12-09, `docs/rx113-boot.md` "Boot ROM").

## Stage 4: first install, a read-only dump mod

**Goal.** The first and only "risky" install: an update file with a small addition that copies to the SD card what we cannot see today. Its loading hook becomes the homebrew loader of stage 6.

**What it dumps** (each one a file in `C:\DUMP\`):
1. NAND block 0, the LUT block, and the sram code blocks, read raw through the firmware's own raw read `0x4062D5F8`. This gives the first-stage loader.
2. The first 16 MB of the stream slot, raw. It should equal file+0x200; this checks our model of the NAND layout.
3. The SoC boot ROM, if its address can be found from vectors or MMU table entries (candidates: the high vectors `0xffff0000`, or the region a reset-vector alias points to). A read that faults must be skipped, never retried in a loop.
4. The RX113 does not dump itself; skip it.

**Method.**
1. Hook point:
   - a task or callback the firmware runs once after the SD card mounts, for example where it looks for the update file with the card door state (`emu/soc/stubs/rx113.py`, switch bit 7);
   - it runs only when `C:\DUMP.REQ` exists, so a camera with no such file behaves exactly as stock.
2. Code:
   - a few hundred bytes of Thumb, placed in an unused area of a late DC block;
   - early blocks stay byte-identical (rule above);
   - it calls the firmware's own file API, so no new driver code.
3. Build with `tools/kpmod.py build dump --out ...`. Same checks as every mod: `pfw.check`, the camera's validation routine, diff, selftest, `verify(emu)`.
4. Make the loading mechanism general from the start: "if a file exists on the card, read it into a fixed RAM area and call it". The dump is the first payload. Stage 6 reuses the same hook unchanged.

**Files.** `mods/dump.py`, `mods/assets/dump/` (source + built Thumb), `tools/kpmod.py`, `tests/test_kpmod.py`, `tests/test_soc_dump.py`.

**Acceptance (emulator).**
- With `DUMP.REQ` and the model NAND from stage 1, the dump files appear on the emulated card. Their contents equal the model NAND blocks. The boot continues to the status screen.
- Without `DUMP.REQ`, the run is identical to stock: same UART log, same screen.
- A missing card, a full card or a write error must not stop the boot.

**Go/no-go checklist (all must be yes; the owner decides; full checklist and bundle hashes in `docs/go-no-go.md`).**
- [x] Confirm stage 1 boots the emulator from a NAND written by the SD Writer with files built by us
- [ ] Confirm stage 2 shows how to enter the SD Writer on this KP, or the owner accepts the risk without it (emulator verified; awaits owner no-card button test)
- [x] Confirm the mod leaves the first stream blocks byte-identical to Pentax's (`mods/dump.py`: 807/811 Pentax blocks reused)
- [x] Confirm the mod writes nothing to NAND and does nothing without `DUMP.REQ`
- [x] Confirm `kpmod verify` passes on the exact file to be installed and its sha256 is recorded (`d63bfef182e24f11e45b0ccbe48fb37755d95ff8a9db9b7fb6bc1de203af09c2`)
- [ ] Confirm the stock fw 1.31 file is on hand to re-install right after the dump
- [ ] Confirm the battery is full and the camera has a fresh, FAT32-formatted card
- [ ] Get the owner's explicit approval in this session

**Effort.** M.

**Parallel.** The hook and the payload can be built beside stage 1 step 5. The checklist needs stages 1 and 2 done.

- [x] Choose the hook point after SD mount and before the GUI starts (`0x404AA268`)
- [x] Find a free code area in a late DC block (`0x40FF0000`, 636 KB zero cave)
- [x] Find the SoC boot ROM address candidates (`0xFFFF0000`, safe L1 descriptor check)
- [x] Write `mods/dump.py` with a general "load file and call" hook and the dump payload (`docs/stage4-stage6.md`)
- [x] Write `tests/test_soc_dump.py` for with, without and failing-card cases
- [ ] Run the go/no-go checklist with the owner (`docs/go-no-go.md`)

## The real block 0 (stage 4 dump, 2026-11-25)

The camera's own `C:\DUMP\` (kept in `camera-backup/DUMP/`, never in the repo) read with `tools/analyze_dump.py` and by hand. Only structure is written here; the values stay in the dump.

**Page 0 (header).** `FUJITSU!`, then the layout of `docs/sdwriter.md` "Block 0" exactly; bytes 0x118..0x7ff are zero. No `0xdead` placeholders, so `analyze_dump.py --build-recovery` accepts it.
- `NAND.PAR` words 0..11 (+0x08..+0x37): word 0 = 0, word 1 = 0x40000000 (load base of `main.bin`), word 2 = 0x80 (128 sdram blocks = the 16 MiB stream slot), word 3 = 3, word 4 = 0x40300000 (the DC reset entry), word 5 = 4 (sram blocks), word 7 = 0x34000000, word 8 = 1, the rest 0. So words 1, 2, 4 and 5 are load address, size, entry and sram count, as the stubby comparison guessed. Words 3, 7 and 8 are unknown; 0x34000000 is a 16 MB region the live MMU table maps executable (TEX 4) and nothing in the emulator backs (`docs/soc.md`), a candidate SRAM address for the sram code **(hypothesis)**.
- `NAND.PAR` words 12..27 (+0xd8..+0x117): word 12 is a small value, **not** 0x004410e0, so the guess that `main`'s write to `0xd0001000` is this word is wrong. Words 13..21 are small Denali cycle counts and two turnaround words, the same shape as stubby's M8M lines but other values. Words 22, 23, 27 = 0. ECC_ENABLE = 1, ECC_CORRECTION = 4 (the same as the fixed page 0 setting); word 26 (NAND +0xb0) = 1, where stubby has 0.
- `SDRAM.PAR`: 36 words, plausible controller values (small cycle counts, four words of four similar bytes each, likely per-byte-lane delays and possibly per-unit, a 100000 count and the same times 256). Their meaning stays open; they only have to be copied from the same camera, never edited or shared.

**Pages 1 and 2 (LUTs): the user-updater layout.** The sram LUT is the 4 blocks 61..64; the sdram LUT is blocks 1..128 in order, no bad blocks skipped. Blocks 61..64 are stream chunks 0x3c..0x3f (three blocks of zeros and the RX113 image, `docs/sdwriter.md`).

**No first-stage loader in NAND.** The "sram code" on this camera is those four stream chunks; run as ARM code from SRAM it would slide through 384 KiB of zeros into RX113 code. So Hypothesis B holds: whatever starts the camera (the boot ROM, never dumped) reads page 0 and the page 2 table and starts the stream at 0x40300000 itself. The first-stage loader is the ROM. What it checks, and whether a broken late stream block still reaches `main`, cannot be read from NAND: it needs `BOOTROM.BIN` (a dump run with `rom` in `DUMP.REQ`; this run had `bootrom=0`, and `INFO.TXT` shows the 0xfff00000 section mapped).

**The stream blocks.** `NAND_STM.BIN` (blocks 1..128) equals the fw 1.31 stream slot (`download/fwdc232b.bin`+0x200) page for page, once the raw read artefacts below are allowed for (`analyze_dump.py`: "0 page(s) beyond the raw read artefacts"). The camera's NAND holds the stock stream.

**Raw read artefacts of `0x4062D5F8`.** The firmware's raw read sees every page differently from how the updater wrote it:
- sectors 0..2 (bytes 0..0x5ff) are exact;
- in the last 512-byte sector the data from page offset 0x7e8 comes 2 bytes later, and the last 2 bytes are not data. 0x7e8 is where the last sector crosses the 2048-byte main area (3 × (512 + 8 ECC bytes) + 488), so the reader and the writer skip a different number of bytes (2) at the spare boundary (Denali "spare area skip bytes", **inferred**);
- with the last sector misaligned, its ECC check is meaningless: 0..4 single-bit "corrections" per page appear there (4 = the correction strength), and when the decoder gives up the page returns -7.
- So `NAND_STM.BIN` does not RELC-decode as it is, and a recovery `DATA.BIN` must never be built from the dumped blocks. `analyze_dump.py --build-recovery` now takes the sram code from the update file when the page 1 LUT points into the stream.

**"62/64 pages, rc=-7".** `FUN_4062af6c` waits for INTR_STATUS (+0x410) bits 2, 3 or 11 and returns -7 (0xfffffff9) when bit 0 is set at DMA completion: ECC_UNCOR_ERR in the Linux `denali` names (-3 = bit 11, -5 = bit 4, -6 = bit 3 or a failed wait). The data is still transferred. The dump counts pages with rc 0 and keeps the first non-zero rc, so 2 pages of block 0 had an uncorrectable ECC result. Which two is not recorded; most likely pages 1 and 2 **(inferred)**: equal raw content gives the same result, pages 3..63 are 61 identical pages, page 0's last sector is all zero (a valid BCH codeword even when misaligned), and pages 1 and 2 have the same last sector. Pages 3..63 read as all-0xff data with the ECC bytes of a 14-bytes-per-sector (8-bit) layout showing at 0x200, 0x400 and 0x604 (6, 12 and 14 bytes) plus single-bit "corrections": they were programmed with ECC_CORRECTION = 8, as the SD Writer does, and are read with 4. None of this touches the information in block 0: the header ends at 0x117 and the LUTs at 0xff.

**QEMU.** The dumped block 0 boots: `tests/test_qemu_bootnand.py` (when the dump exists) puts it in front of the stock stream laid out as its page 2 table says, and `-machine kp,boot-nand=on` reaches "New Mode Id 1". The same block 0 with no stream behind it stops QEMU (romboot error). This checks the format and the table, not the DRAM or NAND values: the ROM model ignores them.

**Still missing for a recovery card.**
- The boot ROM: what it does with `SDRAM.PAR`, the NAND words and the sram table, and what it checks in the stream.
- How the ROM's own reader handles the last-sector skip (it reads the stock layout fine, so it matches the updater, not `0x4062D5F8`).
- Which pages returned -7 (a dump run that logs the rc per page would say).
- Whether the SD Writer's layout (sram code at blocks 1..4, stream from block 5) boots as well as the updater's; the ROM model says yes because it follows the page 2 table.

## Stage 5: risk register

| Stage | What could leave the camera unable to start | How the plan reduces it | Cannot be verified without the camera |
|---|---|---|---|
| 1 | Nothing: emulator only | — | Whether the real controller timing, ECC and spare layout match our model |
| 2 | The button test itself: the error routine returns, so if its power-off bit does not stop the SoC, the SD Writer could go on and write NAND with garbage | Test with no card, only after the emulator shows a no-card run never reaches `FUN_400012c8` | Board version, P9.1 wiring, LED |
| 3 | Nothing: reading code only. Result: the RX113 cannot select an SD start; after a failed handshake it only keeps the DSP powered (`docs/rx113-boot.md`) | — | Whether the SoC mode pins (`[0xd0000000]&7`, bit 2?) can select a card start, and what the ROM reads |
| 4 | The flash of the dump mod. The update writes the whole stream slot, so a power loss or a bad stream breaks the boot | Battery check by the updater; packer self-decode (#13); early blocks byte-identical, so `main` and the SD Writer survive if the loader stops at the first bad block; reuse Pentax blocks (#18); write-then-read-back by the updater | Whether the first-stage loader rejects or half-loads a changed stream; the hardware RELC decoder versus ours on the changed blocks |
| 4 | The hook crashes at every boot | Runs only with `DUMP.REQ`; remove the card to get the stock path; then re-install stock fw through the normal menu | Real file-system timing |
| 6 | A homebrew app crashes | Apps are files; remove the card or the file. The loader itself only changes once | Free RAM at run time on the real camera |
| any | A real recovery need before the dump exists | The SD Writer cannot rebuild the first-stage loader without the dump, so a broken loader stays unrecoverable until stage 4 | — |

**The riskiest assumption:** that a camera whose main stream is broken somewhere after the first blocks still reaches `main` and its button check. If the first-stage loader decodes the whole stream before jumping, or checks it, every main-stream mistake bricks the camera until the ROM path in stage 3 is proven. The dump of the first-stage loader in stage 4 answers this, and it should be read before any second install.

- [ ] Decide from the dumped first-stage loader whether a broken late block still reaches `main` (NAND has none; the ROM is the loader and needs `BOOTROM.BIN`, "The real block 0")
- [ ] Update this register after each stage

## Stage 6: homebrew loader + Doom (short)

**Goal.** Run own code from the SD card with no further flashing (decision #26). Doom is the first app.

**Method.**
1. The loader is the stage 4 hook with a different file name, for example `C:\KPHB\AUTOEXEC.BIN`, and a header: magic, API version, load address, size, entry.
2. It starts the app as a new µITRON task, with the firmware's own `cre_tsk`/`sta_tsk`, not inside the hook.
3. API as a table of function pointers passed in r0:
   - OSD layer draw: find the layer the GUI uses for overlays;
   - CC switch-block keys (`0x41300020`, `emu/kp/keys.py`);
   - SD files through the firmware's file API;
   - the 1 ms time;
   - `malloc`/`free` on a firmware pool.
4. Doom: a doomgeneric port with `DG_DrawFrame` to the OSD layer, `DG_GetKey` from the switch block, `DG_GetTicksMs` from the 1 ms time, and the WAD read from the card. Build with arm-none-eabi-gcc, Thumb-2, position-fixed at the load address.

**Acceptance.** A `soc view` session and `tests/test_soc_homebrew.py`:
- a "hello" app draws a box on the OSD layer and exits;
- Doom reaches its title screen, reacts to a scripted key and keeps a steady tick;
- the stock GUI still works after the app exits.

**Open questions.**
- Free RAM at run time. 0x44000000..0x4f000000 is unused by boot init, but not proven free under load. Measure the pool high-water marks in the emulator during capture and live view.
- A size limit in the first-stage loader on the decoded image. Only the dump shows it; the stage 4 mod adds only a few hundred bytes, so it does not depend on the answer.
- Whether the OSD layer can be drawn while the GUI also draws it.
- Cache maintenance after loading code (I-cache invalidate; PL310).

**Effort.** M (loader + API), M (Doom port).

**Parallel.** API research (OSD layer, task creation, pools) can start beside stages 1–3. Doom can be built against a host stub of the API.

- [x] Define the app header and the API table (`mods/assets/kphb/kphb_api.h`)
- [x] Find the OSD overlay layer and how to draw into it (LCD OSD1 `0x200C7000`, 720×480 RGBA8888)
- [x] Measure free RAM and pool headroom in the emulator under capture and live view (`docs/stage4-stage6.md`: `IMAGE` pool peak `0x5F422C00`, 423 MB untouched below it)
- [x] Extend the stage 4 hook into the loader that starts an app task (`mods/assets/kphb/loader.c`)
- [x] Write a hello app and `tests/test_soc_homebrew.py`
- [x] Port doomgeneric to the API and play it in `soc view` (`mods/assets/kphb/doom/`, verified in `tests/test_soc_homebrew.py`)

## Stage 7: agent and model budget

At most 2 subagents at once, on the cheaper models by default (decisions #20, #25). Fable is not used in this phase: its safeguards stopped the planning of this work. Small integration edits are done in the main session. Commits use explicit file lists.

| Stage | Who | Model | Why |
|---|---|---|---|
| 1 formats and layout (steps 1–4) | 1 agent | Opus | Careful reading of about 190 functions; the main result of the phase |
| 1 NAND model + boot from NAND | 1 agent, after the formats | Sonnet | Clear Python work against a spec |
| 2 trigger | main session or 1 agent | Sonnet | Small, GPIO reading |
| 3 RX113 | 1 agent | Opus | New ISA, unknown protocol |
| 4 dump mod | 1 agent | Opus | First code that runs on the camera |
| 5 risk register | main session | — | Updated after each stage |
| 6 API research | 1 agent | Sonnet | Searching the code base |
| 6 Doom port | 1 agent | Sonnet | Known port pattern |

Suggested order: stages 1 (formats) + 3 together, then stage 1 (model) + stage 2, then stage 4, then stage 6.

- [x] Start stage 1 formats and stage 3 as the first two agents
