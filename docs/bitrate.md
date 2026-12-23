# Movie bitrate and recording limits (fw 1.31)

Source: work package C of the level-1 emulator (`emu/targets/bitrate.py`), 2026-11-25.
Every number below comes from the firmware's own code running in the emulator, except where a line says **inferred**.

```sh
.venv/bin/python -I tools/kpemu.py bitrate --check              # table, labels, limits, encoder block
.venv/bin/python -I tools/kpemu.py bitrate --check --debug-flag # DebugService flag set
.venv/bin/python -I tools/kpemu.py bitrate --check --patch 2    # patched code: before -> after
```

## Summary

- Bitrates are in **kbit/s**. 1080p30 ★★★ has a target of **21 Mbit/s** and a max of **23.3 Mbit/s**.
- Nothing else limits the rate: every caller of the two bitrate functions is known, and the values reach the encoder unchanged.
- Every layer below `GetMaxBitRate` stores the rate as a **16-bit** value, so 65535 kbit/s is the hard ceiling. A ×2 patch fits; ×3 wraps (max 70000 becomes 4464).
- One function sets each clip's length: the shortest of free space, the **4 GB file cap** and the **25-minute cap**. The 4 GB cap uses a worst case of 1.36 × the max rate. At 1080p30 ★★★ it ends the clip at **18:01**, before the 25-minute cap. Raising the bitrate shortens clips in proportion: 9:00 at ×2.
- Patch: three `movw` immediates for the bitrate, and two literals for the 25-minute cap. Both are tested in the emulator. The 4 GB cap stays.

## What the arguments mean

`H264BitRateTranslator::GetTargetBitRate(this, quality, size, fps)` is at 0x409aa9fc; `GetMaxBitRate` at 0x409aaad0 takes the same arguments. `docs/emu-plan.md` calls the second argument `res` and the third `type`; they are actually the quality and the size.

| Argument | Source | Values | Status |
|---|---|---|---|
| `quality` (r1) | `MovieService` byte +0x2571, from movie config +0x1d, user setting 0x21b (`0x4070b674`) | 0 = ★★★, 1 = ★★, 2 = ★, 3 = same rates as 0 | **inferred**, see below |
| `size` (r2) | `MovieService` byte +0x2570, from movie config +0x1c | 1 = 1920x1080 (coded 1920x1088), 2 = 1280x720, 3 = 640x480 | verified: `SetupCopyRectConfig` 0x408e7434 maps it to the codec size index, and `GetMapSizeH/V` returns 1920x1088, 1280x720, 640x480 |
| `fps` (r3) | `"GetFrameCount"` 0x408e631c of `MovieService` byte +0x4d0 (fps enum) | enum 0..4 = 24, 25, 30, 50, 60 | verified |

More facts that the emulator checks:
- **NTSC rates.** `GetDuration` 0x408e722c returns 1001 for 24, 30 and 60, and 1000 for 25 and 50, so the real rates are 23.976, 29.97 and 59.94 fps. `GetTimeScale` returns 24000, 25000, 30000, 50000 and 60000.
- **GOP.** `GetGopSize` 0x408e71d8 returns 12 at 24, 25 and 50 fps, and 15 at 30 and 60 fps. Interlaced modes double it.
- **Interlace.** 0x408e71a4 `(this, size, fpsEnum)` returns 1 only for size 1 at 50 or 60 fps. 1080 at 50/60 is therefore **1080i50/1080i60**, which is why the size-1 formula halves the fps above 30.
- **Size setting.** The user setting behind the size, `ImageResolutionTranslator::GetMovieResolution` 0x4050766c, is a different enum: 0 = 3840x2160 (4K, interval movie), 1 = 1920x1080, 2 = 1280x720, 3 = 640x480. `LiveViewService::SetupMovieConfig` 0x406729f0 translates the resolution-manager value into `size`: 0 becomes 2, 1 becomes 1, 2 becomes 3.
- **Frame-rate settings.** Two settings feed `fps`: 0x1b1 when the size setting 0x1b0 is 1 (FHD), 0x1b2 otherwise (`FUN_4070b5c8`, `FUN_4070b5b8` 0x4070b5b8). The menu lists are in the table below.

The quality labels are **inferred** from two pieces of evidence:
- Playback restores setting 0x21b from a file's metadata (0x40994cfc) with the mapping 3 → 0, 2 → 1, 1 → 2, 6 → 3. That looks like a star count, with 6 as the ★★★★/Premium code.
- `JpegCodeSizeTranslator::GetQualityIndex` 0x408e2638 orders the still-JPEG quality enum the same way: 0 compresses least, with divisor 350, 800 and 1600 for 0, 1 and 2.

Which star levels the KP movie menu actually offers has not been checked.

## Movie menu lists (static read of the settings table)

The settings table at 0x40a8cf94..0x40a8d3dc has one record per setting: `1, id, 0x130000, count, ptrA, ptrB, ptrC`. `ptrA` is a byte array of the allowed values. `ptrB` and `ptrC` are `(value u16, label id u16)` lists that end with label 0x4d8. Label ids are bitmap-text records (`0x40d90970 + id*0x14`, reader `FUN_4099cfa8`), not strings, so the on-screen words are **not** in the firmware as text. Checked against `unpacked/main.bin`: 0x40a8d0b8 (size), 0x40a8d118 (fps), 0x40a8d150 (0x1b5, matches the 0xfd/0xff test in `FUN_4070b5ec`).

| Setting | Record | Allowed values | Meaning |
|---|---|---|---|
| 0x1b0 movie size | 0x40a8d0b8 | 1, 2 | 1 = 1920x1080, 2 = 1280x720. Only two sizes; 640x480 and 4K are not in the menu. |
| 0x1b1 frame rate | 0x40a8d118 | 4, 3, 2, 1, 0 | enum 4..0 = 60, 50, 30, 25, 24. With FHD all five are offered (60i, 50i, 30p, 25p, 24p). |
| 0x1b1 / 0x1b2 for 720p | `ptrC` 0x40a8d0fe | 4, 3 only have a label (ids 0x104, 0x103) | 720p offers 60p and 50p only [G: the ptrC list is the HD label set; 0x1b2 has no record of its own]. |

fps label ids: FHD list `ptrB` 0x40a8d0e6 = 0xf3, 0xf2, 0x102, 0x101, 0x100 for 60, 50, 30, 25, 24 [G on which label is which].

**Quality (0x21b): there is no menu line for it in this firmware (static result; the on-screen menu was not seen).**

- Settings with id 0x1ae and up are not menu-only. They live in one flat byte array of 0x14a bytes (ids 0x1ae..0x2f7), index = id - 0x1ae. Reader `FUN_40731f34` (id >= 0x1ae goes to `FUN_40708b08`, byte at `array + 0x2d0 + index`), writer `FUN_407305ec` (calls `FUN_40708ad4` on two copies). Menu lines write through the id in their record (`FUN_4065123c`), so a line needs a record. 0x1b2 (720p frame rate) is the same case: no record, only a getter pair.
- Searched for 0x21b: as an immediate in every call of the getter/setter pair (`FUN_4070a2f0`, `FUN_40731f34`, `FUN_4070a2e4`, `FUN_407305ec`), as a u32/u16 inside the settings table and the line table, and as a direct array offset. Result: the only reader is `FUN_4070b674` (users: `SetupMovieConfig`, `SetupMovieConfigForRemainigTime`, `FUN_406386f8`, `FUN_408ff278`, `GetCalculateMovieRecordTime`). Other 0x21b hits are unrelated (DNG/Exif tag id lists, GUI pixel sizes, `FUN_40a...` asserts). No setter, no record, no camctl (`CameraConfigController` 0x40427xxx) handler, no computed id. The movie info panel snapshot `FUN_407a1290` also skips it.
- The playback restore `GetMetaData_9` 0x40994cac does call `FUN_40725478(iVar4, 0x21b, v)`, but that writes the playback shadow copy (`+0xfa + id`), not the live array. `FUN_40732860` copies ids 0..0x2f7 live to that shadow.
- The movie menu has these lines (`MovieMenuLineParts`, id table 0x41000300..): 0x1bc, 0x1bd, 0x1be, 0x1bf, 0x1b0 (size, with the fps lists), 0x1b5 (sound), 0x1b7, 0x1c1, 0x1c2, 0x1b3. None has star labels. 0x1bd, 0x1bf are the movie twins of still 0x90 and 0xda (`FUN_40713a88`, `FUN_407159ac`), so they are not quality either. [G: the KP simply has no movie quality line; the stars exist only in the encoder and in the file metadata.]
- Default: a flat default array sits at 0x40f596a4 (identical copy at 0x40f5ef6c, 330 bytes). Byte for index 0x6d (id 0x21b) is **0**, so quality = 0 = the "3 stars" rates. Checked against `unpacked/main.bin`: bytes at 0x40f596a4 start `02 23 01 02 04 00 00 ff ...` (id 0x1ae=2, 0x1b0=1 FHD, 0x1b1=2 = 30, 0x1b2=4, 0x1b5=0xff, 0x1bc=6, all inside the decoded lists), and the 0x1bd..0x1bf record at 0x40a8d00c has values 1, 2, 0 with labels 0x1b, 0x1c, 0x1d.
- Value range and bitrate: the encoder treats 0 and 3 as the top rate, 1 as 14000-base with max x1.3, 2 as 8000-base with max x2, and any other byte like 0 for the max (`GetMaxBitRate` 0x409aaad0: `param_2 == 3 || 0`, else not 1, not 2 goes to the same branch). So in normal use the camera always records at quality 0, and the "Table" columns for the two lower quality settings are only reachable from playback-restored values or a changed array (NAND settings block 1, 0x14a bytes, `FUN_407095e4`).
- Not checked: the value stored in a real camera's settings block (could be non-zero only if an older firmware or the maker tools wrote it), and the actual menu screen. [G] for the "no line" conclusion.

## Formula

```
base   = 21000 (quality 0 or 3), 14000 (1), 8000 (2); 800 if the DebugService flag 0x405e7054 is set
target = size 1: base * (fps > 30 ? fps/2 : fps) / 30
         size 2: fps <= 30 ? base*fps*571/30000 : base*fps/60
         size 3: base*fps*381/30000
max    = quality 0/3: target*10/9   quality 1: target*13/10   quality 2: target*2   debug flag: target*2
```

`docs/emu-plan.md` gives `target*18/10` for quality 1. The code is `(5t + 8t)/10` = 1.3 × target (0x409aab3c), which matches the known spot value 14000/18200.

## Table (target / max, Mbit/s; clip = longest clip on an unlimited card)

| Mode | ★★★ | ★★ | ★ | Clip ★★★ / ★★ / ★ |
|---|---|---|---|---|
| 1080p24 | 16.8 / 18.7 | 11.2 / 14.6 | 6.4 / 12.8 | 22:31 / 25:00 / 25:00 |
| 1080p25 | 17.5 / 19.4 | 11.7 / 15.2 | 6.7 / 13.3 | 21:36 / 25:00 / 25:00 |
| 1080p30 | 21.0 / 23.3 | 14.0 / 18.2 | 8.0 / 16.0 | 18:01 / 23:05 / 25:00 |
| 1080i50 | 17.5 / 19.4 | 11.7 / 15.2 | 6.7 / 13.3 | 21:36 / 25:00 / 25:00 |
| 1080i60 | 21.0 / 23.3 | 14.0 / 18.2 | 8.0 / 16.0 | 18:01 / 23:05 / 25:00 |
| 720p50 | 17.5 / 19.4 | 11.7 / 15.2 | 6.7 / 13.3 | 21:37 / 25:00 / 25:00 |
| 720p60 | 21.0 / 23.3 | 14.0 / 18.2 | 8.0 / 16.0 | 18:01 / 23:05 / 25:00 |
| 720p24 * | 9.6 / 10.7 | 6.4 / 8.3 | 3.7 / 7.3 | 25:00 |
| 720p25 * | 10.0 / 11.1 | 6.7 / 8.7 | 3.8 / 7.6 | 25:00 |
| 720p30 * | 12.0 / 13.3 | 8.0 / 10.4 | 4.6 / 9.1 | 25:00 |
| 480p24 * | 6.4 / 7.1 | 4.3 / 5.5 | 2.4 / 4.9 | 25:00 |
| 480p25 * | 6.7 / 7.4 | 4.4 / 5.8 | 2.5 / 5.1 | 25:00 |
| 480p30 * | 8.0 / 8.9 | 5.3 / 6.9 | 3.0 / 6.1 | 25:00 |
| 480p50 * | 13.3 / 14.8 | 8.9 / 11.6 | 5.1 / 10.2 | 25:00 |
| 480p60 * | 16.0 / 17.8 | 10.7 / 13.9 | 6.1 / 12.2 | 23:38 / 25:00 / 25:00 |

\* Probably not offered by the KP menu (see above). Quality 3 gives the same values as ★★★. With the debug flag set, every mode drops to target 0.8 Mbit/s (scaled by fps the same way) with max = 2 × target.

## From the setting to the encoder

The path below was run in the emulator for 1080p30 ★★★ and produced max 23333 and target 21000 in the codec block. Only the RTOS waits, interrupts, the first codec boot and the VRAM size getters were stubbed.

1. `LiveViewService::SetupMovieConfig` 0x406729f0 builds the movie config and sends it to `MovieService`. `MovieService::SetupMovieMain` 0x408e772c copies it into the object:
   - +0x1c → `size` (+0x2570)
   - +0x1d → `quality` (+0x2571)
   - +0x12 → fps enum (+0x4d0)
2. `MovieService::BootH264Codec` 0x408e6420 calls two wrappers:
   - 0x408e63d4 → `GetMaxBitRate`
   - 0x408e6388 → `GetTargetBitRate`

   Both truncate the result with `uxth` (0x408e640c, 0x408e63c0). `BootH264Codec` stores max with `strh` at param+2 (0x408e6578) and target at param+4 (0x408e6580), then calls `H264CodecService::StartH264Encode` 0x408e3c8c.
3. `StartH264Encode` copies both values as u16 (0x408e3d1c..0x408e3d28) into the parameter struct for `H264CodecDriver::SetEncodeParameter` 0x403a2b1c.
4. The driver routine at 0x40415524 writes the values into the codec parameter block, whose pointer is at 0x41012aa0:
   - max at +0x2006 and +0x2022;
   - target at +0x2008 when the mode at +0x2004 is 1 (VBR, **inferred**).

   0x404159b4.. then byte-swaps each field to **big-endian u16** with 0x40426aa4. The block is probably read by the codec processor (**inferred**).

The bitrate functions have only these callers: the two wrappers above, and the GOP-size calculation 0x408e75e4 (`SetupCopyRectConfig+0x1b0`). Nothing else in the DC image decides the rate.

## Recording limits

All of these are in `MovieService`; the emulator ran each function.

| Address | What it does |
|---|---|
| 0x408e75e4 `(this, size, quality, fps*100, [sp]=interlaced)` | Worst-case bytes per GOP = max kbit/s × 1.36 × GOP ms / 8 (`*17*8/100` at 0x408e7664), doubled if interlaced. 1080p30 ★★★: 1.99 MB per 0.5 s GOP. `SetupMovieMain` sizes the per-GOP buffers from it (+0x4d4 = 1.2 × that). |
| 0x408e2f94 | Returns the max file size, `mvn r0, #0x800000` = 0xFF7FFFFF (4 GiB − 8 MiB). |
| 0x408e72e8 `(this, &gops, gopBytes, fps*100, [sp]=fileCap, [sp+4]=size)` | GOP budget = min(free space in GOPs, 0xFF7FFFFF / gopBytes, 150 000 000 / GOP period). The last term is the 25-minute cap: the literal 0x08F0D180 at **0x408e7524** is 1500 s in 10 µs units. Returns the recordable seconds. `SetupMovieMain` stores the budget at +0x2530. |
| 0x408e6da8 (`UpdateUnitData`) | Decrements the budget once per GOP. When it reaches 0, 0x408e8d14 calls 0x408e8bec, the same stop routine `Perform` uses. |
| 0x408e8d9c | A runtime check per GOP: if GOPs recorded × GOP period exceeds the literal at **0x408e910c** (also 150 000 000), it sets the stop bit 0x4 in +0x24f4. |
| `CaptureAssociatedDataHelper::GetCalculateMovieRecordTime` 0x4070b684 | Runs the same 0x408e72e8 calculation through 0x4070b51c and 0x408e2d6c. `MovieRemainTimeInformationService::Initialize` 0x4033e450 calls it, so the remaining time on screen matches the real limit. |

The limits are the two 150 000 000 literals and 0xFF7FFFFF. A search for `0x5DC` and 25×60×fps immediates found only assert line numbers and unrelated services, nothing in the movie path. No `0xFFFFFFFF` size check was found either.

There is no file splitting: the budget belongs to the clip, and when it runs out the recording stops. A continuation in a new file was not found, but the search was not exhaustive (**inferred**).

## Patch

The addresses are in the unpacked `main.bin`, at file offset = address − 0x40000000. The bytes are little-endian.

| What | Address (file offset) | Original | ×1.5 | ×2 |
|---|---|---|---|---|
| base ★★★ / quality 3: `movw r4, #21000` | 0x409aaa2c (0x9aaa2c) | `08 42 05 e3` | `0c 4b 07 e3` (31500) | `10 44 0a e3` (42000) |
| base ★★: `movweq r4, #14000` | 0x409aaa18 (0x9aaa18) | `b0 46 03 03` | `08 42 05 03` (21000) | `60 4d 06 03` (28000) |
| base ★: `movweq r4, #8000` | 0x409aaa24 (0x9aaa24) | `40 4f 01 03` | `e0 4e 02 03` (12000) | `80 4e 03 03` (16000) |
| 25-min cap (budget) | 0x408e7524 (0x8e7524) | `80 d1 f0 08` | `ff ff ff ff` | `ff ff ff ff` |
| 25-min cap (runtime check) | 0x408e910c (0x8e910c) | `80 d1 f0 08` | `ff ff ff ff` | `ff ff ff ff` |

Only the limit code reads these literals: `ldr` at 0x408e73b4 and 0x408e73d4 for the first, 0x408e8e2c for the second. No other pc-relative load can reach them. With 0x7FFFFFFF (what the mod writes since cb75990) the cap is about 5.96 h, after which the 32-bit multiply at 0x408e8e30 wraps. The 4 GB cap ends every clip long before that, so the wrap cannot be reached on the KP and the smaller value is a margin, not a bug fix.

`--patch` writes these words with `emu.patch()` and runs the whole measurement again (verified):

| Mode ★★★ | Now | ×1.5 | ×2 | Clip now | ×1.5 | ×2 |
|---|---|---|---|---|---|---|
| 1080p24 | 16.8 / 18.7 | 25.2 / 28.0 | 33.6 / 37.3 | 22:31 | 15:00 | 11:15 |
| 1080p25 / 1080i50 / 720p50 | 17.5 / 19.4 | 26.2 / 29.2 | 35.0 / 38.9 | 21:36 | 14:24 | 10:48 |
| 1080p30 / 1080i60 / 720p60 | 21.0 / 23.3 | 31.5 / 35.0 | 42.0 / 46.7 | 18:01 | 12:00 | 9:00 |

- ★★ 1080p30: 14.0 → 28.0 Mbit/s at ×2; clips go 23:05 → 11:33.
- ★ 1080p30: 8.0 → 16.0 Mbit/s; clips go 25:00 → 13:08.
- Encoder block for 1080p30 ★★★: max 23333 / target 21000 becomes 46666 / 42000 at ×2, and 35000 / 31500 at ×1.5.
- The 25-minute cap is lifted: 480p24 ★ goes from 25:00 (cap hit, runtime stop bit set) to 43:06 (4 GB cap, stop bit no longer set).
- `--patch 3` exits 1. Max 70000 wraps to 4464 in the encoder block, which is the 16-bit ceiling in action.

**The bitrate patch and the time-limit patch work against each other.** The time limit only matters for modes that stay under 4 GB for 25 minutes. A higher bitrate makes the 4 GB cap end clips sooner, and the 25-minute patch does nothing about that. To keep 18-minute clips at ×2, the file cap would have to go too, through 64-bit MOV offsets (`co64`) and exFAT. That is not proposed.

A cheaper partial lever exists: the 1.36 safety margin in 0x408e7664 (`add r0, r0, r0, lsl #4` / `lsl #3` / `/100`). Lowering it lengthens clips, but a clip whose real rate runs above the estimate could then cross 4 GB. It is not proposed either.

## Risks and open questions

- **Encoder throughput (unknown).** Nothing in the firmware caps the rate below 65535 kbit/s, but the PRIME IV H.264 block may not sustain 42 Mbit/s at 1080p30, or may ignore the target and fall back to its own rate control. Only the camera can tell. Start with ×1.5.
- **Memory (inferred).** The buffer for each GOP is allocated from a pool (0x4073b14c) at 1.2 × the worst-case GOP size + 0x20. At ×2 that is about 4.8 MB per GOP at 1080p30 ★★★. The pool size and the number of GOPs in flight are not known, so pool exhaustion is possible.
- **SD card.** At ×2 the worst case is 46.7 × 1.36 ≈ 64 Mbit/s ≈ 8 MB/s. A UHS-I U3 card manages that easily, an old Class 10 card may not. The firmware's write-speed or buffer-full handling is not mapped.
- **Heat.** The 25-minute cap may also protect the sensor and body from heat. The KP manual mentions a stop on overheating (recalled from memory); that code path has not been located.
- **Remaining-time display.** It uses the same calculation, so a patched body will correctly show shorter remaining times.
- **Flashing.** `tools/kpmod.py build` makes and checks an update file (`docs/mods.md`). None has been flashed; on the KP the same change runs in RAM as the runtime mod `bitrate_factor_pct`.
- **Open questions for the integrator to track in `docs/handoff.md`:**
  - confirm the star labels (menu code for setting 0x21b);
  - confirm the movie fps and size lists in the menu;
  - find the thermal stop;
  - map the encoder rate-control mode at +0x2004.

## Why 1080p50 / 1080p60 (`movie_progressive`) cannot run on the KP (retired)

Independent analysis by Gemini (branch `movie-progressive`, 2026-11-29); `docs/movie-progressive.md` has Claude's. They agree on the cause (H.264 level 4.1 rate); on `[FDS] FAIL STOP` this one finds it on the boot after the battery pull, `movie-progressive.md` calls it a side effect of the stop.

Patching `MovieService::IsInterlace` (`0x408E71A4`, `0x408E71D0`: `mov r0, #1` -> `mov r0, #0`) was tested on the real KP (`2026-11-28/29`) and retired because the Milbeaut PRIME IV RB H.264 hardware encoder cannot sustain 1080p50 or 1080p60.

- **Not a field/frame mismatch [code].** All four callers of `MovieService::IsInterlace` (`SetupMovieMain` `0x408E772C`, remaining-time calc `0x408E7ECC`, GOP budget `0x408E72E8`, and `0x408EAAA8` via `0x408E2D6C`) and all eleven readers of `MovieService +0x25d5` (`BootH264Codec`, ResizePipe config `0x408E671C`, thumbnail resize `0x408E8470`, frame PTS/encode `0x408E89D8`, bank queue `0x408E9B24`, frame dispatch `0x408EA01C`, main loop `0x408EA520`/`0x408EA540`, `UpdateStream`, `ReflectEncode`, `CreateUnitData`) are internally consistent when `+0x25d5 == 0`. `LiveViewBufferManager::AllocateMovieBuffer` (`0x4054DB6C`) allocates the same nine `1920x1088` YCC banks (`0x2FD000` B each) in both modes, and `H264CodecDriver::SetMemoryMap` (`0x40415FDC`) + `SetEncodeParameter` (`0x40415524`) accept `size=0, fps=50/60, interlace=0` (`+0x200a = 0x0500/0x0501`, interlace bit `0x8000` cleared) without error (no `RB_InitParam_Set_Encode_Error`, `IRQ_PARAM_H264_ERROR`, or `IRQ_PARAM_H264_WAHTCH_DOG` on the KP). `H264BitRateTranslator::GetTargetBitRate` (`0x409AA9FC`) still halves `fps > 30` (`21.0/23.3` Mbit/s), and the failure occurs identically with `bitrate_factor_pct` off [KP].
- **Hardware throughput ceiling [code + KP].** The RB H.264 coprocessor (2012-09-10 microcode, fixed clock divider `0xC0` in `0x403C2510` -> `0x409474C4`) is sized for H.264 Level 4.0/4.1 (~245,760 MB/s): `1080p30` (`244,800` MB/s), `1080i60` (29.97 frame-pairs/s, `244,800` MB/s), and `720p60` (`216,000` MB/s). Forcing progressive at `1080@60` or `1080@50` submits a full `1920x1088` frame on both Resize channels (`0x1000` and `0x2000`) instead of merging two `1920x544` fields, raising encoder load to `489,600` MB/s (2.0×) or `408,000` MB/s (1.67×). With 9 YCC banks (`m_pdwDebugBank[0..8]`), 59.94 fps input, and ~30 fps (~33 ms/frame) encode throughput, the queue overflows after `9 / (1 - 30/59.94) ≈ 18` frames — hitting bank `17 mod 9 = 8` with encode bank `+0x257a = 7` (`Index Of Bank ERROR! 8 7` in 7 of 9 KP runs, plus `8 8` and `7 6` once each, 602–685 ms after `Frame Drop by Process` once `SetupMovieMain` finishes) before a single 15-frame GOP completes (0-byte MOV) [KP + code].
- **Why `Index Of Bank ERROR!` hangs the camera instead of stopping [code + KP].**
  1. `FUN_408E9B24` sets stop bit `0x10` in `MovieService +0x24f4` and still queues ResizePipe into the busy YCC bank.
  2. `MovieService`'s task loop (`0x408EA41C..0x408EA43C`) calls `MovieService::Perform` (`0x408EA30C`), which clears `+0x24f0 = 0`, deletes the unused unit (`+0x24fc == 0`), and raises EventFlag `0x10` — without sending an end-of-stream frame (`local_4c = 1`) to `H264CodecService`. Once `+0x24f4 & 0x10` is set and `+0x24f0 == 0`, `0x408EA430` jumps directly to `0x408EA590`, permanently skipping `UpdateStream` (`0x408EA464`) and `FreeVramInfo` (`0x408EA484`), so the 6-slot `Vstrm` output FIFO is never drained again.
  3. At `0x408EA5CC`, `MovieService` notifies `LiveViewService` with `0x030A0003` (`LV::fn_406708ec` sets `LV +0x7d4 |= 0x40`, holding `UpdateMovieSequence` at `0x40672d04` waiting for `0x030A0009` = bit `0x80`, which blocks keys and `TriggerShutDown(0)!`) and calls `FUN_408E86C8`. Inside `FUN_408E86C8`, `FUN_408E80E4` -> `FUN_408E492C` sends `RB_REQ_STOP` (`5`) and blocks forever (`TMO_FEVR`) on `EventFlag::WaitOr_2(h264+0x3c, 0x60)` while the RB coprocessor is stalled on the undrained stream FIFO / missing EOS. `0x030A0009` is never sent, requiring a battery pull (on the one KP run that recovered — `2026-11-29` `camera.log` L6547, 602 ms — the FIFO had not filled yet).
  4. **`[FDS] FD ERROR! (-6)` / `[FDS] FAIL STOP` is unrelated [code + KP].** The only `FAIL STOP` string in `main.bin` (`0x4098C718`, logged at `0x4098C4C0` in `FaceDetectionService`) occurs on the *next* boot after the battery pull (timestamps reset) during LV/menu exit; disassembly (`0x4098C498..0x4098C4F8`) confirms `FaceDetectionService` clears its flags, notifies its listener, and returns to its idle wait cleanly.
- **No safe variant exists:** stock fw 1.31 already records progressive for every mode within the Level 4.1 ceiling (`1080p30/25/24`, `720p60/50`), and `IsInterlace` only returns `1` for `1080@50/60`. `movie_progressive` is retired (removed from `menu.c` and dropped on save, logged as `SKIP` in `patcher.c` so existing `MODS.INI` files keep `0x408E71D0` stock) [QEMU].
