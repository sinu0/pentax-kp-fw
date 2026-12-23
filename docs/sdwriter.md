# SD Writer: files, NAND layout and safety (fw 1.31)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. On QEMU: `qemu/hw/misc/kp-nandc.c`, `tests/test_qemu_sdwriter.py`.

The SD Writer is the factory NAND writer at the start of `main.bin` (0x40000000..0x40017000). `main` jumps to it when the boot buttons are held (`--set boot_pins=0`). Its main flow is `FUN_40006adc`. All pseudo-C is in `unpacked/decomp/_unnamed/40000000/`.

Facts come from the code and from emulator runs. Lines marked **(inferred)** or **hypothesis** are not proven.

## Summary

- It reads three files from the root of a FAT card: `SDRAM.PAR` first, then `NAND.PAR`, then `DATA.BIN`. The PAR files are text: one number per line, CRLF line ends.
- It does **not** apply `SDRAM.PAR`. It only stores the 36 values and writes them into NAND block 0, page 0. It runs from DRAM already (linked at 0x40000000, buffers up to 0x41000000).
- `DATA.BIN` = sdram code (the first `S` bytes, `S` from `NAND.PAR`) + sram code (the rest). There is no header, magic or checksum.
- It writes the sram code from physical block 1, the sdram code in the blocks after it, skipping bad blocks. Block 0 gets a boot header page ("FUJITSU!" + both PAR files) and two block tables (LUTs).
- The user updater writes the same block 0 layout and also starts at physical block 1. Both are physical; the LUTs in block 0 say where the code is. So the boot code must read the LUTs.
- The NAND controller at 0x32800000 is a Denali-style controller: register offsets, command words and status bits match the Linux `denali` driver.
- The ShutDown register is 0xd0004000 +0 (power monitor). Bit 3 is power off, bit 2 is restart.
- No-card run: error 8, then it hangs for ever. It never reaches the writer `FUN_400012c8`. But one error is not a stop by itself: with a card, a later error-free path still writes NAND.

## Running it

Build the card files, run the SD Writer against them, then boot from the NAND it wrote:

```sh
.venv/bin/python -I tools/pfw.py sdwriter /tmp/card            # SDRAM.PAR, NAND.PAR, DATA.BIN from download/fwdc232b.bin
./kp test sdwriter                                             # all of it on QEMU, about 2 minutes
```

By hand, the options that `tests/backend.py` (`sdwriter`, `boot_nand`) gives to QEMU, each word as its own `--qemu-arg=...` of `./kp run`: `-global kp-gpio.boot-pins=0 -global kp-nandc.file=FILE -global kp-nandc.blocks=256` with `--sdcard /tmp/card` runs the SD Writer; `-machine kp,boot-nand=on` with the same `kp-nandc` options boots from the NAND file it wrote. `-global kp-nandc.bad=1,5` marks blocks bad.

### The files from `pfw.py sdwriter` are placeholders

`DATA.BIN` is real in its first `S` = 0x1000000 bytes: the 16 MiB stream slot of the update file (file+0x200), the same bytes the user updater writes. Everything else is made up, because the camera's own files exist only in its NAND block 0 (stage 4 dump):
- `SDRAM.PAR`: 36 lines `0xdead00NN`. The meaning of the values is unknown, and the SD Writer only copies them to page 0.
- `NAND.PAR`: 33 lines. Words that the SD Writer uses get harmless values: both LUT sizes 0x400 (one page each), the clock generator word 0x004410e0 (what `main` writes, **hypothesis**), NAND timings 4, ECC enable 1, ECC correction 8, pin names `PZ0` and `PZ1` (a dummy word), glue mode 0, bad-block marks read, `S` = 0x1000000. Words that only go to page 0 are `0xdead00NN`.
- sram code: one block, the text `PLACEHOLDER` and zeros.
- Each PAR file ends with a line `PLACEHOLDER - not the camera's values, do not use on a camera`. The reader ignores lines after the 36th (`SDRAM.PAR`, still under 512 bytes) and the 33rd (`NAND.PAR`).

Never put these files on a card for a real camera.

### Models

- **SD card** (Python emulator: `emu/soc/devices/sdhci.py`): `--sdcard PATH` inserts a read-only SDHC card (PRESENT_STATE bit 16). `PATH` is a host directory or an image file. A directory becomes a FAT32 image on the first card command (`emu/kp/fatimage.py`): MBR, partition at LBA 2048, one sector per cluster, **root files only**, 8.3 names, at most 16 files. The host answers CMD0 2 3 6 7 8 9 12 13 16 17 18 55 and ACMD6 13 41 42 51; anything else times out. Reads go by PIO, SDMA or ADMA2 and finish at once; writes are not modelled. Without `--sdcard` there is no card. The normal firmware does not touch this block: its card goes through `stubs/files.py`.
- **NAND** (Python emulator: `emu/soc/devices/nandc.py`): `--nand FILE` (or `--set nand=FILE`) is one host file of `nand_blocks` (default 1024) x 64 pages x (2048 + 64) bytes, erased 0xff, created on the first write. `--set nand_bad=1,5` marks blocks bad (spare byte 0 of page 0 = 0) when the file is opened; a bad block fails every erase and program. The controller models the Denali indexed port (address word, erase 0x01, spare/data select 0x41/0x42, DMA of n pages with its two follow-up words), the status bits the SD Writer polls (0, 2, 5, 8, 13) and the geometry registers (see "NAND controller" below). No ECC is made or checked; a spare DMA read returns 64 bytes per page. The firmware's raw read (0x4062D5F8, `stubs/nand.py`) reads the same model, so the firmware now sees block 0 page 0 of a written NAND (it does not mind). The reset-done status is only raised in a run that uses the model (`--nand` or `boot_pins=0`), because `soc selftest` needs the un-stubbed firmware library to keep polling it.
- **Boot from NAND** (`emu/kp/nand.py`, `--set boot=nand`): **our model of a boot ROM nobody has seen.** It reads block 0 page 0 (`FUJITSU!`), the sdram table from page 2 (pages = ceil(2 x NAND.PAR word 2 / 2048)), reads those blocks back to back, decodes the RELC stream with `tools/pfw.py` into 0x40000000 and starts the normal boot. It ignores the sram code and its page 1 table, because after a user update that table points at zeros and the RX113 image and the camera still boots. It checks only the header text and that the stream decodes. What the real ROM checks, and whether it really finds the stream this way, is unknown.

### Test result (`tests/test_soc_sdwriter.py`)

- (a) No card: `Error occur! Index = 0x8`, `ShutDown ...`, `FUN_400012c8` is never entered, also not 60 s of guest time later.
- (b) With the files: `complete!`, sram code in block 1, stream in blocks 2..129, block 0 page 0 as the header table below, page 1 = [1], page 2 = [2..129]. `rom_nand_boot` decodes the stream to exactly `unpacked/main.bin`.
- (c) The emulator started from that NAND reaches `New Mode Id 1` (the status screen) with 2 cores.
- (d) **Safety finding: a damaged `DATA.BIN` is accepted.** With 256 bytes of 0xff inside the stream the SD Writer still prints `complete!` and NAND is written. The boot model decodes a different image and the firmware crashes (write to address 0). Damage in another place stops the decoder (`bad back-reference`). Neither tool checks a sum, so a bad file is found only when the camera does not boot. The only defence is to check `DATA.BIN` on the host before it goes on a card. A real recovery card must be verified by hash first.
- (e) With blocks 1 and 3 bad (`NAND.PAR` word 32 = 1, so the SD Writer reads the marks): sram code in block 2, stream in blocks 4..131, the bad blocks stay untouched, and the stream still decodes.

No-card log (default `--mips 100`; times are guest ms):

```
  2863.190  uart: ========================================
  2863.190  uart:               SD Writer
  2863.190  uart: ========================================
  5370.800  uart: Error occur! Index = 0x8
  7903.284  uart: ShutDown ...
```

Nothing follows. A run to 400 s guest (`--mips 10 --ms 400000 --until 0x400012c8`) never reaches `FUN_400012c8`. The core loops in the SD start-up wait of the retry (`FUN_40002d84`, 0x40002e38..0x40002e48). `--mips 10` makes the busy waits much faster on the host and does not change the result.

Empty card and card with files were first checked with a throw-away harness (not committed); `tests/test_soc_sdwriter.py` now runs the card with files through the real SD driver and the models above, with the same result. The harness used `Machine` with stubs at the SD Writer's own functions:
- `FUN_40002d84` (SD start) returns 0;
- `FUN_40002ce4(lba, count, buf, ...)` copies sectors from a FAT32 image (MBR, partition at LBA 2048, made with `mkfs.fat -F 32 -s 1 -h 2048 --offset 2048` and `mcopy`);
- `FUN_40002790` fills the geometry (2048-byte pages, 64 spare bytes, 64 pages per block);
- erase `FUN_400029c0`, page write `FUN_40002924`, page read `FUN_400028e8` and the bad-block check `FUN_40002a5c` work on a dict of pages.

Results:
- **Empty card:** `Error occur! Index = 0x1`, `ShutDown ...`, `Error occur! Index = 0x2`, then a hang in `FUN_40000ad0`. The first file it asks for is `SDRAM.PAR`.
- **Card with test files:** the log is below, and the NAND contents matched the layout in this page.

```
NANDFlashWriterMain
sram code size  = dec:196608 hex:30000
wirte sram code and make lut
    start block = 1
    block count = 2
    writing code... remain:001    writing code... remain:000
sdram code size = dec:262144 hex:40000
write sdram code and make lut
    start block = 3
    block count = 2
    writing code... remain:001    writing code... remain:000
write lut
complete!
```

- **Card with a short `SDRAM.PAR` (11 lines):** `Error occur! Index = 0x2`, `ShutDown ...`, and then **the same full write** follows. Block 0 page 0 gets the partly parsed values.

## Main flow and error indices

`FUN_40000b54(index)` prints `Error occur! Index = 0x%x`, waits about 100×100 ticks (`FUN_40000ad0`), calls ShutDown `FUN_40000b24` and **returns**. `FUN_40006adc` then goes on with the next step. Index 0 means success: it blinks the LED pin 50 times and shuts down.

| Step | Code | Error |
|---|---|---|
| mode `[0xd0000000] & 7` stored in 0x40016af8 | | |
| timer 0 as a tick (0x2c011000, reload 0x1a6, IRQ handler 0x400018d0 counts 0x4001658c) | `FUN_40001888` | |
| SD start on port 1 (`0xd0001000` bits 24..26 = 1) | `FUN_40002d84(1)` | 8 if it times out (`0xfff20003`) |
| read `SDRAM.PAR` | `FUN_40007724` | on failure: SD start on port 0 and read again; 8 / 1 |
| parse `SDRAM.PAR` | `FUN_4000088c` | 2: fewer than 36 lines |
| read the FAT (FAT32: at most 0x2000 sectors) to 0x40500000 | `FUN_40002ce4` | 3 |
| read the root directory (FAT32: first cluster) to 0x40900000 | `FUN_40002ce4` | 4 |
| mode must be 0 or 4 | | 9, and the function returns |
| read `NAND.PAR` to 0x40016b60 | `FUN_40007048` | 6 |
| parse `NAND.PAR` to 0x40012500 | `FUN_400016f4` | 7: fewer than 33 lines |
| set up the two pins named in `NAND.PAR` | `FUN_40001940`, `FUN_400023e8` | |
| read `DATA.BIN` to 0x40d20000 (pin 1 set during the read) | `FUN_40007048` | 5 |
| move the tail (`size - S` bytes from 0x40d20000+S) to 0x40920000, zero its old place | `FUN_40008374`, `FUN_40008330` | |
| NAND reset and geometry; glue mode from `NAND.PAR`+0x78 | `FUN_40002790` | |
| NAND timings from `NAND.PAR` | `FUN_400017b4` | |
| write sram code, sdram code, block 0 | `FUN_400012c8(size-S, S, 0x40920000, 0x40d20000)` | its result is passed to `FUN_40000b54`: 0 ok, 0x22 block 0 read-back mismatch, 0x23 code too large, 0x24 not enough good blocks |

## Card and file reader

- `FUN_40007724(1, buf, name, 8)` reads **one sector**: the first sector of the file. It reads LBA 0 as an MBR and takes the first partition's start from +0x1c6. The boot sector must say `FAT12   ` or `FAT16   ` at +0x36, or `FAT32   ` at +0x52; otherwise it fails. For `SDRAM.PAR` the file size must be at most 512 bytes.
- `FUN_40007048(1, name, dest, &size, fatbuf=0x40500000, dirbuf=0x40900000)` reads the whole cluster chain to `dest`, in whole clusters, and returns the size from the directory entry. There is no size limit. The FAT is cached in windows of 0x2000 sectors.
- Both search only the **root directory**, by 8.3 name (`SDRAM   PAR`, `NAND    PAR`, `DATA    BIN`), upper case. Long names do not matter.
- The FAT start is boot-sector hidden sectors (+0x1c) + reserved sectors (+0x0e), so the hidden-sectors field must equal the partition start, as `mkfs.fat` writes it.
- Geometry kept at 0x4001244c: FAT start, FAT size, root or data start, root sectors, data start, bytes per sector (u16 +0x14), FAT type (+0x16: 0 FAT16, 1 FAT12, 2 FAT32), sectors per cluster (+0x17), root cluster (+0x18).

## SDRAM.PAR

| Item | Value |
|---|---|
| Size | at most 512 bytes (one sector) |
| Lines | at least 36; lines after the 36th are ignored |
| Line end | CRLF (`\r\n`). A line with LF only runs into the next one |
| Line length | at most 15 characters: the line buffer is 16 bytes on the stack (`FUN_4000088c`); a longer line overwrites the parse pointer |
| Number | `0x` (lower-case x) + hex digits (`0-9a-fA-F`), or decimal digits. Parsing stops at the first other character; an empty line is 0. No sign, no spaces before the number |
| Stored | 36 u32 at 0x40012470 |
| Used by | only `FUN_40000ca0`: copied to block 0 page 0 at +0x38 |

Meaning of the 36 values: unknown. The name and the place in the boot header suggest DRAM controller settings for whoever reads page 0 **(hypothesis: the boot ROM)**.

## NAND.PAR

Same line rules as `SDRAM.PAR`, at least 33 lines, no size check (the reader copies whole clusters to 0x40016b60, so keep it small). Line `i` is the u32 at 0x40012500 + 4·i.

| Line | Offset | Used for | Where |
|---|---|---|---|
| 1..12 | +0x00..+0x2c | copied to block 0 page 0 +0x08..+0x37 | `FUN_40000ca0` |
| 3 | +0x08 | also: pages of the sdram LUT = ceil(2·v / page size) | `FUN_40001024` |
| 6 | +0x14 | also: pages of the sram LUT = ceil(2·v / page size) | `FUN_40001024` |
| 13 | +0x30 | clock generator `0xd0001000` +0 (written with +0x24 bits 28..30 set around it) | `FUN_400017b4` |
| 14 | +0x34 | NAND +0x130 (ACC_CLKS) | `FUN_400017b4` |
| 15 | +0x38 | NAND +0x1f0 (RDWR_EN_LO_CNT) | |
| 16 | +0x3c | NAND +0x200 (RDWR_EN_HI_CNT) | |
| 17 | +0x40 | NAND +0x210 (MAX_RD_DELAY) | |
| 18 | +0x44 | NAND +0x220 (CS_SETUP_CNT) | |
| 19 | +0x48 | NAND +0x100 (WE_2_RE) | |
| 20 | +0x4c | NAND +0x290 (RE_2_RE) | |
| 21 | +0x50 | NAND +0x110 (ADDR_2_DATA) | |
| 22 | +0x54 | NAND +0x120 (RE_2_WE) | |
| 23, 24 | +0x58, +0x5c | only page 0 | |
| 25 | +0x60 | NAND +0xe0 (ECC_ENABLE) | |
| 26 | +0x64 | NAND +0x1b0 (ECC_CORRECTION) | |
| 27 | +0x68 | NAND +0xb0 | |
| 28 | +0x6c | only page 0 | |
| 13..28 | +0x30..+0x6c | also copied to block 0 page 0 +0xd8..+0x117 | `FUN_40000ca0` |
| 29 | +0x70 | pin 1 name, 3 characters `P<port><bit>` (port `0-9`, `A`...), stored as a string. Pin 1 is an output, high during the `DATA.BIN` read and the write, and it blinks on success | `FUN_40001940`, `FUN_40002514` |
| 30 | +0x74 | pin 2 name; driven low as an output | `FUN_400023e8` |
| 31 | +0x78 | glue `0x3f000000` +8: 0→0, 1→8, 2→2, 3→10, else 0 | `FUN_40002790` |
| 32 | +0x7c | 1 = read the bad-block mark before using a block | `FUN_40000e68` |
| 33 | +0x80 | `S`: size of the sdram code in `DATA.BIN` | `FUN_40006adc` |

The register names in brackets are those of the same offsets in the Linux `denali` NAND driver **(inferred)**. A wrong pin name is harmless: it maps to a dummy word. Pin 1 is probably `P92`, the LED that `main` blinks before the SD Writer **(hypothesis)**.

## DATA.BIN

| Part | Bytes | Written to | Limit |
|---|---|---|---|
| sdram code | `[0, S)` | the blocks after the sram code | 16 MiB (128 blocks of 128 KiB), else 0x23 |
| sram code | `[S, size)` | physical block 1 and up | 0x80000 (4 blocks), else 0x23 |

- No header, magic or checksum. Any content is written as it is. A damaged file is never refused.
- If `size <= S`, the sram code is empty (its LUT stays 0xffff, the sdram code starts at block 1), and still `S` bytes are written from 0x40d20000, beyond the end of the file.
- For fw 1.31 the sdram code is the 16 MiB stream slot of the update file (file+0x200..+0x1000200), which is what the updater writes (`S` = 0x1000000). The sram code is not in any file we have (see "Open questions").

## NAND controller (0x32800000)

The SD Writer has its own small driver; it does not use the firmware's `CNandFlashDriver`.

| Item | Value |
|---|---|
| Command port | 0x32000000 address, 0x32000010 data (Denali indexed access) |
| Address word | `0x08000000 | block << log2(pages per block) | page` (MAP10) |
| Erase | data 0x01; wait +0x410 bit 8, fail bit 5 (`FUN_400029c0`) |
| Spare / main access | data 0x41 / 0x42 |
| DMA of n pages | three data words: `0x01802000 | (0x100 for write) | n`, buffer address, 0; wait +0x410 bit 2, fail bit 0 (`FUN_400025ac`, `FUN_4000266c`). More than 0xff pages go as 0x80 + rest |
| DMA enable | +0x700 = 1 (0 for erase) |
| Status clear | +0x410 = 0xfffd |
| Reset done | +0x410 bit 13 (`FUN_40002790` waits for it) |
| Geometry read back | +0x170 page size, +0x180 spare size, +0x150 pages per block (into 0x40016ae4: page, spare, block bytes, pages per block, log2) |

The geometry of the KP's NAND: 2048-byte pages, 64 pages per block, 128 KiB blocks. Source: the updater's block buffer of 0x10000 u16 and its page step of 0x400 u16 (`FUN_405344c0`). The SD Writer itself reads it from the controller.

## Block writer `FUN_40000e68(start, count, lut, src)`

1. Fill the LUT (0x400 u16) with 0xffff.
2. For each physical block `b` from `start` while `b <= 2 · max` (max = 4 for sram code, 128 for sdram code):
   - if `NAND.PAR`+0x7c == 1, the block is good only when byte 0 of the spare area of page 0 reads 0xff (`FUN_40002a5c`; a second read of the last page can only keep it bad);
   - erase it, write all 64 pages, read them back to 0x40b20000, compare;
   - on success: `lut[i++] = b`, `src += 128 KiB`, print `writing code... remain:%03d`;
   - on any failure the block is skipped. It is not marked bad.
3. Returns 0 when `count` blocks are written, else -1 (error 0x24).

The sdram code starts at the block after the last sram LUT entry.

## Block 0 (`FUN_40001024`)

Block 0 is erased **last**, after all code blocks are written.

| Page | Content | ECC while writing |
|---|---|---|
| 0 | boot header, below; rest of the page 0x00 | ECC_ENABLE = 1, ECC_CORRECTION = 4 |
| 1 | sram LUT: u16 physical block numbers, 0xffff = unused | `NAND.PAR` +0x60 / +0x64 |
| 2 | sdram LUT, same format | `NAND.PAR` +0x60 / +0x64 |
| 3..63 | 0xff | ECC_CORRECTION = 8 |

Page 0 header (`FUN_40000ca0`), 0x118 bytes:

| Offset | Size | Content |
|---|---|---|
| 0x000 | 8 | `FUJITSU!` |
| 0x008 | 0x30 | `NAND.PAR` words 0..11 (+0x00..+0x2c) |
| 0x038 | 0x90 | `SDRAM.PAR` words 0..35 |
| 0x0c8 | 0x10 | zero |
| 0x0d8 | 0x40 | `NAND.PAR` words 12..27 (+0x30..+0x6c) |

The LUT page layout and the header size were checked byte by byte in the harness run. Each page is read back and compared. A mismatch or a failed erase of block 0 gives 0x22; a failed page write or read is ignored.

Page 0 uses a fixed ECC setting, while every other page uses the one from `NAND.PAR`. A reader that does not know the settings yet can therefore read page 0 first. With the NAND timings and DRAM values inside it, this points to the boot ROM as the reader of block 0 **(hypothesis)**.

## User updater against the SD Writer: "block 1"

The updater (`FUN_405f5c08` → `FUN_405f5a98`) writes the 16 MiB stream slot in 128 chunks of 128 KiB:
- chunk `c` is file+0x200+c·0x20000; it goes to the next physical block from **block 1** on, up to block 0xbe;
- each block is first compared with the chunk (`FUN_405342b4`). Only when it differs is it erased, written and compared again. A block that fails is skipped; the chunk goes to the next block;
- `LUT0[c] = block` for every chunk (128 entries), and for chunks 0x3c..0x3f also `LUT1[c-0x3c] = block` (4 entries; `FUN_40534738`);
- then block 0 is rebuilt (`FUN_405f585c` → `FUN_405343f4`): it reads block 0, puts LUT1 at page 1 and LUT0 at page 2, and keeps page 0, except on the "dsp full fw" paths (`FUN_405f5c08(obj, 1, 1)`: `FUN_405f7198`, `FUN_405f7bcc`, `FUN_405f8d5c`) when header u16 0x26 != 0: then page 0 = the 0x118 bytes at header+0xc0. Block 0 is compared, and erased and written only when it differs.

So both tools agree on the block 0 layout: page 0 header, page 1 the 4-entry "sram" table, page 2 the "sdram" table. Both start writing at **physical** block 1 and skip bad blocks. After the SD Writer, block 1 holds sram code. After a user update, block 1 holds chunk 0 of the stream. **Whatever boots the camera must find the code through the LUTs in block 0, not at fixed blocks.** Neither tool uses the other's numbering.

Two more facts:
- After a user update, the sram LUT points at stream chunks 0x3c..0x3f (file 0x780200..0x800200). In fw 1.31 these are three blocks of zeros and the block with the RX113 image (file+0x7e0200).
- The running firmware never reads the LUTs: the updater's tables at 0x41047a20 and 0x41001030 have no other users.

## Are the PAR contents anywhere in the update?

- `main.bin` has no copy: no `FUJITSU!` header (the only `FUJITSU` strings are the REALOS copyright), no PAR text, no table that the SD Writer could use.
- The main firmware never writes the NAND timing registers. The only code that names 0x32800000 is the raw read path (`FUN_4062b400`, `FUN_4062d5f8`). So it relies on settings made before it runs, most likely from page 0 **(inferred)**.
- The factory update files carry page 0: the 0x118 bytes at header+0xc0..+0x1d7, used when u16 0x26 != 0. In the user file fw 1.31 these bytes and 0x26 are zero.
- So `SDRAM.PAR` and `NAND.PAR` can only be rebuilt from the camera's own block 0 page 0 (the stage 4 dump), or from a factory file. One candidate: `main` writes 0x004410e0 to `0xd0001000` +0 at start-up (0x40313960), the register that `NAND.PAR` line 13 sets **(hypothesis; rejected by the real block 0, where that word is small, `docs/recovery-plan.md` "The real block 0")**.

## ShutDown and safety

`FUN_40000b24` prints `ShutDown ...`, runs a one-shot delay on timer 0 (`FUN_400018fc(36000)`) and sets bit 3 of **0xd0004000 +0**, the power monitor block (`emu/soc/devices/pmon.py`, battery-backed). The main firmware uses the same register:
- bit 3: `FUN_40477f14`, called from the "Good-bye..." power-off (`FUN_405f50f4`), the exception-log shutdown (`FUN_4074281c`, which loops for ever after it) and `PowerManagementService` (`FUN_4054f630`);
- bit 2: `FUN_40477f28`, called from `SYS_reboot` and `FUN_4054f630`.

So bit 3 is the power-off request **(inferred from the callers)**. The emulator stores the write and does nothing.

Why a no-card run stops:
1. `FUN_400018fc` leaves timer 0 stopped (TMCSR0 = 0). Timer 0 was the tick, and nothing restarts it. After the first ShutDown, the tick at 0x4001658c never changes again.
2. Every later wait on the tick never ends: `FUN_40000ad0` (inside every error print) and the waits in `FUN_40006a68`. The count-based fallback of `FUN_40006a68` needs the byte at 0x400167ef to be 1; no code writes it (it reads 0 in the emulator; the image has 0xff).
3. With no card, the first `SDRAM.PAR` read fails, so the retry `FUN_40002d84(0)` always runs. It waits 100 ticks before it looks at the card, and that wait never ends.

So a no-card run cannot reach `FUN_400012c8`, even if bit 3 did not cut the power.

With a card it is different. After one error, the flow goes on. The harness run with a short `SDRAM.PAR` shows the full NAND write after `ShutDown ...`, including block 0. The harness stubs the SD reads, so it shows the flow, not the SD driver. On the camera the reads most likely still work: the SD clock is already on, so `FUN_40002bc0` skips its tick delay, and the other SD waits end when the card answers **(inferred)**. On the camera, only an immediate power cut by bit 3 would stop it. **Never test with a card that holds a `NAND.PAR` and a `DATA.BIN`.**

## What the models stand for, and what they do not

- The card and NAND models exist so the SD Writer, and a boot from what it wrote, can be tested. They prove the file formats and the block layout, not the camera's timing, ECC or card compatibility.
- Stage 1 acceptance (d), "a damaged `DATA.BIN` is refused", cannot come from the SD Writer: it has no check. Only our own builder or test can refuse it. `tools/pfw.py sdwriter` builds the file from a checked update file (`check()` runs first) and writes `SHA256SUMS.txt`; `tools/pfw.py verify CARD [FW]` checks the files on the card against it and, with `FW`, the sdram code of `DATA.BIN` against that update file's boot stream (exit 1 on any problem; `sha256sum -c SHA256SUMS.txt` works too).
- Not modelled: SD writes, card commands beyond the list above, NAND ECC and timing registers (stored, no effect), program-only-clears-bits, interrupts of both blocks.

## Open questions

- What the sram code is. **Hypothesis A:** a first-stage loader that the ROM loads into SRAM through the page 1 LUT. Against it: after any user update that LUT points at zeros and the RX113 image, and the cameras still boot. **Hypothesis B** (the Stage 1 boot model uses it): the ROM sets up DRAM and NAND from page 0 and loads the sdram code itself through the page 2 LUT. Then the page 1 table is unused or used for something else. The stage 4 dump of block 0 and the sram blocks decides it. **Result: B** (`docs/recovery-plan.md` "The real block 0": the page 1 table points at stream chunks 0x3c..0x3f; there is no first-stage loader in NAND).
- The meaning of `NAND.PAR` words 0..11 (in page 0 but not used by the SD Writer, except +0x08 and +0x14), words 22, 23 and 27, and of all 36 `SDRAM.PAR` values. Load address, entry point and stream size are candidates for words 0..11 **(hypothesis)**.
- What glue `0x3f000000` +8 selects (0, 8, 2, 10). The main firmware writes 0x10 there.
- Whether bit 3 of 0xd0004000 cuts power at once on the camera.
- Which SD port the camera's slot is on (port 1 is tried first, then port 0).
- Real timings: the emulator's tick and timer 0 speeds are not calibrated, so the guest times above are not real seconds.

## Comparison with `hypoxic/stubby` (`[M7M]`) and Samsung M7MU PAR tables

Comparing our decoded KP `SDRAM.PAR` (36 words) and `NAND.PAR` (33 lines) against `hypoxic/stubby-1.60.1/m8m-gen-nand-metadata.sh` (`[M7M] parameter file generator`, 47 lines for M8M) and `ge0rg/samsung-nx-hacks/tools/m7mu.py` (`fimc-is-device-m7mu.h`):

- **`SDRAM.PAR` (36 u32 = `0x90` bytes):** matches Samsung M7MU `sdram_param_size = 0x90` (144 bytes, same Milbeaut M-7M DRAM controller generation; M8M `stubby` uses 89 lines for DDR3).
- **`NAND.PAR` words 0..5:** in `stubby`'s `[M7M]` generator, word 0 = flags (`0`), word 1 = SDRAM load address (`0x41000000` on M8M; `0x40000000` on KP), word 2 = SDRAM code size in 128 KiB blocks (matches `FUN_40001024`'s LUT page calculation `ceil(2 * v / 2048)`), word 4 = entry/load address, word 5 = SRAM code LUT count.
- **`NAND.PAR` words 12..27 (16 words copied to block 0 page 0 `+0xd8..+0x117`):** exact **1-to-1 positional match** with `stubby` lines 22..37:
  - word 12 = clock generator (`0x004410e0` in KP `main`, `0x03000000` in M8M stubby);
  - words 13..21 = 9 Denali timing registers (M8M stubby reference: `9, 5, 5, 1, 3, 0x143F, 0x3F, 0x1432, 0x3F`);
  - words 22..23 = `0, 0`;
  - word 24 = `ECC_ENABLE` (`1`), word 25 = `ECC_CORRECTION` (`8`), word 26 = NAND `+0xb0` (`0`), word 27 = `0`.
- **`NAND.PAR` words 28..29 (pins):** M8M uses `P37`/`P41`; on KP, pin 1 is **`P92`** (green card-access LED verified in Stage 2) and pin 2 stays `PZ1` (harmless dummy word) until read from a factory file or schematic.
- **Safety rule:** DRAM (`SDRAM.PAR`) and Denali NAND timing words are PCB- and chip-specific. M8M/Samsung values must **never** be flashed to a real KP. Real KP recovery files must be built from the camera's own Stage 4 block-0 dump (`C:\DUMP\NAND_B0.BIN`) using:

```sh
.venv/bin/python -I tools/analyze_dump.py /path/to/DUMP --build-recovery /path/to/RECOVERY_CARD
```

This extracts the camera's real 36 `SDRAM.PAR` words and 28 `NAND.PAR` header words from `FUJITSU!` block 0 page 0, pairs them with the verified stock fw 1.31 16 MiB stream + dumped SRAM code, refuses placeholder `0xdead00NN` values by default (`--allow-placeholder` lets them through, only for tests with an emulator dump), and writes `SHA256SUMS.txt` so the recovery card can be hash-checked before use (defending against the SD Writer's lack of checksums): after copying, run `tools/pfw.py verify CARD download/fwdc232b.bin` on the card itself.
