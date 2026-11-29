# Related Milbeaut / camera projects (looked up 2026-11-25)

Purpose: find out if the M-7M boot ROM can start from the SD card, and what the card must hold. Clones are in `/tmp/claude-1000/milbeaut-research/` (not in the project, nothing was run).

Marks: **[code]** = read in source code or a script. **[doc]** = read in the project's own prose. **[summary]** = only seen in a search summary or a fetch summary of a web page. **[guess]** = ours.

## Summary of what is useful

1. The best find is `hypoxic/stubby-1.60.1`. It is the open Milbeaut SD-boot / SD-writer kit, with the same file names as our SD Writer (`SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`) plus `SD.DAT`. It says the ROM has an SD flashing mode that runs `SD.DAT` from a FAT card. This is the Milbeaut family (M8M, GP1, SC2000), not the M-7M itself.
2. The Samsung NX mini / NX3000 use the Fujitsu **M7MU** (= M-7M family, MB86S22A). Their update file starts with a header with SDRAM and NAND parameter blocks and a flasher ("writer") at 0x40000400. This matches our `main.bin` layout. A summary says their service manuals start a recovery from SD by shorting two pads at power-up.
3. FujiMod shows a clean model of a ROM that boots from a FAT card (files, header, entry buttons). Its SoCs are Socionext-made, but not the same chip.
4. Mainline Linux M10V has the register maps (timer, USIO, SDHCI bridge) that match our emulator. It has nothing on the boot ROM.
5. No hit for the string `FUJITSU!` anywhere (GitHub code search, web search).

## 1. FujiMod (github.com/justjake/fujimod, fujimod.com)

Read: repo clone, mainly `crates/recovery/README.md`, `crates/recovery/src/*.rs`, `catalog/recovery/recipes.generated.json`, `crates/CAMERAS.md`. Site pages `/recovery` and `/safety` via fetch summary.

### Directly useful

- **[doc]** The boot ROM is "an immutable program frozen onto the mainboard". It can load the full firmware from an SD card. Fujifilm service centers appear to use it to initialize new mainboards. Not all bodies allow it (X-T1 needs board changes for dual boot). Source: https://fujimod.com/safety **[summary]**.
- **[doc]** Entry: switch off, remove and reinsert the battery, hold the model's SD boot buttons while switching on, release when the switch is ON. The ROM samples the buttons early; the catalog says when. Example: X70 = command dial press + movie button; XP4 bodies = DISP/BACK. A body in a high-performance sleep can skip SD boot, so the battery pull is needed. Source: `crates/recovery/README.md`, `crates/CAMERAS.md`.
- **[doc]** Card: FAT32 with MBR (the site says "MS-DOS (FAT), MBR"). Files in the root, names from Fujifilm service manuals' SD_BOOT packages:

  | Processor | Files |
  |---|---|
  | EXR, EXR Pro | `ffsys.bin` (512-byte ROM settings header), `ffboot.bin` (small loader), `ffuser.bin` (OS image) |
  | EXR II, X-Processor Pro | `ffsys.bin` (512 B or 2 KiB header), `ffboot.bin` (OS image) |
  | X-Processor 4 | `ffinit.bin` (ROM-run stage that sets up DRAM), `ffboot.bin` |
  | X-Processor 5 | `marble_init.bin`, `ffboot.bin` |

- **[code]** The ROM has a file API (mount, open, read, close) at fixed ROM addresses that the first stage can call (`recovery/src/xp4.rs` `FileApi`; EXR check `api.open/read in 0x80000000..0x80002000`). For EXR the ROM read length is u16 (so a small `ffboot.bin` loads a bigger `ffuser.bin`). For XP4 the ROM reads the first 4 KiB of `ffboot.bin` itself, a "fast" path reads the rest. A whole-file ROM read worked, but took about 35 s on an X-T3 against about 5 s with the fast path.
- **[code]** `ffsys.bin` is not made up. It is cut out of the official update file, so the update carries the ROM header: 512 bytes at update offset 604 (some bodies also 512 bytes at 2652, or 1024 bytes), or 2048 bytes at offset 1132 / 1156 / 1248. Header magic words (little endian u32 at +0..+0xb):
  - EXR / EXR Pro / EXR II family: `0x00ffaa55`, `0x01234567`, `0x89abcdef`. A word at +0x10 is edited from 0x300 to 0x301 to "hold power while the ROM loads ffboot.bin". At +0x18 (some bodies) a small count (2 or 8).
  - X-Processor Pro (Agate), 2 KiB: `0xffffffff`, `0`, `0x55555555`, `0xaaaaaaaa`. It is a DDR configuration.
  Source: `catalog/recovery/recipes.generated.json` `header_words`, `recovery/src/image.rs`, `recovery/src/exr.rs`.
- **[doc]** Recovery: the card boots the official firmware from RAM, shows the update screen, and the stock updater flashes the `.DAT` that sits on the card. Fujimod says this shows that a bricked body could be rescued, as long as the ROM runs.
- **[doc]** Power: the ROM can drop power; the header word above holds it on. Our RX113 analysis says the RX113 holds power on in "SD BOOT mode" anyway.
- **[doc]** Autostart: a tiny change to internal storage that boots from the card only if a bootloader file is present. It "mostly calls functions already in the boot ROM". Block 0 style "stage-1 blocks that the boot ROM loads" are rewritten by the installer (`crates/CAMERAS.md`).
- **[code]** Processors are Socionext-made family: the emulator crates use `fujimod_emulator_ip::socionext::{gpio,i2c,xdmac}`; the XDMAC comment cites Linux's Milbeaut driver. EXR II has a NAND controller at 0xFFF52000 (`emulator-exr2-storage/src/nand.rs`) and SDHCI; the XP4/XP5 bodies have SPI/NOR and a UHS-II slot. So their boot ROMs differ from ours in details.
- No boot ROM dump is in the repo (no `.rom`/`rom*.bin` file). The README for the web catalog mentions firmware dumps only for the update files. The Fujimod emulator starts from RAM images after the ROM, not from a ROM image.
- No `FUJITSU!` string, no Denali NAND, no block tables in the repo.

### Guess

- **[guess]** The Fujifilm header (`0x00ffaa55`...) is a Fujifilm-board choice, or it is the ROM's own magic of that SoC generation. Ours begins with the ASCII `FUJITSU!` and carries NAND timings and 36 DRAM words, which is the same kind of content (NAND/DRAM settings the ROM needs before it can read anything). So the ROM header idea is consistent with FujiMod, but the byte layouts are different.

## 2. EXPEED 6 projects (Nikon Z6 II)

Read: `abaeyens/qemu-expeed` (clone, `qemu/*.c`, `scripts/make_flash_image.py`, docs), the blog post (fetch summary), `xtd1145/z6ii-fw-lab` (one Chinese-language note), `LuoStickmin/D780-QEMU` README. `WonderLantern/z6-qemu` cloned, nothing on the boot ROM was found by grep.

### Directly useful

- **[code]** The Z 6 II has two EXPEED 6 SoCs with two **Cortex-A7** each (comment in `qemu/expeed6.c`), GIC-400, private base 0x04300000. It is not the same generation as M-7M (A9). The code is partly LLM-written by the author's own note.
- **[code]** Boot flash is a 64 MB **NOR** at 0x10000000 (not NAND). The firmware image is at 0x10020000. The emulator uses a 2-word stand-in loader `ldr pc,[pc,#-4]` to 0x10020000 (`scripts/make_flash_image.py`). A real loader dump can be given.
- **[doc]** z6ii-fw-lab (read the note `Flash镜像_双芯片布局与BootLoader_20261114.md`, based on a physical NOR dump): flash 0x0..0x1ffff is the "DSC BootLoader" (only 64 KiB used), firmware from 0x20000. The chain is `BootROM -> DSC BootLoader (64 KB) -> firmware at 0x10020000`. The loader initialises GPIO, PCIe and the XQD card, looks for a file named `DSC-FW` on the card (update path), prints "Program Load to 0x%08x", else runs the flash firmware. Its constants table at 0xeb40 names 0x04280000, 0x0428201c, 0x10020000. This is a note by a third party, not checked by us.
- **[code]** Register bases in qemu-expeed (to compare with ours): sysctl 0x04280000, CRG 0x04281000, GPIO 0x04282000, XDMAC 0x04251000, EXIU 0x0426f000, timer block 0x2c010000 (TIMER_0..11, GIC 172..183), UART_0 (USIO) 0x2c090000 (cites GoPro GP2 `milbeaut_usio.c`), SD_0 0x2a100000, PCIe SD BAR 0x2a810000.
- **[doc]** The Doom port is loaded over USB PTP into RAM and started as its own T-Kernel task (blog + `doc/run_doom_on_camera.md`: `scripts/usb/load_doom.py --load-sgi`). Nothing is written to flash. The blog says EXPEED 6 peripherals resemble GoPro GP1/GP2 and the author used GoPro's public kernel patches.
- **[summary]** D780-QEMU README: the first-stage boot is missing there; they ask for a SPI flash dump or a hardware UART boot log. So no boot ROM dump is public for E6/E5/E4 either.

### Guess

- Nothing here gives the boot ROM's own behaviour. EXPEED 6 boots from NOR with a loader at flash offset 0; our camera has NAND with a `FUJITSU!` header page, which is the older Fujitsu-style way.
- **[guess]** Their timer block (TIMER at 0x2c010000, channel stride 0x10) is the same Fujitsu reload timer as ours at 0x2c011000 (see section 3), and USIO at 0x2c090000 is the same family as the UART registers in section 3.

## 3. Mainline Linux, Milbeaut M10V (SC2000A)

Read **[code]** in `torvalds/linux`: `arch/arm/boot/dts/socionext/milbeaut-m10v.dtsi`, `milbeaut-m10v-evb.dts`, `arch/arm/mach-milbeaut/platsmp.c`, `drivers/tty/serial/milbeaut_usio.c`, `drivers/mmc/host/sdhci-milbeaut.c`, `sdhci_f_sdh30.h`, `drivers/clocksource/timer-milbeaut.c`.

M10V is a quad **Cortex-A7** with a GIC. It is a later chip than the M-7M (dual A9). Use the registers (block layouts), not the base addresses.

| Block | M10V base | Facts |
|---|---|---|
| GIC | 0x1d001000 (dist), 0x1d002000 (cpu) | `arm,cortex-a7-gic` |
| Clock controller | 0x1d021000 | `milbeaut-m10v-ccu`, 40 MHz xi |
| Reload timer | 0x1e000050, size 0x20, SPI 91 | channel stride 0x10: TMCSR +0 (bit0 TRG, 1 CNTE, 2 UF, 3 INTE, 4 RELD, 5 OUTL), TMR +4, TMRLR1 +8, TMRLR2 +0xc. Linux uses ch 1 as clock source and ch 0 as clock event; CSL = div 2 |
| USIO UART | 0x1e700010 (ch 1; channel stride 0x10 from 0x1e700000), SPI 141 rx / 149 tx | byte regs: SMR 0, SCR 1, ESCR 2, SSR 3, DR 4 (u16), BGR 6, FCR 12, FBYTE 14. SSR: bit0 TBI, 1 TDRE, 2 RDRF, 3 ORE, 4 FRE, 5 PE. SCR: bit0 TXE, 1 RXE, 2 TBIE, 3 TIE, 4 RIE, 7 UPCL |
| SDHCI | not in the mainline dts; the stubby config uses 0x1b010000 | standard SDHCI plus F_SDH30 vendor words: AHB_CONFIG 0x100, TUNING_SETTING 0x108, IO_CONTROL2 0x114, ESD_CONTROL 0x124, TEST 0x158 (bit 6 force card insert); Milbeaut bridge words SOFT_RESET 0x200 (bit0 RSTX), WP_CD_LED_SET 0x210 (bit2 LED_INV), CR_SET 0x220 (TOCLK unit bit 24, TOCLKFREQ 21..16, BCLKFREQ 15..8), CDR_SET 0x230 |
| Boot SRAM | 0x0, size 0x10000 | `mmio-sram`; SMP table at 0xf100: u32 per cpu, `0x12345678` = not booted; write the entry address and send an IPI |

Use for us:
- The SD host of the M-7M probably has the same F_SDH30 + bridge words at +0x100..+0x230. Our SD Writer also sets up an SDHCI. Check our `sdhci.py` for the bridge words (+0x200 soft reset, +0x220 clock config) and the "force card insert" bit (+0x158 bit 6), which is a cheap way to make the emulator report a card.
- Timer: our SD Writer uses TMCSR0 (timer 0 at 0x2c011000, reload 0x1a6). The register layout is the same as `timer-milbeaut.c`.
- No boot ROM, boot mode or U-Boot notes in mainline. Socionext's public U-Boot is for UniPhier, not M10V. The only Milbeaut boot code is `stubby` (section 5).
- Searches for "FUJITSU!" with NAND / boot / Milbeaut (GitHub code search, web search): no relevant hit.

## 4. Pentax / Ricoh

- **PentaxFirmwareTool (i-am-shodan)** **[code]**: only an XOR (`xor.key`) / checksum fixer for K-30 firmware files. `DebugID = 524` for the K-30; two "safe" string locations in the firmware (0xA02C58E8 and 0xA08E5BF8, a "create recovery fw msg" string) to keep the checksum valid. No SD loader code. The loader hook of PHDK is not in this repo.
- **PHDK** **[summary]** (Pentax Forums, "Resurrecting Pentax firmware hacking"): an open toolchain that builds a firmware image able to load user modules from the SD card, on the K-30/K-50. The hook is inside the patched main firmware, so the camera must already boot. It says nothing about a boot ROM.
- **DEVELOP.MOD** **[summary]** (forum posts): an empty upper-case file in the card root enables debug mode, together with a model-numbered file `modelnr.%03d` (K-S1 example `00077850.558`, that file holds the content). Matches the Related projects note in `docs/handoff.md`. For the KP it is not traced. The K-30 `DebugID` 524 is probably the model number of that file name **[guess]**.
- **gr3x-fw-hack (hhornbacher)** **[doc]** `docs/system.md`: GR III is "Milbeaut SC2000, quad Cortex-A7 (best guess, from the kernel config)", runs Linux 4.4 (Poky) with daemons; the repo only mocks user space in Docker. No boot ROM or SD boot content.
- **pfwtool**: not read. **K-3 III threads**: not read (login walls on pentaxforums).
- No public Pentax SD boot or service-mode boot path was found.

## 5. Other finds (not in the task list, but the strongest)

### hypoxic/stubby-1.60.1 (github.com/hypoxic/stubby-1.60.1) **[code + doc]**

"Stubby and SD based bootloader for GP1, SC2000, and other ARM Socionext Milbeaut DSC processors" (Linaro's Stubby for mb86s7x/M8M, plus SC2000 and GP1 configs). Read: `README`, `Get_data_bin.sh`, `m8m-gen-nand-metadata.sh`, `lmp.sh`, `SD*/` example files, `configs/`.

- **ROM SD flashing mode.** README: for M8M (mb86s27) copy `nand.par`, `SDRAM.PAR`, `DATA.BIN` and `SD.DAT` to the card "WITH A VFAT FILESYSTEM DIRECTLY ON THE DEVICE. The ROM does NOT understand partition tables." And: "You can also use stubby.bin as SD.DAT with the m8m in ROM flashing mode (SW3.3 ON)". So on those chips a hardware strap (a switch) selects the ROM flashing mode, and the ROM runs `SD.DAT` from the FAT card. This is a **mode pin** model, like our `[0xd0000000] & 7` guess.
- **Same files as our SD Writer.** `m8m-gen-nand-metadata.sh` is headed "[M7M] parameter file generator for internal boot loader" and "nand.par, SDRAM.PAR in 20140826_SD_writer". It writes both files with CRLF line ends, one value per line, plus two pin names `P37`, `P41`. Our SD Writer takes exactly this format. In this M8M variant `SDRAM.PAR` has 89 lines and `nand.par` 47 lines (ours: 36 and 33), so the generation differs; the idea is the same.
  - nand.par values in the generator: line 2 = DRAM load address 0x41000000, line 3 = code size in 128 KiB blocks, line 5 and 6 = 0x41000000 (load and jump address), ECC enable = 1, ECC correction = 8, "code area" 25 MiB in blocks, pins P37/P41. Block = 64 pages x 2048 bytes (the same geometry as ours). Meaning of our words 0..11 as "load address, entry, size in blocks" is therefore very likely **[guess, supported by this generator]**.
  - SDRAM.PAR values are DRAM controller timings (for DDR3 in this repo).
- **GP1 / SC2000 variant** (`SD/`, `SD-GP1/`, `SD-ES3/`): `SD.DAT` (35 KB, Thumb code for the Cortex-M0 supervisor), `boot.par` (18 lines: header 0x00010001, vector address 0x3FFE0300 twice, size 0x800, two LED pin names P24/P25 or P46/P45), `SDRAM.PAR`, `nand.par`, `pardata.par`, `DATA.bin`.
- **`DATA.bin` container (SC2000)** (`Get_data_bin.sh`): 16-byte header per part: ASCII `MILBEAUT`, u16 type, u16 param, u32 length (LE, padded to 16 bytes; type 3 padded to 2048), then the data. Type 3 = M0 supervisor code (boot region), type 4 = the main image. Our M-7M SD Writer's `DATA.BIN` has no header (older writer, `docs/sdwriter.md`).
- DRAM at 0x40000000 (same as ours), USIO at 0x1E700000+ch*0x10, SDHCI at 0x1B010000 (SC2000 config).
- Files in `RS_MILBCM0*.bin` (M0 supervisor) and `m8m-nand-SD.DAT` (65 KB, ARM code) are binary blobs in the repo. Not analysed. They might show how an `SD.DAT` begins. A dump of the first bytes of `SD.DAT`: `0048 0047 0904 fe3f` = Thumb `ldr r0,[pc,#0]; bx r0` to 0x3FFE0409 (so the loader code runs at 0x3FFE0400 on the M0 side) **[guess from 8 bytes]**.

### GetHypoxic blog (gethypoxic.com/blogs/technical/socionext-gp1-sc2000a-study) **[summary]**

GoPro GP1 (= SC2000A, "M10V"). BootROM at 0x0 reads `boot.par` and `sdram.par` as binary blobs from eMMC boot0 (0..0x800) and runs the Cortex-M0 supervisor at 0x3FFE0300; M0 initialises LPDDR, loads partitions, sets the A7 reset branch, releases the A7. Recovery: **no battery, hold the record button, apply USB power**: the ROM runs `SD.DAT` from the card; the LED never lights if the code runs. Files in the card root, DOS line ends required: `SD.DAT`, `BOOT.PAR`, `SDRAM.PAR`, `DATA.BIN`, `PARDATA.PAR` (optional `NAND.PAR`). "The ROM appears to have USB descriptors." Wrong pardata can destroy calibration. This is the same mechanism as above, on a newer chip, with a button + USB power as the entry.

### Samsung NX mini / NX3000 / Galaxy K Zoom (M7MU = Fujitsu M-7M family) (ge0rg/samsung-nx-hacks, op-co.de blog)

Read **[code]** `tools/m7mu.py`; **[summary]** blog and wiki pages.
- The update file header (1024 bytes, LE): u32 `block_size` (0x400), `writer_load_size` (0x4fc00 NX mini, 0x3fc00 K Zoom), `write_code_entry` (0x40000400), `sdram_param_size` (0x90 = 36 u32, our SDRAM.PAR), `nand_param_size` (0xe1 = 225 bytes), then 144 bytes `sdram_data`, 225 bytes `nand_data` (contains the code block size and pin-like strings "P82"), code size, code offset, version strings, a 25-word section table, user-code strings, firmware size. Source: Exynos driver `fimc-is-device-m7mu.h` as used in `m7mu.py`.
- The writer is a flasher with exFAT/FAT/SDIO code, uncompressed ARM, at file 0x400, loaded to **0x40000400**. The KP's `main.bin` has its SD Writer at 0x40000000..0x40017000. Same idea and same DRAM base.
- So the **PAR data lives in the update file header on the Samsung side**, as on the KP's factory update (the 0x118 bytes at header+0xc0 in `docs/sdwriter.md`). This supports the reading that page 0 of NAND block 0 is a copy of this header block that the ROM needs.
- **[summary]** NX3000 wiki: the service manuals of other NX cameras say that shorting two triangle pads at power-up starts firmware recovery from the SD card. Recovery USB mode enumerates as VID:PID 04c5:2003 (Fujitsu), one vendor interface, two bulk + one interrupt endpoints. So a ROM-level recovery, from SD and from USB, exists on the M7MU family. The entry was not tested by the source. Chip given as Milbeaut MB86S22A.

## What this means for the KP

1. **A ROM SD start very probably exists on the M-7M family.** Evidence: the M7MU (Samsung) service manuals' SD recovery with shorted pads **[summary]**; the stubby README's ROM flashing mode on M8M with `SD.DAT` **[doc]**; the GP1 button + USB power entry **[summary]**; our own SD Writer, a factory tool that exists to fill an empty NAND from a card. On the KP it is also started by `main` after a good NAND boot, so it proves nothing about the ROM. We have no direct proof for the KP's ROM.
2. **The entry is a hardware condition at power-up, not the RX113.** Everything above uses a strap, a switch, a pad short, or buttons + external power, sampled by the ROM. This fits our result that the RX113 does not select the boot source, and the `[0xd0000000] & 7` mode pins. Which pad or switch does it on the KP is unknown: look for two unpopulated pads or a switch on the board (**[guess]**), and the service-manual style "SD recovery" step.
3. **What the ROM reads from the card, best model:**
   - Plain FAT (16/32) in the first sector or with MBR; the stubby README says the M8M ROM wants FAT **without** a partition table (superfloppy). Our SD Writer accepts an MBR partition. Model the superfloppy first and the MBR too.
   - Root directory, 8.3 names, CRLF text parameter files: `SDRAM.PAR`, `NAND.PAR`, binary `DATA.BIN`, plus (on Milbeaut ROMs) a code file `SD.DAT`. For the M-7M the code that runs from the card may simply be the SD Writer itself (`SD.DAT`-like), loaded into SRAM and run. The KP's SD Writer at 0x40000000 is linked for DRAM, so it needs DRAM to be set up first. That is why `SDRAM.PAR` (36 values) exists: the ROM (or a tiny first stage) sets DRAM up from it, then jumps. **[guess]**
   - Model the card side as: ROM looks for `SD.DAT` in the root; if found, load it to the entry address and run. The load and entry addresses are unknown for the M-7M: GP1 uses 0x3FFE0400 on the M0 side; Samsung writer uses 0x40000400. Do not hard-code either; make them parameters.
4. **NAND boot header:** consistent with the Samsung header. The block-0 page-0 data (`FUJITSU!` + NAND.PAR words + SDRAM.PAR words) is the ROM's parameter block; stubby shows the same data as separate text files for the SD route. The meaning of NAND.PAR words 0..11 is probably load address, jump address and size in blocks (stubby generator), which would answer Hypothesis B in `docs/sdwriter.md` (ROM loads the sdram code itself through the LUT, and the LUT is the block table). The `0x118` bytes also match the Samsung `nand_data` idea. Still unproven for the KP.
5. **Registers to reuse in the emulator:** timer (stride 0x10, TMCSR/TMR/TMRLR1/2), USIO (SMR, SCR, ESCR, SSR, DR, BGR, FCR, FBYTE), SDHCI + F_SDH30 words and the bridge words at +0x200..+0x230 and force-card-insert (+0x158 bit 6), as in section 3. Bases differ per chip: the M10V and EXPEED 6 maps are not the M-7M map. The only M-7M-specific bases we know are our own (SD Writer at 0x2c011000 timer, 0x32800000 NAND, 0xd0000000 mode/clock/power).
6. **Not found:** any boot ROM dump of a Milbeaut chip; the M-7M ROM code; the byte layout of the ROM's own header; the strap on the KP board. Nothing in these projects can be run against our emulator as a ROM.

## Open tasks (updated with SD.DAT, F_SDH30, and 0xd0000000 audit)

- [x] **Check the SD Writer's own SD init (`FUN_40002d84`) for writes to +0x100..+0x230 and +0x158:** confirmed `FUN_40002d84` writes Milbeaut bridge `SOFT_RESET` (`+0x200 = 1`), F_SDH30 `ESD_CONTROL` (`+0x124 |= 0x200`), and polls standard SDHCI `PRESENT_STATE` (`+0x24` bit 16).
- [x] **Read `m8m-nand-SD.DAT` and `SD/SD.DAT` from stubby:**
  - `m8m-nand-SD.DAT` (65 752 B, ARM) is **word-for-word the same Fujitsu ARM reset prologue** as KP `main.bin` at `0x40000000` (`0xee110f10 0xe3c00001 0xe3c00004 0xe3c00a01 0xee010f10 [isb] 0xe3a00000 0xee080f17 0xee070fd5 0xee070f15`), linked at **`0x40000000`**, using the exact same timer (`0x2c011000`), Denali NAND (`0x32000000`/`0x32800000`), and FAT12/16/32 reader for `SDRAM.PAR`, `NAND.PAR`, `DATA.BIN`. This confirms that KP's embedded SD Writer (`main.bin[0:0x17000]`) IS the M-7M `SD.DAT` binary.
  - `SD/SD.DAT` (35 392 B, SC2000/GP1) is Cortex-M0 Thumb code linked at `0x3ffe0400` reading `BOOT.PAR`, `SDRAM.PAR`, `NAND.PAR`, `PARDATA.PAR`, `DEVICE.PAR`, `SECURE.PAR`, and `MILBEAUT`-headered `DATA.BIN`.
- [x] **Compare the stubby `nand.par` generator with our KP `NAND.PAR`:** documented in `docs/sdwriter.md` (1-to-1 match on words 12..27 Denali timings + ECC + pins; words 0..5 match load addr / LUT block counts).
- [x] **Look in KP firmware 1.31 for strings or code of `SD.DAT`, `BOOT.PAR`, `PARDATA.PAR`, `MILBEAUT`, and audit `0xd0000000`:** zero hits for `SD.DAT`, `BOOT.PAR`, `PARDATA.PAR`, `MILBEAUT` in `main.bin`; only 3 `FUJITSU` hits (REALOS copyright). Aligned `0xd0000000` literal readers in `main.bin`: `FUN_40006adc` (SD Writer checks `[0xd0000000] & 7` in `{0, 4}` — bit 2 = SD boot vs NAND boot), `main` (`0x40313a3c` -> `0x010041e4`), plus GPIO base computation `0xd0000000 + 0x2000` in `FUN_40034214` (CC) and `FUN_40a400ac` (DC).
- [ ] Compare the emulated SDHCI (QEMU's generic one on `-M kp`; was `emu/soc/devices/sdhci.py`) with the F_SDH30 + Milbeaut bridge words (+0x100..+0x230, +0x158 bit 6 force card insert) and add them if needed
- [ ] Check our timer device against `timer-milbeaut.c` (stride 0x10, TMCSR bits 0..5)
- [ ] Find the KP board's SD-recovery entry (pads, switch) in teardown photos or the Pentax service manual; look at Samsung NX service manuals for the "shorted triangle pads" step
- [ ] Check Fujifilm EXR II header (`0x00ffaa55 0x01234567 0x89abcdef`) against our NAND block 0 page 0 once a dump exists; look for the same words in KP data
- [ ] Read the pentaxforums PHDK and K-3 III threads for SD boot or service-mode facts (needs a browser, login walls)
- [ ] Add a "card present" model to the SD host so the real SD Writer driver can run, using the SDHCI force-insert bit
