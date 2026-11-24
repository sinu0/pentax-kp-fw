# Firmware file format and the camera's update checks (fw 1.31)

Source: disassembly of the DC image in `unpacked/main.bin` (load base 0x40000000), 2026-11-25.
The validation routine runs unchanged in Unicorn in `tests/test_pfw.py` (`camera_validate`), and `pfw.updater_check()` must agree with it on every test case.
The field-by-field header table is in the `tools/pfw.py` docstring. This page covers what the camera does with the file.

## Summary

- The user update reads `C:\FWDC232B.BIN`. It checks: the file size, the firmware type, the project number, three project magic words, the "compressed" flag, the SYSV word sum of the whole file, and the decoded sub-CPU image (its project word, magic words and big-endian word sum).
- **Header 0x38 is never read by the updater.** The same goes for 0x34, 0x3c–0x44 and 0x9c–0xb0. Only 0x18, 0x24, 0x28/0x2a (shown on screen), 0x48/0x4a, 0x1f4, 0x1f6 and 0x1f8 are read. A file with the original 0x38 and a changed main passes. This was tested on a real rebuild with a changed string in `main.bin`: the camera's routine returned 1.
- The 0x38 algorithm is still unknown. It is not any sum, CRC, adler, fletcher or md5/sha prefix tried (list in the `pfw.py` docstring). The header is not written to NAND either (see below), so neither the bootloader nor the running firmware can check it later. The only remaining reader would be a path outside this file, such as the SoC boot ROM in SD-boot mode (the RX113 has a "HS error, SD BOOT mode" path).
- **The main LZ stream is not decoded or checked by the updater.** It is copied raw to NAND and decoded at boot by a loader that is not in this file. A broken main stream passes every check and then fails at boot. `pfw.pack()` guards against this: it decodes its own output and compares it in `check()`.

## User update flow

GUI `0x405595e8` ("User Firmware Update Start!!") → `FirmwareUpdateService` load `0x405f8158` → validate and write `0x405f840c`.

1. **Load** (`0x405f8158`). Each failure sets error byte `obj+0x98`, logs, and stops:
   - file not found: "FW search error!"
   - battery check fails (`0x405f8094`): "Battery NG!"
   - buffers cannot be allocated (0x1e00000 for the file, 0x20000 for the sub-CPU image, 0x20000 scratch): "Memory allocate fail!"
   - the whole file is read; it must be exactly **0x1201610** bytes (literal at `0x405f737c`): "Size error!"
   - if u16 0x1f4 != 0, 0x20000 bytes from file+0x7e0200 are decoded by the **RELC hardware decoder** (`0x409782b4`) into `obj+0x70`; otherwise they are copied raw. So the LZ format is RELC.
2. **Validate**: `IsFirmwareDataValid` `0x405f6ae4(obj, type=2)` returns (sub-CPU checks) AND (file checks). On failure: "FirmwareData Invalid!", error 2, cleanup `0x405f803c` (the error screen text is not traced). **Nothing has been written yet at this point.**
3. Sub-CPU update ("udpating cpu fw...", `0x405f617c`): the decoded 128 KiB image goes over serial to the RX113 in 128 blocks of 1 KiB. Each block has an 8-bit byte sum that the RX echoes back; a mismatch is retried 3 times. The log line is "cpu fwup checksum com err".
4. NAND write ("updating subcpu fw...", `0x405f5c08(obj, 0, 0)` → `0x405f5a98`):
   - 128 chunks of 0x20000 bytes, taken **raw from file+0x200 up to 0x1000200**, go into NAND blocks 1..0xbe. Bad blocks are skipped.
   - Each block is verified by reading it back (`0x405342b4`).
   - Block 0 keeps its boot parameters. They are replaced from header+0xc0 only in the factory path, when u16 0x26 != 0.
   - The header itself is not written.
5. Resources (`0x405f5698`): table entries (at most 128) whose name starts with `A` are written as files to the camera's file system. `B:` and `E:` (calibration) files are written only by the factory full update. Up to 3 tries.

## Checks (`0x405f6ae4`, type 2), in order

| # | Check | Code | Log on failure |
|---|---|---|---|
| 1 | Sub-CPU image u32 +0x80 == project (0x245) | `0x405f6a44` | "project number is different! : %d" |
| 2 | Sub-CPU image +0x70, +0x10000, +0x1ffc0: u32 == project·0x10001 (0x02450245), next u32 == 0xa55a5aa5 | `0x405f6a44` (table `0x40b27bc4`) | "project number is different!" / "chek data error! : %08x" |
| 3 | Sub-CPU image: sum of all 0x8000 **big-endian** u32 words == 0, unless u32 +0x7c (the fix-up word) == 0xffffffff | `0x4094ebb8` | (none, returns 0) |
| 4 | u16 header 0x24 == 2 (type: 0 KB581.BIN, 1 KB581FLD, 2 user FWDC, 3 KB581B, 4 KB581FLL, 6 KB581CPU) | `0x405f6850` | "firmware type is invalid! : %d" |
| 5 | u16 header 0x1f6 != 0 (main compressed) | `0x405f6838` | "only compressed code is supported!" |
| 6 | u32 header 0x18 == project (0x245 = 581, from `obj+0x4c`; `C:\KBCHG.BIN` can override it) | `0x405f6850` (table `0x40b27b5c`) | "project number is different! : %d" |
| 7 | header 0x1f8 (checked twice) and footer EOF-16: u32 == 0x02450245, next u32 == 0xa55a5aa5 | `0x405f6850` (table `0x40b27b70`) | "proejct number is different!" / "chek data error!" |
| 8 | SYSV sum of all LE u32 words of the file == 0, unless the footer word at EOF-4 == 0xffffffff | `0x4094ec34` (tables `0x40b27cdc/f0/d04`) | (none, returns 0) |

The version (u16 0x28 = 0x011f, u16 0x2a) is only displayed as "UPDATE VERSION 1.31" next to the current version. There is no downgrade check.

## Footer and fix-up words

- EOF-16: `0x02450245, 0xa55a5aa5, 0, fixup`. The fix-up word makes the file's LE word sum 0. The updater's sum table points at this word (offset 0x120160c), which settles which word is the fix-up. 0x38 is not one.
- The sub-CPU image has the same layout at +0x70: magic, magic, 0, then a fix-up word at +0x7c for its big-endian word sum. `pfw.pack()` now recomputes it, so an edited `subcpu.bin` stays valid. For the original data it gives back the original value.
