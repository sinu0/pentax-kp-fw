# Level-1 function emulator: plan (fw 1.31)

Source: Fable planner recon, 2026-11-24/25. Addresses verified by disassembly or an in-memory Unicorn prototype unless marked "inferred".

## 1. Corrections to the starting assumptions

- `main.bin` is three images, each linked at file offset + 0x40000000:

  | Offset | Image | Notes |
  |---|---|---|
  | 0x000000 | "SD Writer" updater stub | prints the `SD Writer` banner, contains FAT code |
  | 0x020000 | CC image (`cmd_cc.txt` symbols) | entry 0x40020000, runs on CPU1 |
  | 0x300000 | DC image (`cmd_dc.txt` symbols) | entry 0x40300000; GUI, movie, icons |

- iTRON services are plain function calls, not SVCs. There are about 169 `svc` sites: `svc 7` / `svc 6` are IRQ lock / restore (inferred).
- Icon.bin Huffman decoding runs in the hardware RAW codec. A Python model replaces it (section 3).
- `python -I -m ...` does not work, because `-I` drops the current directory from `sys.path`. Use a single entry script, `tools/kpemu.py`, that inserts the repo root itself.
- The venv has no PIL or numpy. Write PNGs with `zlib` + `struct` and add no dependencies.

## 2. Verified platform facts

### CPU and boot (DC image)

- Cortex-A9 MPCore: PL310 at 0xF8102000, SCU at 0xF8100000. Use `UC_CPU_ARM_CORTEX_A9`.
- Reset at 0x40300000:
  - copies a 16 KB L1 page table from 0x40e84000 to 0x01000000;
  - sets VBAR = 0x01004000 and the SYS stack = 0x010065b0;
  - runs `__scatterload` at 0x40312124 (Thumb), then `__rt_entry` at 0x4031228e (Thumb), which calls `main` at 0x40313a3c from 0x40312298.
- The scatter table is at 0x40eca2a4. The copy handler is 0x40312158 and the zero handler is 0x40312174. Entries:
  - copy 0x41012ab0 -> 0x41200000, size 0x7a838
  - copy 0x4108d2e8 -> 0x4127a838, size 0x1880
  - copy 0x4108eb80 -> 0x01004000, size 0x5a4
  - zero 0x41012ab0 +0x1ce990
  - zero 0x4127c0b8 +0x40bd8
  - zero 0x010045a4 +0x200c
  - zero 0x41360000 +0x2af0
  - zero 0x41363800 +0x210
  - zero 0x41400000 +0x870000
  - zero 0x41d00000 +0xb71b08
- C heap: 0x412bcca0..0x412dcca0. libc `malloc`: 0x403059f9.
- Code is ARM mode. The libc at 0x40300000..0x40312fff is Thumb.

### Memory map (flat, VA = PA)

| Range | Use |
|---|---|
| 0x01000000 +1 MB | low RAM: page table, vectors, exception stacks |
| 0x40000000..0x80000000 | RAM. DC code is read-only at 0x40300000..0x41000000; data is at 0x41000000..0x41300000 |
| 0x41300000..0x41400000 | inter-CPU shared memory |
| 0xc0000000..0xd0000000 | uncached RAM alias |

MMIO ranges:
- 0x20000000..0x28000000
- 0x2c000000..0x30000000
- 0x31000000 +1 MB
- 0x32000000..0x34000000
- 0x36000000..0x39000000
- 0x3a000000..0x3c000000
- 0x3f000000..0x40000000
- 0xd0000000 +1 MB
- 0xf8000000 +2 MB
- 0xffe00000..end

### Peripherals

| Address | Peripheral | Source |
|---|---|---|
| 0xF8100000 | SCU | |
| 0xF8100100 | GIC CPU interface | |
| 0xF8102000 | PL310 | +0x77c and +0x7bc are polled until 0 |
| 0x2C090050 | UART | |
| 0xD0000000 / 0xD0002000 | pins / boot mode | |
| 0x200C0000 / 0x200C2000 | display and OSD layer | 720x480, stride 0xB40 |
| 0x200E0000 | RAW codec | inferred |

### Resources

Resources are not memory-mapped. The firmware reads them by path through a file-service vtable: Open +0x14, Close +0x18, Read +0x1c, GetSize +0x28. The data lands in a heap buffer.

### Prototype results

- Init without the MMU or reset code takes 0.13 s:
  1. Set CPSR = 0x3f first, then SP = 0x010065b0 (SP is banked).
  2. Enable VFP: `C1_C0_2 = 0xf<<20`, `FPEXC = 0x40000000`.
  3. `emu_start(0x40312125, until=0x4031228e)`.
  4. `emu_start(0x4031228f, until=0x40312298)`. This runs libc init and the C++ static constructors; without it `%f` breaks.
- MMIO must read 0 by default (`uc.mmio_map`). If MMIO is lazily mapped as RAM, the PL310 poll hangs.
- Stub dispatch: one `UC_HOOK_BLOCK` and a dict lookup keyed by `addr & ~1`. The stub sets r0 and jumps to PC = LR. Nested `emu_start` with `context_save`/`context_restore` works.
- Never stub by address range. 0x4033cedc is libc div10; stubbing it breaks `%d`.

### Known functions (DC image)

| Address | Function |
|---|---|
| 0x407425a4 | debug `printf`. State at 0x41026540: +0x10 buffer pointer, +0x2a UART-enable byte |
| 0x4050f304 | UART write(buf, len) |
| 0x4030b511 | `vsprintf` (Thumb) |
| 0x40740b4d | `sprintf` (Thumb) |
| 0x40741954 | `Log(level, cat, fmt, ...)` |
| 0x407426b8 | second log variant (inferred) |
| 0x40742290 | `assert(cond, expr, file, line, [sp]=func)`. 7440 call sites; returns after logging |
| 0x40743b60 | assert with message |
| 0x40743c98 | `new` |
| 0x40743d5c | `new[]` |
| 0x40743d38 | `delete` |
| 0x40743dbc | `delete[]` (inferred) |
| 0x4073d680 | `MemoryPool::Alloc` |
| 0x407345b8 / 0x407346c0 | `Mutex::Lock` / `Mutex::Unlock` |
| 0x40740e74 / 0x407410ec / 0x40741154 | `EventFlag::Create` / `Clear` / `WaitOr` |
| 0x4073f9c0 | `memcpy` |
| 0x40748835 | `memclr` (Thumb) |
| 0x40748d6c / 0x40748b40 | unsigned / signed divide |

- Debug commands have the signature `int cmd(int argc, char **argv)`.
- Service locators return package structs that system init fills in:
  - 0x403ee184: debug service, `[+4]` is the debug object
  - 0x4073f0c0: file service
  - 0x403f1800: back-end pipeline

### iTRON services

Each service first calls an empty trace hook (0x4073fd14 or 0x4073fd18) with `(class, -fncd)`, using µITRON 4.0 function codes. The scan for that pattern found:

del_tsk=0x40327328 ext_tsk=0x40316bb4 ter_tsk=0x40316488 slp_tsk=0x40426768 tslp_tsk=0x40331e0c wup_tsk=0x40426848 can_wup=0x40331d20 sus_tsk=0x40316348 rsm_tsk=0x403e46c4 dly_tsk=0x4046c4d0 del_sem=0x403e437c sig_sem=0x4049073c wai_sem=0x404c75ec pol_sem=0x403e441c del_flg=0x4046c270 del_mbx=0x4034bd5c set_tim=0x40315860 get_tim=0x40490838 del_cyc=0x4034c07c sta_cyc=0x403e47b8 stp_cyc=0x403e48a8 rot_rdq=0x4031578c get_tid=0x40316954 loc_cpu=0x403e45f0 unl_cpu=0x403e462c dis_dsp=0x4043eacc ena_dsp=0x4043eb2c sns_ctx=0x40331c84 sns_loc=0x40326e88 ref_sys=0x40331c04 ref_cfg=0x403e4160 del_mtx=0x403155bc unl_mtx=0x40326da0 del_mpl=0x404c734c del_alm=0x4034bfd8 stp_alm=0x4034c1fc acre_tsk=0x40326f38 acre_sem=0x403e42a4 acre_flg=0x4046c194 acre_mbx=0x4034bb68 acre_mtx=0x40315404 acre_mpf=0x4034da7c acre_mpl=0x4049062c acre_cyc=0x4034bec8 acre_alm=0x4034bdec tloc_mtx=0x40326b08

The flag, mailbox and get_mpl families use other hook variants in 0x4073fd10..0x4073fe40.

## 3. Deliverables already proven in the prototype

**4a printf.** `printf` at 0x407425a4 produced `hello KP: 1234 0xDEADBEEF Z  3.14|\n`. Required stubs:
- `sns_ctx` returns 0;
- mutex lock and unlock return 0;
- a sink on 0x4050f304;
- the two state-struct pokes.

With `Log` stubbed as a nested `vsprintf`, `assert` produced `Assertion failed : ' x != 0 ' on DspCore` and `at Test.cpp:123:TestFunc()`.

**4c bitrate.** `GetTargetBitRate` is 0x409aa9fc and `GetMaxBitRate` is 0x409aaad0. Both take `(this, res, type, fps)`.

| res | target base | max |
|---|---|---|
| 0 or 3 | 21000 | target * 10/9 |
| 1 | 14000 | target * 18/10 |
| 2 | 8000 | target * 2 |

- type 1: `base * (fps > 30 ? fps/2 : fps) / 30`
- type 2: `fps <= 30 ? base*fps*571/30000 : base*fps/60`
- type 3: `base*fps*381/30000`
- When the debug flag (0x405e7054) is set, base = 800 and max = target * 2.
- Spot values for type 1, fps 30 (target/max): 21000/23333, 14000/18200, 8000/16000.
- The meaning of `res` and `type`, and the units, are unknown.

**4b icons.** `IconDecoder::IconDecode(this, id)` is at 0x4099ce0c.

Index table at 0x40d90970 (pointer at 0x4100fd48). Each entry is 20 bytes, `<IIIIHH`: offset, streamLen, decodedSize, cacheOffset, w, h. Ids run 1..1239.

Decoding has two stages:
1. **Zero-RLE** (software, runs natively): bytes are copied as-is; `00 nn` expands to nn zero bytes. Stop after streamLen bytes.
2. **HuffmanDecode** at 0x4099cc1c, signature `(this, src, dst, srcLen, [sp]=decodedSize, [sp+4]=0)`. It posts to the RAW codec pipe and waits on a flag. Replace it with this model:
   - bits are read MSB-first;
   - categories 0..8 have code lengths `[1,5,5,4,4,4,4,4,3]` and 12-bit left-aligned codes `[0x000,0x800,0x880,0x900,0xa00,0xb00,0xc00,0xd00,0xe00]` (tables at 0x40d96a62 and 0x40d96a50);
   - after the category come that many bits, with the JPEG sign rule;
   - `pixel = (prev + diff) & 0xff`, with one predictor running through the whole stream and no row reset.

Output is 8-bit palette indices, w*h bytes. In 11 icons decodedSize is padded to a multiple of 32; take the first w*h bytes.

The model was checked on all 1239 icons: every stream ends exactly at the next icon's offset. Icon 2 is a 64x48 face glyph with 16 values; icon 1 is 720x384.

`IconDecoder` object layout:

| Offset | Field |
|---|---|
| +0x08 | 0x60-byte codec config |
| +0x10 | RLE temp buffer |
| +0x14 | Huffman output buffer |
| +0x18 | cache base (~9.2 MB) |
| +0x20 | loaded flag |
| +0x24 | pointer to Icon.bin bytes |
| +0x28 + 8*id | `{u8 done, u32 addr}` |

Related functions:
- `DrawTool::DrawIcon` 0x4096e344
- `DrawTool` 0x409bc550
- `LoadFontData` 0x4096c558
- `RunLeEngine` 0x4096c890

Top-down GUI is fragile. `GUI_disptest` (0x4037b71c) dies on NULL singletons, so work bottom-up from leaf functions.

## 4. Design (KISS)

- One `Emu` class. No MMU and no reset code; each CLI process is a fresh emulator. State leaks between calls inside one process.
- Stubs are a dict `{addr: fn}`; the last registration wins. For a fake vtable slot: `a = emu.alloc(4); emu.stub(a, fn)`.
- Targets: `tools/kpemu.py <target>` imports `emu.targets.<target>` and calls `main(argv)`.
- Faults:
  - an unmapped data access is logged and a zero page is mapped lazily;
  - executing below 0x00fff000 or in unmapped memory raises `EmuError`.

### File layout and owners

| File | Owner |
|---|---|
| `tools/kpemu.py` (sole entry point) | C0 |
| `emu/__init__.py`, `emu/targets/__init__.py`, `emu/stubs/__init__.py` (empty) | C0 |
| `emu/core.py` | C0 |
| `docs/mmio.md` | C0 creates it, then E owns it |
| `tools/kpsyms.py` (writes `unpacked/symbols.txt`, gitignored) | A |
| `emu/stubs/itron.py`, `emu/targets/survey.py`, `docs/survey.md` | B |
| `emu/targets/bitrate.py` | C |
| `emu/targets/icon.py`, `emu/png.py` | D |
| `emu/targets/bootprobe.py` | E |

### Core API (frozen)

```python
class Emu:
    def __init__(self, trace=False)        # map, load, hooks, boot_init, baseline stubs
    out: list[str]                         # captured printf/log text
    events: list[tuple]                    # (kind, pc, addr, value); kind in mmio_r|mmio_w|unmapped|stub|svc
    def alloc(self, size, data=b"") -> int # zeroed bump heap from 0x44000000
    def read(self, addr, n) -> bytes; def write(self, addr, data); def r32(self, addr) -> int; def w32(self, addr, v); def cstr(self, addr) -> str
    def resolve(self, name_or_addr) -> int; def sym(self, addr) -> str   # nearest "name+0x.."
    def call(self, target, *args, budget=50_000_000, timeout_s=10) -> int  # r0-r3 + stack; str/bytes args auto-copied
    def argv_call(self, target, *words) -> int                            # f(argc, argv)
    def stub(self, target, fn=None, ret=0)  # fn(emu) -> int|None
    def arg(self, i) -> int                 # i-th argument inside a stub
    def mmio(self, addr, read=None, write=None)  # per-register override; default read 0, write logged
class EmuError(Exception)                   # budget, timeout, fault; message carries pc symbol + last 32 blocks
```

## 5. C0 core (sequential, blocks B–E)

Steps:
1. Map memory:
   - 0x00fff000 as a stop page;
   - 0x01000000 +1 MB;
   - 0x40000000 +256 MB.

   Load `unpacked/main.bin`. If it is missing, print "run tools/pfw.py". `mmio_map` all MMIO ranges.
2. Hooks:
   - lazy map on unmapped access;
   - SVC: 7 returns r0 = 0, 6 is a no-op, others are logged;
   - block hook: a ring of the last 32 blocks, stub dispatch, the low-PC fault, and with `--trace` a log of each known function entry.
3. Boot init as in section 2.
4. Baseline stubs:
   - `sns_ctx` returns 0;
   - `get_tid` writes `*r0 = 1` (u16);
   - mutex lock and unlock return 0;
   - `new` and `new[]` return `alloc`; `delete` and `delete[]` are no-ops;
   - UART write appends to `out`, plus the printf state pokes;
   - both log functions run a nested `vsprintf`, with the va_list built from r3 and the caller's stack words.
5. Symbols: load `cmd_dc.txt`, `cmd_cc.txt` and, if present, `unpacked/symbols.txt`.
6. CLI commands:
   - `call <name|addr> [args] [--argv] [--trace] [--budget N]`
   - `selftest`
   - `<target> ...`
7. Write the initial `docs/mmio.md` from section 2.

Acceptance: `.venv/bin/python -I tools/kpemu.py selftest` exits 0 and checks that:
- the printf string from section 3 is produced;
- the assert text includes `Test.cpp:123:TestFunc()`;
- `call 0x40748d6c 1000 7` returns 142;
- `call 0x40000348` (a `b .` loop) raises a budget `EmuError`;
- an unmapped read is logged and execution continues.

## 6. Parallel work packages

### A. Symbol recovery (static, can run alongside C0)

Steps:
1. For every call to 0x40742290 or 0x40743b60, read the function-name string stored to `[sp]` and the file string in r2. Name the enclosing function (nearest preceding `push {..,lr}`) `File::Func`; on a conflict use the most frequent name.
2. Add the iTRON names, extended to all trace-hook variants.
3. Add the known functions table.

Acceptance: `.venv/bin/python -I tools/kpsyms.py` exits 0 and writes at least 2000 unique addresses, including:
- `GetMaxBitRate` at 0x409aaad0
- `IconDecode` at 0x4099ce0c
- `HuffmanDecode` at 0x4099cc1c
- `get_tid` at 0x40316954

### B. iTRON stubs and command survey

Steps:
1. `itron.install(emu)` registers the address table above plus any new finds.
2. Stub behaviour:
   - `acre_*` return fresh ids > 0;
   - the `get_mpl`/`get_mpf` families write `alloc(size)` to the out pointer;
   - flag waits write the pattern and return 0;
   - `get_tim` returns a counter;
   - sleeps return at once;
   - `sns_*` return 0;
   - everything else returns 0 and is logged.
3. `survey` runs each `cmd_dc` command in a fresh `Emu` with `argv = [name]`, a 5M budget and a 5 s limit. For each one it records the status (ret / budget / fault + pc symbol), the output, and the MMIO pages and stubs it hit. It prints a TSV and writes `docs/survey.md`.
4. Skip `cmd_cc`, because CC data is not initialised.

Acceptance: `.venv/bin/python -I tools/kpemu.py survey` exits 0, prints one row per command with no traceback, and ends with the summary `N ret / N budget / N fault`.

### C. Movie bitrate table (4c)

Steps:
1. Local stubs:
   - 0x403ee184 returns a fake package whose `[+4]` is a fake object;
   - 0x405e7054 returns 0 (or 1 with `--debug-flag`).
2. Call both functions over res 0..3, type 1..3 and fps 24/25/30/50/60, and print the table.
3. Label `res` and `type` by tracing callers of 0x409aa9fc / 0x409aaad0 and `GetMovieResolution` (string 0x40b2a00b, literal ref 0x4050771c).

Acceptance: `.venv/bin/python -I tools/kpemu.py bitrate --check` exits 0 and checks the base values and the spot pairs.

### D. Icon decoder to PNG (4b)

Steps:
1. Write a pure-Python reference decoder.
2. Build a fake `IconDecoder` and copy Icon.bin into guest memory.
3. Stub 0x4099cc1c with the Python model.
4. Run `IconDecode` natively.
5. Find the palette in `DrawIcon`/`DrawTool` (a 256-entry table, or CLUT writes at 0x200C2xxx). Fall back to grayscale and say so.
6. `emu/png.py` writes RGBA PNGs with zlib.
7. CLI: `icon <id>|all --out PATH [--check]`.

Acceptance: `icon 2 --out <path> --check` exits 0 and writes a 64x48 PNG. Emulator output must equal the reference for ids 1, 2, 3, 10, 58, 463 and 1239, and `icon all --check` must finish.

### E. Boot probe and MMIO notes (bridge to level 2)

Steps:
1. Run DC `main` (0x40313a3c) under a budget with MMIO logging.
2. Summarize per 64 KB block: first PC symbol, read/write counts, sample values, and polling loops.
3. Maintain `docs/mmio.md` with these sections: memory map, boot, verified, inferred, needs a model.

Acceptance: `bootprobe --budget 20000000` exits 0 and lists the 0xf8102000 and 0xd0002000 blocks; `docs/mmio.md` has all five sections.

## 7. Parallelism rules

- C0 lands before B, C, D and E. A is independent.
- The `Emu` API is frozen. A work package that needs a core change asks the integrator; it never edits `emu/core.py`.
- `docs/mmio.md` has a single writer (C0, then E). `docs/handoff.md` is written only by the integrator.
- `itron.install(emu)` is opt-in.
- Rules for every work package:
  - no `pip install`;
  - no `python -m`;
  - no git commits;
  - only edit your own files.

## 8. C0 handback notes (read before starting B–E)

**API and conventions**
- A target is `emu/targets/<name>.py` defining `main(argv)`. `argv` excludes the target name; the return value is the exit code.
- An uncaught `EmuError` prints `error: ...` and exits 1. `--trace` writes to stderr.
- Callback signatures: stub `fn(emu) -> int|None` (None keeps r0), MMIO read `fn(emu) -> int`, MMIO write `fn(emu, value)`. Never call `emu.call` from an MMIO callback.
- Thumb targets need bit 0 set; names from `symbols.txt` already have it.
- Floats are not marshalled: pass a double as two words (lo, hi) and keep 8-byte alignment.
- `events` tuples are `(kind, pc, addr, value)`:
  - for `stub`, pc is the return address and value is r0;
  - for `svc`, addr is the SVC number;
  - for MMIO events, pc is block-level, not the exact instruction.
- `alloc` is a 16-byte-aligned bump heap at 0x44000000..0x4F000000; it never frees.
- `call` uses its own stack at 0x4FFF0000. Nested calls from stubs share the outer call's budget and timeout.
- Extra API beyond the plan:
  - `patch(addr, data)` writes over code and flushes the translation cache. A plain `write` over code that already ran has no effect.
  - `argv_call(..., budget=, timeout_s=)`
  - `emu.symbols` (name → addr)
  - `DEFAULT_BUDGET`

**Cost**
- `Emu()` takes about 0.17 s and has already run to the point where `main` is called.
- About 2.4M blocks/s: a 5M budget takes about 1 s. The default timeout is 10 s; raise it for large budgets.
- `events` is cleared after boot init. Boot-time MMIO is recorded in `docs/mmio.md`.

**Names**
- On a duplicate name the first wins, in this order: core `KNOWN`, `cmd_dc`, `cmd_cc`, `symbols.txt`.
- `Log` and `Log2` (0x407426b8) share one stub. 0x40742600 is a binary log variant and is not stubbed.
- Print state at 0x41026540: +0x00 mutex, +0x10 buffer, +0x25 min log level, +0x2a UART enable.

**Boot facts**
- `main` runs `svc 7; [0x3f000040] |= 0x80; svc 6` at 0x40313b0c.
- SVC usage in the DC image: 59× svc 6, 58× svc 7, rare others (0–5, 8–13, 16, 18, 99, 193).
- PL310 maintenance routines: 0x4031243c, 0x4031246c, 0x403124a0.
- The uncached alias at 0xC0000000 is not modelled; reads there get lazy zero pages.

**Rules**
- The scratchpad is shared, so use your own subdirectory: `.../scratchpad/<package-letter>/`.

## 9. Integrator decisions

- `tools/kpsyms.py` is done: 4231 symbols (A). Look up names with `grep -i <word> unpacked/symbols.txt`.
- A new target needs no core edit. If the core is missing something, say so in your report and do not edit `emu/core.py`.
- Correction from C (verified in the emulator): the bitrate arguments are `(this, quality, size, fps)`. Quality: 0 = ★★★, 1 = ★★, 2 = ★, 3 = same as ★★★. Size: 1 = 1080, 2 = 720, 3 = 480. Max for ★★ is target × 13/10, not 18/10. Details are in `docs/bitrate.md`.
- Correction from B: 37 of the 49 iTRON addresses in section 2 are the hook call sites, not the function entries. The source of truth is `emu/stubs/itron.SERVICES` (88 verified services). `kpsyms.py` now imports it.
- Generic setup for any target that needs live services: `itron.install(emu)` followed by `services.install(emu)` (replays RootFactory stages 0..4, registers shell commands, adds bring-up MMIO models). This gives 310/337 commands passing.
