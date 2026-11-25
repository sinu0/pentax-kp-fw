# When the camera enters the Developers application (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C is in `unpacked/decomp/`. Read `docs/modeset-file.md` first. Short answer: it is not started by a file on the card. The card files only take effect after the camera has already been put in Developers mode by flags that live outside the card.

## Facts: who decides

- Call chain at start-up: `Scheduler::Perform` (0x404aa510) -> `FUN_404aa170` (0x404aa170, logs "StartupMode : ...") -> `FUN_404e1770` (0x404e1770). `FUN_404aa170` calls `FUN_404e1770` twice: after the normal start-up check, and in the `StartupMode : DspOnly` branch. Emulator: `FUN_404aa170` is entered at 832 ms and `FUN_404e1770` at 839.7 ms, once.
- `FUN_404e1770` branch 1: `if (FUN_404e66f0(sched+8) && FUN_404ddf90(sched+0x1c, state))` then `BuildOrderDevelopers(.., 1)` plus `BuildSubOrderIdle`, and return.
- `FUN_404e66f0` (0x404e66f0) -> `FUN_40416e2c` (0x40416e2c): true if the word at +0x18 of a flag block equals the magic 0x5aa5a55a (`DAT_40417264`). The same block has more magic flags: +4 (`FUN_40416d50`), +8, +0x10 (`FUN_40416dd4`), +0x28, +0x3c, +0x40, +0x44 and others. Setters `FUN_40416e18` (+0x18), `FUN_40416dc0` (+0x10), `FUN_40416d68` (+8) store 0x5aa5a55a for "on" and 0xffffffff for "off".
- That block belongs to `DebugService` (0x405e6a88; it asserts `m_pcSharedMemory != NULL`, assert strings at 0x405e68e4..). `FUN_405e709c` (0x405e709c) resets all its flags to 0 and `FUN_405e6d04`/`FUN_405e6c64`/`FUN_405e6bdc` are one-argument wrappers on +0x18/+0x10/+8.
- `FUN_404ddf90` (0x404ddf90): gets the Developers application (`FUN_404dddb4(sched+0x1c, 1)` -> `ApplicationCreator::GetApplication`), then `FUN_40532050` (0x40532050). That asks the start-up info object `state` (vtable slot +8, a "is item set" query) for item 0 and item 0x31. Both must be true. What items 0 and 0x31 mean was not traced.
- Branch 2 (reached only if `FUN_404e66e0` (+0x10 flag) or `FUN_404e66bc` (+4 flag) is true, or `state` item 0x34 is true): script branches, then `FUN_404ddf60` (0x404ddf60) -> `FUN_40532028` (0x40532028) -> `FUN_40553344` and `FUN_4055491c`. If that returns non-zero, `BuildOrderDevelopers(.., mode = 1)` with mode 0 as the last argument.
- `BuildOrderDevelopers` (0x404e1680) passes the mode to `FUN_40532260` (0x40532260), which picks the first state: 0 `FUN_405529a0`, 1 `ModeSetOperation` (`FUN_40553344`), 2 `FUN_408d06ec`, 3 `FUN_408ce8a4`, 4 `FUN_40559498`, 5 `FUN_40552dc4`. `eDevelopersMode` is therefore either the constant 1 (branch 1) or the out value of `FUN_40532028`, which is only ever 0 or 1 (set at 0x40532028). Nothing in these two paths produces 2..5. Those modes need another caller of `BuildOrderDevelopers`; none was found (it has one caller, `FUN_404e1770`).
- Nothing in this chain reads a setting or a card file to choose the mode. The only card access is in `FUN_4055491c`, and it runs inside branch 2 only.

## Facts: `C:\DEVELOP.MOD` (reader `FUN_4055491c`, 0x4055491c)

- Gate 1: `C:\00078380.581` must exist (file info only, any size, even empty). Gate 2: `C:\DEVELOP.MOD` must exist and have a non-zero size.
- It is read whole. `FUN_408ce7ac` (0x408ce7ac) copies the data into the object only if the size is exactly 10 bytes (a memcpy, `FUN_40748d9c`); other sizes leave the object empty.
- `FUN_408ce7bc` (0x408ce7bc) compares those 10 bytes (`FUN_4030b7cc`, memcmp) with two fixed 10-byte values, read from main.bin through the literal pointers at 0x408ce830 and 0x408ce834:
  - value A at 0x40a9266b: `07 01 2c 1f 10 03 1e 16 05 2d`, stores 1 at object+0xe and returns 1.
  - value B at 0x40a92675: `07 1a 02 0a 19 18 1b 1c 05 11`, stores 2 at object+0xe and returns 1.
  - anything else returns 0.
- So the file is a 10-byte key, raw binary (not text), and only these two contents pass. These are probably obfuscated strings; I did not decode them (the 0x40554cd0 name used `~b ^ 0xd6`; the same was not tried here).
- What it changes: only the return value of `FUN_4055491c` (0/1) that makes `FUN_40532028` give mode 1. The stored byte +0xe (1 or 2) is in the object from `FUN_408ce764`; its readers were not looked for. Guess: it is a "developer level" (1 or 2).

## Facts: what was seen in the emulator

Command: `.venv/bin/python -I tools/kpemu.py soc run --cores 2 --ms 2500 --set sdcard=DIR --set uart=- --trace OUT.tsv`. Scratch dirs under `/tmp/claude-1000/dev/`: a = empty card; b = `00078380.581` with one line `[INFORMATION]`; c = b plus `DEVELOP.MOD` = value A; d = b plus `DEVELOP.MOD` = value B.

- All four runs are identical: `New Mode Id 259` at 1143.8 ms, `New Mode Id 1` at 1271.2 ms; the 4 function traces (9479 functions each) are byte-identical.
- `FUN_404ddf90`, `FUN_404ddf60`, `FUN_4055491c` and `FUN_405548b4` were never entered. `FUN_404e66f0` was entered once (839.7 ms) and returned false; `FUN_404e66e0` and `FUN_404e66bc` returned false, and the `state` query for item 0x34 was false, so `FUN_404e1770` returned early.
- So with a normal start-up the camera never looks at `DEVELOP.MOD` or the mode-set file, with any of these files. Putting the files on the card does not by itself change the boot.

## Not done / guesses

- Guess: the flag block (+0x18 etc.) is shared memory filled from outside the main CPU or by a factory/service tool (the name `m_pcSharedMemory`, the 0x5aa5a55a magic). Who writes it at power-on (sub-CPU message, a key combination, a RAM block kept across reset) was not traced.
- Not traced: meaning of `state` items 0, 0x31, 0x34; what sets the +4/+0x10/+0x18 flags outside `FUN_405e709c`; any caller that would give modes 2..5; a test with the flag +0x18 forced in the emulator (the next experiment: write 0x5aa5a55a to it and also make the two `state` items true, then see whether `New Mode Id` changes).
