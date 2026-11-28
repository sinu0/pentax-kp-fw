# Code map (fw 1.31)

Names and decompiled pseudo-C for `unpacked/main.bin`, so code for a feature can be found by grep before it is traced in the emulator.

## Regenerate

Ghidra 12.2 (needs JDK 25) is unpacked in `ext/ghidra_12.2_PUBLIC/` (from the official GitHub release zip). `ext/` is git-ignored.

```sh
tools/ghidra/run.sh                 # import + analysis + export, ~5 min
.venv/bin/python -I tools/kpsyms.py # names; the vtable and log-string sources read the export
tools/ghidra/run.sh update          # apply the new names to the analyzed program and re-export, ~3 min
```

A fresh checkout needs all three steps, in this order: the first `kpsyms.py` run (before any Ghidra export) only has the strong sources.

What the scripts do:
- `tools/ghidra/KpSetup.java` (pre-script, safe to re-run):
  - copies the scatter-loaded RAM images in place: 0x41012ab0 → 0x41200000 (0x7a838 bytes) and 0x4108d2e8 → 0x4127a838 (0x1880);
  - adds the vectors block at 0x01004000 (0x5a4 bytes from 0x4108eb80);
  - creates a function for every `symbols.txt` entry (Thumb where bit 0 is set) with `Class::Method` as a Ghidra namespace;
  - seeds a function at every ARM `push {..,lr}` / `str lr,[sp,#-4]!` in 0x40000000..0x41000000.
- `tools/ghidra/KpExport.java` (post-script): decompiles on 12 threads, writes the files below.

## Outputs

| Path | Content |
|---|---|
| `ext/ghidra-proj/kp.gpr` | Ghidra project, program `main.bin` (raw, ARM:LE:32:v7, base 0x40000000); open it in the Ghidra GUI to browse |
| `unpacked/decomp/<Class>/<func>_<addr>.c` | pseudo-C of a named function; global names are in `_global/` |
| `unpacked/decomp/_unnamed/<1 MB range>/FUN_<addr>.c` | pseudo-C of an unnamed function |
| `unpacked/decomp/index.tsv` | `addr name size callers file` for every function |
| `unpacked/decomp/strings.tsv` | `func name str_addr text`: every C string a function references, found by Ghidra's constant propagation |
| `unpacked/symbols.txt` | `name, 0xADDR` names from `tools/kpsyms.py` |
| `ext/ghidra-run.log`, `ext/ghidra-update.log` | headless logs |

## Coverage (2026-11-25)

- Ghidra finds 51,372 functions. The tree has 34,799 ARM `push {..,lr}` prologues. The rest are leaf functions and the duplicate RAM copy at 0x41200000 (about 1,000 functions, also present at the load address 0x410xxxxx).
- Analysis takes 173 s. Decompiling takes 134–152 s; 33 functions fail or time out (60 s limit).
- `symbols.txt` has 5,829 names:

  | Source | Names | Notes |
  |---|---|---|
  | asserts DC + CC | 4,177 | `File::Func` from assert call sites |
  | debug command lists | 417 | |
  | iTRON services | 88 | |
  | hand-verified | 39 | |
  | log strings | 122 new | a unique string starting with `Class::Method` names the function; a `[Tag]` string gives `Tag::fn_<addr>` (module only) |
  | vtables | 1,039 new | `Class::vfunc_<idx>`: runs of function pointers after a 0 word with a named `Class::` entry, majority class; a function seen in several classes stays unnamed |

- That is about 11 % of Ghidra's functions, or 17 % of the prologue count. The named ones are the high-level classes: services, modes, drivers. Most unnamed functions are leaves and helpers that the named ones call.
- `vfunc_<idx>` counts from the first pointer after the 0 word, so it is a slot number, not a verified C++ vtable index. Spot-checked 2026-11-28 against `unpacked/main.bin` (file offset = addr - 0x40000000): the index is the true 0-based vtable slot. The vtables have no RTTI or offset-to-top header (the words before slot 0 are zero padding), so slot 0/1 are the first two functions (likely the destructors) and nothing is skipped. Examples: `AutoExposureService` vtable 0x40e1464c, slot 5 = 0x40e14660 -> 0x408ee45c (Initialize is slot 3); `CameraInstructionService` 0x40e20728, slot 4 -> 0x406cf47c; `ContrastAfService` 0x40e0e970 (slot 2 Create, 3 Initialize); `GuiApplicationBase` 0x40e11d6c (slot 3 Initialize, Operate is slot 14 at 0x40e11da4, past the named run). Limits: the walk stops at a word that is not a function start (0 or data pointer), so later slots of a vtable stay unnamed, never mis-numbered; `StatusDisplayMode` has no named-run vtable. `_2`, `_3` suffixes mark duplicate names.

## How to find code for feature X

1. Grep names: `grep -i bitrate unpacked/symbols.txt unpacked/decomp/index.tsv`. Class folders in `unpacked/decomp/` often match a feature (`H264CodecService/`, `MovieService/`, `IconDecoder/`).
2. Grep strings: `grep -i 'bitrate\|kbps' unpacked/decomp/strings.tsv`. Menu texts, log formats and file names lead to the function that uses them.
3. Read the pseudo-C: the `file` column of `index.tsv` gives the path. `callers` ranks how central a function is; follow called `FUN_` addresses into `_unnamed/`.
4. Walk up and down the call graph in the Ghidra GUI (`ext/ghidra-proj/kp.gpr`): references to a vtable slot show which class implements it.
5. Confirm in the emulator. Run the candidate function, or the path that reaches it, with tracing on, and check that the values you see match the pseudo-C (see `docs/emu-plan.md`). Patch addresses only after this check.
6. When you name something by hand, add it to `KNOWN` in `tools/kpsyms.py`, then run `kpsyms.py` and `tools/ghidra/run.sh update`.

## Sub-CPU (RX113)

`tools/ghidra/rx.sh` imports `unpacked/subcpu.bin` as `RX:LE:32:RXv2` at 0xfffe0000 into the same project (program `subcpu.bin`) and writes pseudo-C to `unpacked/decomp-rx/` in the same layout. Ghidra has no RX processor, so the script installs the SLEIGH module `redballoonsecurity/rx-proc-ghidra` (pinned commit) into `ext/ghidra_12.2_PUBLIC` first. `tools/ghidra/RxSetup.java` adds the RAM and I/O blocks, functions at both vector tables and the names in `tools/ghidra/rx113-names.txt`; `rx.sh update` re-applies them. What the code does: `docs/rx113-boot.md`.
