# Pentax KP hardware notes (fw 1.31, DC image)

What the firmware expects from memory and peripherals. The level-1 emulator (`emu/core.py`) keeps the same tables as plain data (`RAM`, `MMIO`, `BOOT_STEPS`); this file explains them and is the starting point for a level-2 full-system port.

Each fact is marked by how it was found: **verified** (seen in disassembly or in an emulator run) or **inferred**.

## Memory map

Flat, virtual address = physical address.

| Range | Use | Emulator |
|---|---|---|
| 0x00fff000 +4 KB | nothing on the camera | stop page: return address of `Emu.call` |
| 0x01000000 +1 MB | low RAM: L1 page table (0x01000000), vectors (0x01004000), exception stacks | RAM |
| 0x40000000..0x80000000 | RAM, 1 GB | first 256 MB mapped |
| 0x40000000 | "SD Writer" updater stub (`main.bin` +0) | loaded |
| 0x40020000 | CC image, entry 0x40020000, runs on CPU1 | loaded, its data is not initialised |
| 0x40300000..0x41000000 | DC image code (read-only), entry 0x40300000 | loaded |
| 0x41000000..0x41300000 | DC data and bss | set up by boot init |
| 0x41300000..0x41400000 | memory shared between the two CPUs | RAM |
| 0x41400000..0x42871b08 | more DC bss (zeroed by `__scatterload`) | RAM |
| 0x44000000..0x4f000000 | not touched by boot init | `Emu.alloc` heap |
| ..0x4fff0000 | not touched by boot init | `Emu.call` stack, grows down |
| 0xc0000000..0xd0000000 | uncached alias of RAM | not mapped: an access gets a lazy zero page, not the aliased data |

MMIO ranges (all read 0 in the emulator unless a register is overridden):

| Range | Known contents |
|---|---|
| 0x20000000..0x28000000 | display and OSD 0x200c0000 / 0x200c2000, RAW codec 0x200e0000 |
| 0x2c000000..0x30000000 | UART 0x2c090050 |
| 0x31000000 +1 MB | |
| 0x32000000..0x34000000 | |
| 0x36000000..0x39000000 | |
| 0x3a000000..0x3c000000 | |
| 0x3f000000..0x40000000 | 0x3f000040, written by `main` (see Inferred) |
| 0xd0000000 +1 MB | pins 0xd0000000, boot mode 0xd0002000 |
| 0xf8000000 +2 MB | Cortex-A9 private peripherals: SCU, GIC, PL310 |
| 0xffe00000..0xffffffff | |

## Boot

CPU: Cortex-A9 MPCore. The DC image is ARM code; its libc (0x40300000..0x40312fff) is Thumb.

Real reset path at 0x40300000:
1. Copy the 16 KB L1 page table from 0x40e84000 to 0x01000000.
2. Set VBAR = 0x01004000 and the SYS stack = 0x010065b0.
3. `__scatterload` (0x40312124, Thumb): walk the table at 0x40eca2a4 with the copy handler 0x40312158 and the zero handler 0x40312174.
4. `__rt_entry` (0x4031228e, Thumb): libc init and C++ static constructors, then `main` (0x40313a3c), called from 0x40312298.

The emulator skips steps 1 and 2 and runs without the MMU:
1. CPSR = 0x3f (SYS mode), then SP = 0x010065b0. The order matters because SP is banked per mode.
2. Enable VFP: CPACR (`C1_C0_2`) = 0xf << 20, FPEXC = 0x40000000. Without it `%f` fails.
3. Run 0x40312125 until 0x4031228e (`__scatterload`, about 1.5 million basic blocks).
4. Run 0x4031228f until 0x40312298 (`__rt_entry` up to the call of `main`).

MMIO touched by steps 3 and 4: only the PL310. The routine at 0x4031246c writes the way masks 0x80, 0x40, ... 0x01 to 0xf81027bc (clean and invalidate by way), polls the register until it reads 0 after each write, then writes 0.

## Verified

| Address | What | How it is used |
|---|---|---|
| 0xf8100000 | SCU | |
| 0xf8100100 | GIC CPU interface | |
| 0xf8102000 | PL310 L2 cache controller | three sibling routines write a way mask and poll until the register reads 0: 0x4031243c uses +0x77c (invalidate by way), 0x4031246c uses +0x7bc (clean and invalidate by way), 0x403124a0 uses +0x7fc |
| 0x2c090050 | UART | `printf` (0x407425a4) sends its buffer through `uart_write(buf, len)` at 0x4050f304 |
| 0xd0000000 / 0xd0002000 | pins / boot mode | |
| 0x200c0000 / 0x200c2000 | display and OSD layer | 720x480, stride 0xb40 |

Supervisor calls: iTRON services are plain function calls. `svc` is used for a few low-level operations. A scan of the DC image for ARM `svc` words finds 59 x `svc 6`, 58 x `svc 7`, and a handful of others (0..5, 8..13, 16, 18, 99, 193). It is a raw word scan, so a few of the rare ones may be data.

Debug print state at 0x41026540 (filled by `Log_Prepare`, 0x407422fc, on the camera; by the emulator's baseline stubs otherwise):

| Offset | Field |
|---|---|
| +0x00 | mutex taken around `printf` |
| +0x10 | format buffer pointer |
| +0x25 | minimum level that `Log` (0x40741954) records |
| +0x2a | byte: send `printf` output to the UART |

Unicorn behaviour the emulator depends on (2.1.4):
- MMIO must be mapped with `mmio_map` and read 0. Lazily mapped RAM there would hang the PL310 poll.
- Writing memory does not invalidate translated code. `Emu.patch` calls `ctl_remove_cache`; a plain `Emu.write` over code that already ran has no effect.
- A block hook added after code was translated is not called for that code until `ctl_flush_tb`.
- Inside an MMIO callback the PC is the start of the current basic block, not the accessing instruction.

## Inferred

- `svc 7` locks interrupts and returns the previous state in r0; `svc 6` restores it. `main` uses the pair around `[0x3f000040] |= 0x80` (0x40313b0c..0x40313b20).
- The purpose of 0x3f000040 bit 7 is unknown.
- 0x200e0000 is the RAW codec that does the Icon.bin Huffman decoding.

## Needs a model

Nothing below is modelled yet. The emulator returns 0 for reads and logs writes.

- GIC and SCU: needed as soon as interrupts or the second CPU matter.
- A timer tick for the iTRON kernel.
- UART at 0x2c090050 as a real device (the emulator hooks `uart_write` instead).
- Boot mode and pins at 0xd0000000 / 0xd0002000: values `main` expects.
- RAW codec at 0x200e0000 (a Python Huffman model replaces it at function level).
- The uncached RAM alias at 0xc0000000.
- The file service that serves resources by path (resources are not memory-mapped).
