# movie_progressive: why 1080p50/60 hangs the KP

Static analysis of fw 1.31, 2026-11-29 (no QEMU run: the emulator had no H.264 codec model then; it has one since 2026-12-23, but its encoder never runs late, so it does not show this hang, see `movie-qemu-plan.md`). Tags: [F] read in code or disassembly, [KP] seen on the camera, [G] guess. The mod (`movie_progressive`, patch `mov_prog`) turns `mov r0,#1` at 0x408E71D0 into `mov r0,#0`, so `MovieService::IsInterlace` 0x408E71A4 returns 0 for size 1 (1080) at fps enum 3/4 (50/59.94).

## Verdict

- Cause: **throughput, not a field/frame mismatch.** The progressive path in MovieService is the same one 720p50/60 already uses, and it is consistent for 1080. It just asks the encoder and resizer for twice the pictures per second of any stock mode. The 9-bank YCC ring fills in well under a second, and the firmware's overflow abort then wedges the camera.
- Recommendation: **(c) retire the mod.** There is no safe variant that still gives 1080p50/60 (see "Options"). A clean stop on bank overflow is a separate, generally useful fix, but it needs the owner (decision #23).

## 1. Every IsInterlace caller and what it derives [F]

Direct BL callers (scan of all B/BL in `main.bin`; no data pointer to 0x408E71A4): 0x408E7818 in `SetupMovieMain` 0x408E772C, 0x408E7F4C in the config pass `FUN_408e7ecc`, 0x408E734C in the file cap `FUN_408e72e8`, 0x408EAAE8 in the remaining-time rate `FUN_408eaaa8` (called by 0x408E2D6C). The first two store the result at **MovieService+0x25D5**, and every other user reads that byte:

| Area | Code | Interlaced (stock 1080/50-60) | Progressive (mod) |
|---|---|---|---|
| Sensor/LV readout | none | IsInterlace is not used by LiveView or the sensor path; the source runs at the movie fps either way | same |
| Resizer setup | `FUN_408e671c` 0x408E671C | output height +0x17E = h/2, vertical ratio +0x198 and field phase +0x2664 for the bottom field | full-height frame, phase 0 |
| Per-frame resize request | `FUN_408e9b24` 0x408E9B24 (from `MS::fn_408ea01c`, flag 0x8000) | two resizer channels (+0x25D8 toggles 0/1, msgs 0x708004/7 and 0x708005/8) write the top field to the first half and the bottom field to the second half of **one** bank; the bank is marked busy on the second field only | each channel writes a whole frame into its own bank; every frame marks a bank busy |
| Start encode | task loop 0x408EA514..0x408EA588 | only channel-1 done (flags 0x2000/0x80000 from `OnMessage` 0x408E5E84) calls `FUN_408e8d60` -> StartEncode `FUN_408e8ac4`: one picture per field pair | channel-0 done (0x1000/0x40000) also calls it: one picture per source frame |
| YCC bank size and count | `SetupMovieMain` | `GetMapSizeYcc(size)` 0x408E4AA4 depends on size only; the bank count is asserted to be 9 (`dwEncodeBankNumber==RB_MAP_BNK...`) | same size and count, so the mod adds no memory. The 2026-11-28 suspicion that it "doubles the YCC lines per frame" is wrong. |
| Encoder memory map | `BootH264Codec` 0x408E6420 -> `FUN_408e3b28` -> `SetMemoryMap` 0x403A2A08 | interlace byte at +0x25 of the init block | 0 |
| Encoder parameter block | `BootH264Codec` -> `StartH264Encode` 0x408E3C8C -> `SetEncodeParameter` 0x403A2B1C -> RB_InitParam `FUN_40415524` | `param[5]=1`: register +0x200A (frame-rate field) is forced to 0; allowed only for size codes 0/1 | `param[5]=0`: +0x200A = 0x500 (the code 720p59.94 also uses); no size/fps check rejects 1080 |
| GOP and rate | `FUN_408e7ecc`/`SetupMovieMain`, `FUN_408e89d8` 0x408E89D8 | GOP of 12/15 frames = 24/30 fields (`(gop&0x7fff)<<1`); the per-picture budget uses fps 4->2, 3->1 (29.97/25) | GOP 12/15 progressive frames; budget at 59.94/50. Mbit/s are unchanged |
| Buffers per GOP, file cap, remaining time | `FUN_408e75e4`, `FUN_408e72e8`, `FUN_408e8d9c` (25 min), `FUN_408eaaa8` | sized for a 2x GOP duration (see `bitrate.md`) | consistent with the frame count |
| MOV/stream | `UpdateStream` 0x408E985C, `CreateUnitData` 0x408E69F0, `FUN_408e918c`, `FUN_408e8470` | two `EditEncodeStream`/`ReflectEncode` passes per frame (one per field), 2x sample entries per GOP, half height in one header field | one pass per frame |
| Face detection | no reader of +0x25D5 in FDS | n/a | n/a |

So the mod reaches every consumer through +0x25D5 and the progressive branches all exist and are already used by 720p. [F]

## 2. Throughput, or a mismatch?

- What frees a bank [F]: only `MovieService::FreeVramInfo` 0x408EA1B8 (task flag 0x800, from codec status 0x2000 -> msg 0x4040006). It clears the busy word for each bank index the codec returns from its FIFO (`RB_FIFO_MAX_COUNT_NUM`, asserted to be 6). No timer frees a bank, and no per-picture timeout was found. The only check is the busy test at the next bank in `FUN_408e9b24`.
- `Index Of Bank ERROR! 8 7` [F][KP]: write index +0x2578 = 8 and encode index +0x257A = 7. StartEncode was issued for every bank (the indices are one apart), but the codec has not returned bank 8 from the previous lap. The pictures are queued but not finished: the encoder is slower than the input rate. The same "8 7" appears in all six KP failures, as a fixed overload ratio would give. [KP: 2026-11-29 log]
- Load, in macroblocks per second (1920x1088 = 8160 MB): stock 1080i60 = 29.97 x 8160 = 244.6 k, 1080p30 = 244.6 k, 720p60 = 59.94 x 3600 = 215.8 k. The mod's 1080p60 = **489.1 k**, 1080p50 = 408 k. Every stock mode is at or below the H.264 level 4.0/4.1 MaxMBPS of 245,760, and the mod doubles it (it needs level 4.2). [F for the rates, G that the codec hardware is sized to level 4.1]
- `Frame Drop by Process N M` [F]: `FUN_4067b11c` 0x4067B11C, in the LiveView frame counter. The processing stage (`FUN_40698d10`) was not ready for a frame, which shows the resize and DSP side overloading too: two full 1920x1080 outputs per frame pair instead of two 1920x540 ones. It comes 0.5-0.7 s before the bank error in five of the six failures. [KP]

## 3. Is there a stock 1080p50/60? [F]

No. `IsInterlace` returns 1 exactly for 1080 at 50/60, and the menu's five 1080 rates are 60i, 50i, 30p, 25p and 24p (`bitrate.md`). The RB encoder library has 50p/60p frame-rate codes (+0x200A = 0x500, used by 720p50/60) and does not refuse 1080p60, but no stock path ever runs it. 1080i is the designed limit at 50/60.

## 4. Why it hangs instead of stopping

- [F] The overflow sets stop bit 0x10 in +0x24F4 (0x408E9B24). The task loop (0x408EA41C) then calls `Perform` 0x408EA30C, an immediate abort: it sets +0x24F2, stops audio (0x408E8BEC), clears recording +0x24F0, sends 0x30A0002 to the owner, deletes the unit data only if the writer holds none (+0x24FC == 0), forces +0x2500 = +0x24F8 and raises task flag 0x10.
- [F] While bit 0x10 is set and +0x24F0 = 0, the loop jumps straight to 0x408EA590. **UpdateStream (0x400) and FreeVramInfo (0x800) are no longer serviced**, but the codec still holds up to 6 queued pictures. The normal stop does it differently: StartEncode ends at the GOP boundary (0x408E8AC4: 0x30A0008, then 0x30A0002), and `UpdateStream` raises 0x10 only after the last stream has drained (0x408E985C line 52), so the codec is idle.
- [F] Teardown at 0x408EA590: while unit data is held, it re-raises 0x10 every 64 ms (0x408EA5B4). Then it sends 0x30A0003 and calls `FUN_408e86c8`, which writes the MOV header through the contents writer and **waits for flag 4 with TMO_FEVR** (0x40D9DD9C = -1) before freeing the movie buffers (`FUN_4054da18`). Last it clears 0x10 and sends 0x30A0009.
- [G] The hang: the codec is left with undrained output and unfreed banks, with nothing servicing it, while the writer and the UI wait without a timeout (in `FUN_408e86c8` or the UI's movie-stop wait). The LCD keeps the last LV frame and the keys die. Not always: of the six KP failures, one went on to `New Mode Id 1` and a clean `ShutDown process`, and two more logged `TriggerShutDown(0)`. So it is a race, not a fixed deadlock. [KP]
- [F] `[FDS] FD ERROR! (-6)` and `FAIL STOP` are a consequence. The FD task loop (around 0x4098C464, not decompiled by Ghidra) calls `WaitAndGetFaceDetectResult` 0x4098C31C. Any return other than 0/-4 while a stop is pending (+0x44) logs FAIL STOP (string 0x4098C718, `add r2,pc` at 0x4098C4C0), sets "done" flag 4 and reports 0x4070002. It comes 150 ms after `New Mode Id 2` ([G] the LV mode change after the abort). -6 is the FD unit's own error and 1180256 = 0x120260 its status word (`FUN_409583e4`). [G for the meaning of -6]

## Options

- (a) Consistent fix: none in software. The pipeline is consistent; what is missing is encoder throughput.
- (b) Safe variants: (1) encode only every other frame (the per-frame skip flag +0x2618 exists): that is 1080p30, which is stock already. (2) Lighter encoder settings (CAVLC, smaller search) to double the speed: unknown parameter bits, unlikely to gain 2x, [G]. Neither is worth a camera test.
- (c) Retire: remove `movie_progressive` from the Mods tab (`mods/assets/kphb/menu.c` row "Movie 1080p60") and from the `patcher.c` key list, together with `tools/mods_patches.json`, `tools/kp_e2e.py`, `tests/test_qemu_backport_mods.py` (patch count 30 -> 29) and `mods/video_1080p60.py`. The Python mod file can stay as history.
- Separate safety net (needs the owner, decision #23): in `FUN_408e9b24`, treat a busy next bank as a skipped frame (pass `param_5 = 0`) instead of setting bit 0x10. Overload would then drop frames instead of hanging (it would also cover future bitrate experiments). Test it in QEMU first with a fake slow codec.

**Retired (branch `retire-progressive`, 2026-11-29):** the menu row is gone, the patcher logs `movie_progressive: retired, ignored` for an old MODS.INI line and leaves IsInterlace stock (`tests/test_qemu_backport_mods.py`).
