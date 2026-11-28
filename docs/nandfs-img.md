# C:\NANDFS.IMG writer (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C is in `unpacked/decomp/`.

## Facts

- The string `C:\NANDFS.IMG` is at 0x40555830. Only one function uses it: `FUN_40554af4` (0x40554af4, `_unnamed/40500000/FUN_40554af4.c`, line 435). It is a "Developers" menu/command handler. It draws text with `DevelopersState::OsdPut` (0x406d79a8).
- `FUN_40554af4` passes the path to `DebugService::SaveNandFsImage` (0x405ecd94, `DebugService/SaveNandFsImage_405ecd94.c`). That function does the work.
- The file is written, not read. `SaveNandFsImage` opens the path with mode 0 through the file service (vtable +0x14), writes the whole buffer (+0x20) and closes it (+0x18). Mode 0 as "create/write" is a guess from the call pattern; the read paths in the other docs use mode 1.
- The image is the NAND data read into RAM first:
  - It gets the NAND driver `DriverObjectsServer::GetDriver_2(.., 300)` (assert text `h_pcNandDriver`, line 0xcb9).
  - It reads three geometry values from the driver (FUN_40357da8, FUN_40357db8, FUN_40357db0 = fields +0x40, +0x44, +0x48). Call them N, A, B.
  - Image size = (N - 0xc0) * (A*B) * 0x200 bytes. So the last 0xc0 units are left out. What the 0xc0 units are was not checked (a guess: a reserved or boot area).
  - It allocates that size (`MemoryPool::Alloc_2`, assert `pbBuffer`), then loops N-0xc0 times calling `FUN_40357a70` (0x40357a70) with offset i*A*B and count A*B. Each call fills the buffer at i*A*B*0x200.
  - `FUN_40357a70` takes a mutex and calls `FUN_4062d378` (0x4062d378) -> `FUN_4062c5b8` (0x4062c5b8). I did not decode these. They are called with a destination buffer and look like a block read.
- Layout of the file: a raw dump of the NAND logical sectors, 0x200 bytes each, in order from sector 0. No header, no parsing. Parsing of the content: none (this code only produces the file).
- Result: on a non-zero return the screen shows "Complete!" (0x40555840), otherwise "Error occured!" (0x40555858). Before it shows "Saving NAND FS image ..." (0x40555818). Then it waits (`FUN_406d7940` polling) for a key.

### When it is called

- `FUN_40554af4` is chosen when the flag byte at param_2+0x3a is set. That flag is set in `FUN_405536ec` (0x405536ec, `_unnamed/40500000/FUN_405536ec.c`, line 395) when a script token equals `SAVE_NANDFS` (string 0x40554794). It stores 1 at `param_3+0x3a`.
- `FUN_405536ec` is called only from `ModeSetOperation::AnalyzeModeSetFile` (0x405545fc, line 63). That function reads a text file whose name is built with `C:\%08ld.%03ld` (0x405547c0, filled from two constant words in main.bin, `FUN_4073aea0` / `FUN_4073aeac`; see `docs/modeset-file.md`). It scans for `[TOKEN]` entries (up to 0x400 bytes of text; `!` or `;` stops a line) and passes each token to `FUN_405536ec`. The file is only read.
- `AnalyzeModeSetFile` is called from `FUN_405548b4` (0x405548b4). `FUN_40554af4` is called from `FUN_40556360` (0x40556360), a task loop that waits on an event flag (bit 0 = run, bit 1 = exit).
- No direct call to `FUN_405548b4` or `FUN_40556360` exists. Their addresses are stored as pointers at 0x40e0cf34 and 0x40e0cf48 in main.bin (a vtable of the `DevelopersState` object, a guess from the names `OsdPut`/`FUN_406d79xx`). They belong to `ModeSetOperation`; the start-up path is in `docs/developers-mode.md`.
- So: not a normal camera path. It runs only in a developer mode, when a `[SAVE_NANDFS]` line is in the mode-set file on the card and the Developers state runs. Same family as the `[DEBUG_MODE_EN]`, `[WAIT_S1]` tokens in the same list.

## Guess

- It is a factory/developer tool to copy the camera NAND (the file system part) to the card for analysis. The name `SaveNandFsImage` and the reverse direction (no read of `NANDFS.IMG` anywhere) agree with this.
- The `C:` drive is probably the SD card. Not checked.

## Safety: does this path write to NAND or stored camera settings?

Answer: no, by static reading. The NAND read call tree was checked on 2026-11-28; see `docs/developers-mode.md`, "SAVE_NANDFS as a stock read-only dump path". The emulator agrees (same section, "Emulator run": no NAND write before the power-off). It is not yet checked on hardware.

- Evidence: the only file operation is writing `C:\NANDFS.IMG`. The NAND driver is only used for geometry getters (plain field reads) and for `FUN_40357a70` with a destination RAM buffer. The RAM buffer is allocated and later freed (`FUN_4073d7d0`). No call to a NAND write, erase, or settings-store function appears in `SaveNandFsImage` or `FUN_40554af4`'s NANDFS branch.
- Unknown: `FUN_4062d378` / `FUN_4062c5b8` (the NAND access layer) were not fully decoded, so "read only" for them rests on their use as a fill-the-buffer call and on the function name. The meaning of the first argument 0 is unknown.
- Side effect: it writes (overwrites) `C:\NANDFS.IMG` on the card. The image is large (size above), so a card with little free space gives "Error occured!".
