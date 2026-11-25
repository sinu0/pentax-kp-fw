# C:\FTest.txt, C:\FTest3.txt, C:\FTest_Nt.txt (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C is in `unpacked/decomp/_global/NET_*.c` and `unpacked/decomp/_unnamed/40a00000/`.

## Facts

- These files belong to a built-in file-system self test. It is a family of `NET_*` functions (names in `symbols.txt`, 0x40a59608 to 0x40a5b480) that print their steps with `printf`. It is not a user feature.
- `NET_foc` (0x40a59608, "file open/close"): opens and closes three paths, each in mode 0 and mode 1. The paths are `C:\FTest.txt` (0x40d9bd48, copied as the first 0x100 bytes of the path buffer), `C:\SubDir1\FTest1.txt` (0x40a5984c), `C:\SubDir1\SubDir2\FTest2.txt` (0x40a59864) and `C:\FTest_Nt.txt` (string at 0x40a59884). No data is read or written here. Helper `FUN_40a59484` (0x40a59484) prints "File Open Close Test", calls open `FUN_40a59414` and close `FUN_40a593e0`.
- `NET_frw` (0x40a59a60, "file read/write"): for `C:\FTest.txt` (second copy of the string, 0x40d9be48), then FTest1.txt, then FTest2.txt: read test `FUN_40a59788` (0x40a59788), write test `FUN_40a599d4` (0x40a599d4), read test again. It does not use FTest3 or FTest_Nt.
- `NET_seek` (0x40a59e34): uses `C:\FTest3.txt` (0x40d9bf48) and then `C:\FTest4.txt` (0x40a59fc4). On each file it runs a seek-read test `FUN_40a59d24` (offsets 10 and 300; for FTest4 -10 and -300) and a seek-write test `FUN_40a59b40` (same offsets). The seek whence values are 0, 1 and 2 (start, current, end).
- Read, per file: `FUN_40a596d0` (0x40a596d0) reads up to 256 bytes (`FUN_404c4dc4`, file service vtable +0x1c) and prints them as characters. No parsing. Output goes only to `printf`.
- Write, per file: `FUN_40a59938` (0x40a59938) builds 0x100 bytes with `sprintf("%03d", i)` (format at 0x40a59c54) and keeps the last digit. The content is `0123456789` repeated (the digit step is a reading of the code, not run). It writes it with `FUN_404c4e6c` (file service vtable +0x20). The seek-write test writes 10 bytes in the same way.
- So per file: FTest.txt is only opened (NET_foc) and read and written (NET_frw). FTest3.txt is read and written with seeks (NET_seek). FTest_Nt.txt is only opened and closed (NET_foc); the string "File Read : FAILURE" sits right after it, but it is not read by name in NET_foc.
- Open wrapper `FUN_404c4d0c` (0x404c4d0c) calls the file service from `GetFileService()`, object at +0x10, vtable +0x14. Mode 0 is passed down as 1, mode 1 as 0.
- Callers: none found. No BL/B to 0x40a59608, 0x40a59a60 or 0x40a59e34 in main.bin, no pointer to them, and no string with their names. The Ghidra index lists none. They do not run from start-up, a menu or a mode by any reference I found.

## Guesses

- `NET_`, `SW_` (e.g. `SW_lcd` 0x40a59100) names suggest a table of debug console commands (serial or wireless), run by a command name typed or sent from outside. The table itself was not found, so this is only a guess.
- Mode 0 is probably read and mode 1 write/create. The write test also opens with mode 0 first, which would then fail. Not checked.
- The test files are probably created on the card on first write (mode 1). Not checked.
- The `C:` drive is probably the SD card, as the owner says, but the drive mapping was not checked.

## Safety: does this path write to NAND or stored camera settings?

Answer: no, as far as the code shows. Not run, and `C:` mapping not verified.

- Evidence: NET_foc, NET_frw, NET_seek and their helpers only call `printf` and the file service (open 0x404c4d0c, read 0x404c4dc4, write 0x404c4e6c, seek 0x404c4f40, close 0x404c4d80). They call no settings store or NAND function.
- The data written is a fixed digit pattern, not camera state.
- No caller was found, so nothing reaches this code from static references.
- Unknown: what the file service writes to for `C:` below the vtable (it could be a FAT volume on any device).
