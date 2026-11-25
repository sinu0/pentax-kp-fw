# C:\Debug.txt (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C: `unpacked/decomp/_unnamed/40300000/FUN_403fdde4.c`.

## Facts

- The string `C:\Debug.txt` is at 0x403fe054. Only one function refers to it: `FUN_403fdde4` (0x403fdde4, 344 bytes). It has no symbol name.
- It sits between `BackEndProcessRecipe::GetDisableReleaseLinkPrevHold` (0x403fdd1c) and `FUN_403fdf3c`, so it is in the `BackEndProcessRecipe.cpp` area (image pipe code).
- It does not open, read or write any file. It only fills one slot of a table of "dump file" entries in RAM.
- Signature: `FUN_403fdde4(this, index)`. The slot is `FUN_404746a0(this + 0x3400, 0)` = `this + 0x3400 + 0x22a8` (0x404746a0; slot size 0x60 bytes). Note: it always takes slot 0.
- Slot layout (from this function and from `FUN_40430fbc`): +0 length, +4 buffer address, +8 file name (copied with `FUN_40740afc`, a strcpy).
- A `switch(index)` picks the name. Index 4 is `C:\Debug.txt`:
  - length = `FUN_406fe708(this + 0xe474, 0)` (0x406fe708): `end[0] - start[0]` of a buffer table with 5 entries.
  - buffer address = `FUN_406fe6f4(this + 0xe474, 0)` (0x406fe6f4): `start[0]`.
  - Other indexes: 0 `C:\Main.jpg` (0x403fe020), 1 `C:\Sub.jpg`, 2 `C:\Thumb.jpg`, 3 `C:\Comp.raw`, 5 `C:\Bayer1.raw`, 6 `C:\Bayer2.raw`, 7 `C:\Dark.raw`, other `C:\DevI%03d.jpg` (0x403fe090).
- Direction: this function only describes data that is to be written out (a RAM buffer plus a name). The entry is a write entry. No read of Debug.txt was found anywhere in main.bin.
- Callers: none found. A scan of main.bin for BL/B to 0x403fdde4 and for the pointer 0x403fdde4 gives no hit (the same scan finds the callers of neighbouring functions). The Ghidra index also lists 0 callers. The string is not referenced from anywhere else (no literal-pool word for 0x403fe054).
- Text format: none parsed. Debug.txt is not parsed by this code. Nothing in this function interprets its content; the content is the raw bytes of the RAM buffer at `this + 0xe474`.
- The table consumer that writes such entries is `FUN_40430fbc` (0x40430fbc): for each of 4 slots it builds a name with `sprintf("C:\%s%04d.raw")` (format at 0x40431120), opens it through the file service (vtable +0x14, mode 0, handle out), writes the buffer with vtable +0x20, closes with +0x18. It is called from `FUN_4043138c` (0x4043138c) at 0x404315dc.
- `BackEndProcessRecipe::SetupImagePipe` (0x403f9ebc) uses the same table (`this + 0x3400`) and logs "[SysParam] Store Bayer H %d V %d" (0x403fcc38). So the family is "store debug raw data to the card".

## Guess

- The buffer at `this + 0xe474` is a debug text log kept by the image pipe, and Debug.txt would be its dump next to the Bayer/Dark raw dumps. Not verified.
- `FUN_403fdde4` is probably dead code in this build, or reached in a way the scans missed (for example a jump table or a computed address). Not verified.
- It does not match `FUN_40430fbc` cleanly: that writer formats `C:\%s%04d.raw` from the slot name, which would not make sense with a name like `C:\Debug.txt`. So the two may not belong together. Not resolved.
- When it runs (start-up, menu, a mode): unknown. No caller found, so no trigger can be named. If it is used at all it would be in the capture path (image pipe), not start-up or a menu. That is a guess.

## Safety: does this path write to NAND or stored camera settings?

Answer: no (for the function found), with the limits below.

- Evidence: `FUN_403fdde4` only writes into a RAM slot (`this + 0x3400 + 0x22a8`). It makes no file call, no settings call, no NAND call.
- It has no caller, so it cannot run from static references.
- The only related writer, `FUN_40430fbc`, writes file data through the file service to a `C:\...` path. It does not call any settings store.
- Unknown: which device drive `C:` is (SD or internal NAND). Not checked. This writer would write a file only if the slot table were filled and the writer reached.
