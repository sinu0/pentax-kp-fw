# Movie recording in QEMU: plan

**Status 2026-12-23: recording works.** The lever on movie and a full press leave a playable 1080p30 `.MOV` made by the firmware's own pipeline (`qemu/hw/misc/kp-stub-h264.c`, libx264; test `tests/test_qemu_movie.py`). The camera's own player also plays such a file, with picture and sound (test `tests/test_qemu_movie_play.py`). The protocol as built is in "Codec protocol" and "Movie playback" at the end; sections 1 to 6 are the older plan. Open: the tasks in `docs/handoff.md` ("Movie recording in QEMU").

Goal: in QEMU, put the lever on movie, start REC, let the firmware run its own movie pipeline, get a playable `.MOV` on the emulated card, stop. Then test on it: bitrate mods (`docs/bitrate.md`), the 25 min / 4 GB limits, movie AF (`docs/af.md`), the overheat path (`docs/temperature.md`) and RAM use while recording.

Tags: [F] read in the code (Ghidra pseudo-C in `unpacked/decomp/`, or `main.bin` bytes), [G] guess. Nothing here was run: this is a read-only study. Addresses are fw 1.31 DC image.

## 1. What exists today

- `hold movie` gives mode 2, then 3 (movie standby). No file is written, no encoder is started. [F] `tests/test_qemu_agent_ctl.py` (it even asserts that no `.MOV` appears).
- Live view frames come from `kp-stub-liveview.c` (VSYNC GIC 65 every 33.3 ms, ColorProcess done GIC 81) and `kp-framesrc.c` (ffmpeg child). The ring buffers it fills belong to the still live-view recipe.
- The file layer is already a host directory: `kp-stub-files.c` hooks `FatFileSystemWrapper` open/read/write/seek/close (0x4041EC34..0x4041EF00). Whatever the firmware writes on `C:` lands in the `sdcard=DIR` folder. So the firmware's own MOV muxer needs no model. [F]
- The Python emulator ran `MovieService::BootH264Codec` -> `StartH264Encode` -> codec driver with only RTOS waits stubbed (`emu/targets/bitrate.py`). Nobody ran the stream side.

## 2. The chain, with addresses

### 2.1 Start

1. Lever on movie, then REC. Which key starts REC is not known. [G] shutter release in movie mode (`swr`). The DC shell has `SW_movie` (0x400d4744, "emulate Movie switch", `[0:On, 1:Off, 0xff:Reset]`) [F]. Switch id 0x0d is the movie lever (byte 1 bit 7) [F].
2. UI: `LiveViewUiState::StartContrastAfMovieRec` 0x406cd8c4 calls `OnActionRequest(0xb)` (REC start with contrast AF). [F] The path from there to the LiveViewService is not traced.
3. `LiveViewService::UpdateMovieSequence` 0x40672d04 is the state machine (1.6 KB). It calls `SetupMovieConfig` 0x406729f0 and `SetupMovieConfigForRemainigTime` 0x40672b9c, and sends messages 0x4010007 / 0x4010008 (start / end of the movie sequence) to a queue. [F]
4. `MovieService` (object, task loop at 0x408ea3c0, vtable 0x40e044d8). Its `OnMessage` is 0x408e5e84. [F] `SetupMovieMain` 0x408e772c is called from the loop at 0x408ea77c. It sizes the per-GOP buffers, the budget (+0x2530) and the file cap, and `CreateUnitData` 0x408e69f0 makes the unit objects.
5. `BootH264Codec` 0x408e6420 -> `H264CodecService::StartH264Encode` 0x408e3c8c:
   - `H264CodecDriver::SetEncodeParameter` 0x403a2b1c (-> 0x40415524) writes the encode parameters into the codec parameter block, big-endian u16: mode +0x2004, max rate +0x2006, target rate +0x2008, GOP/profile fields at +0x2380..+0x2392. [F] (`docs/bitrate.md`)
   - Two interrupt-control calls through `ImageInterruptService` (ids 0x8000004a with value 0x3100, 0x8000004b with 1).
   - `H264CodecDriver::SetRequestInterrupt(4)` 0x403a293c: writes 0x100 into 16-bit register 0x28 of the codec block. This is a doorbell to the codec CPU ("RB" middleware, strings `RB_Int_Set_Request`, `RB_InitParam_Set_Encode`). [F] code, [G] meaning.
   - Before that, `SetMemoryMap` 0x403a2a08 -> 0x40415fdc gives the codec its work area: base pointer at 0x41012aa0 (1 KB aligned), sub-areas at +0xc00000, +0x1400000, +0x19fa800, +0x1c00000, +0x724000.., about 28 MB. [F] This is what "RAM use while recording" has to count.

### 2.2 The "encoder" hardware block

[F] The codec is not an MMIO register file that does the work. It is a separate processor, reached through:
- **MMIO block 0xD0010000** (16-bit registers at +0x8000 + 2n, plus a few at low offsets). Helpers: 0x40416860 (read reg n), 0x4041684c (write reg n), 0x40416774 (+0x44 = interrupt enable, ARM write), 0x40416780 (read +0x44), 0x4041678c (+0x48, set by id 0x8000004b to 0x100), reads of +0x50, +0x54, +0x80, +0x84. A second block 0xD0014000 has a word at +0x188 (set to the base +0xc0000000) and is used by `FUN_40426ec8`/`FUN_40426b64`.
- **Shared DRAM**: the parameter block at `*0x41012aa0 + 0x2000..0x2400`, an info table at `*0x41012a8c` (+4 = 48 entries of 0x60 bytes, big-endian words) and a NAL-size table at `*0x41012a8c + 0x10` (0x40 bytes per entry). The codec addresses DRAM as ARM address minus base plus 0xc00000 (`FUN_40414eac` converts back).
- **Encode-done FIFO**: registers 0x25f5, 0x25f7, 0x25f9 (`FUN_404145ac` at 0x404145ac) hold up to 6 bank indices, one byte each, ended by 0xff. [F]
- No other encoder register was found in the DC image. The bank is "freed" by `FUN_403a3810` (`RB_Fifo_Vstrm_Free_Set`).
- Interrupt line: **not found yet**. The enable masks are 0xD0010000+0x44/+0x48; the ids the firmware registers for are 0x8000004a, 0x8000004b, 0x8000004c and 0x80000042 (`H264CodecService::Create` 0x408e335c). The GIC number and the ISR must be found by a probe (stage 0).

### 2.3 Frames in

Per live-view frame the movie task (event flag bit 0x8000 at +0x2510) runs `MS::fn_408ea01c` 0x408ea01c -> `FUN_408e9b24`. [F]
- It picks the next free input bank, sets source = the LV frame, destination = the encoder input bank (`FUN_408e4d94`), and posts a message to the resize pipe (+0x30).
- `ResizePipeService::ConvertH264FormatResolution` 0x403b5444 builds the request and calls `ResolutionConvertService::ConvertResolution`. This is the same resizer that hung the playback zoom, until `zoom_convert` (hook at call 0x403b5428 in `kp-stub-capture.c`) did the work on the host. The H.264 variant is another call site and needs the same kind of hook plus the done message. [F] same service, [G] the fix is a sibling hook.
- Done messages: 0x20f0004 sets flags 0x40000 / 0x1000 (resizer bank free). [F] (`OnMessage` 0x408e5e84)
- Nothing in the code tells the encoder "frame ready" except those bank flags. [G] a hardware bridge starts the encode when the resizer output is complete; the codec CPU also keeps its own index of banks (`Index_Of_Bank` checks in `FUN_408e9b24`).

### 2.4 Stream out

When a frame (or a field pair) is encoded: [F]
1. The codec CPU writes the info-table entry (bit 0x1000000 of word +4 = valid), the NAL sizes, and the NAL data into a stream ring buffer in DRAM, then lists the bank in the FIFO registers and raises its interrupt.
2. The ISR (ImageInterruptDriver -> `H264CodecService`) sends message 0x4040005 to `MovieService::OnMessage`, which sets flag 0x400. (0x4040006 -> 0x800, "free VRAM info".)
3. The movie task calls `MovieService::UpdateStream` 0x408e985c: asserts the FIFO depth is 6, `H264CodecService::GetVstrmInfoTable` 0x408e41dc (reads FIFO + info tables, converts the 0x60-byte entries into 0x80-byte host entries), then per entry: `UpdateFrameData`, `EditEncodeStream` 0x408e9494, `ReflectEncode` 0x408e91b4, `StoreUnitData` 0x408e8e50, `UpdateUnitData` 0x408e6d30, and at the end `FUN_408e4478` returns the banks.
4. `EditEncodeStream` copies the ring data with `StreamDataCopy` 0x408e92e0 (a DMA message to the +0x34 service, flag 0x10000 on done; short copies are a plain memcpy) and rewrites each NAL's 4-byte start code as a **big-endian length** (AVCC). So the encoder must emit Annex B with 4-byte start codes. SPS (NAL 7) and PPS (NAL 8) are picked out and kept (+0x2584, +0x2588). [F]
5. `StoreUnitData` posts a message (continue = `DAT_408e9184`, last = `DAT_408e9188`) to the +0x38 service. It also keeps the byte budget and logs "Card Full Error / End Of Stream".

Entry fields the firmware needs from the codec CPU (from `FUN_40414eac`, offsets in the 0x60 entry): +0x00, +0x04 (valid bit, frame type bits), +0x08/+0x0c (time stamps, bit-mangled), +0x10/+0x14, +0x24 (stream size), +0x28 (stream address, codec space), +0x34..+0x3c, +0x48, +0x4c, +0x50, +0x54 (top byte), +0x58, +0x5c. The exact meaning of most of them is [G] and is the main reverse-engineering cost.

### 2.5 File and MOV

[F] by names, [G] by flow: `StoreUnitData` -> `H264ContentsWriteService` (OnMessage 0x40322b54: `HeaderWrite` 0x4032271c, `StreamDataWrite` 0x4032278c, `UserDataWrite` 0x40322880) -> `MovWriter`/`MovMetaDataWriter` -> `VideoContentsWriter::FileWrite/Seek/Close` 0x408dbc1c.. -> `FatFileSystemWrapper` (already hooked). The stop is `MovieService::Perform` 0x408ea30c (sets +0x24f2, calls the stop routine 0x408e8bec, sends 0x30a0002); the last unit carries the "last" message and the writer then writes the index (moov) and closes. Stop sources: user stop, the 25 min check 0x408e8d9c, the budget reaching 0 in `UpdateUnitData`, "Card Full" in `StoreUnitData`, bit 0x10 error ("Index Of Bank ERROR").

### 2.6 Audio

[F] `MS::fn_408ea01c` starts audio with `FUN_406e4720` (log `[MS] AUDIO START REC ERROR`) only when the sound flag +0x4d1 is set. `AudioDriver::StartRecCodecCh` 0x4055f358 sets a ping-pong of 0x1680-byte chunks (5760 B = 1440 stereo 16-bit samples = 30 ms at 48 kHz) and `FUN_4055ecf0` programs the record DMA (dest r1, size r2; source 0x10000000/0x12000000/0x14000000 by codec). `AudioDriver::OnInterrupt` 0x4055f034 handles ids 0x90 (play), 0x91 (play DMA done), 0x93 (record DMA done); each done sets event flag +0x30 bits 2, 4, 8 or 0x10. The play side is the open item in `docs/handoff.md` (hook 0x4055ee40, "IRQ 0x91"). The GIC line behind these ids is not known. [G] the MOV carries PCM audio next to H.264.

## 3. Smallest set of stubs

Decision: one new device `kp-h264` (MMIO 0xD0010000, plus the second word at 0xD0014000 as plain storage) with two host-side feeders, instead of hooking the services. Reason: the firmware's own ISR -> message -> `UpdateStream` path then runs untouched, and a bitrate patch reaches the device the way it reaches the real codec (through the 16-bit parameter block, so a wrapped x3 value is visible). The fallback, if the ISR cannot be found, is to hook `GetVstrmInfoTable` 0x408e41dc and fake message 0x4040005; this needs a way to wake the movie task, which hooks cannot do today (a hook cannot call guest code). [G]

Pieces:
1. **`kp-h264.c`**: registers (enable +0x44/+0x48, status +0x50/+0x54, doorbell reg 0x28, FIFO regs 0x25f5..0x25f9), an IRQ out, a reader of the parameter block (BE u16, rates, GOP, interlace), a writer of info-table entries and NAL-size tables, and the stream ring writer.
2. **Frame-in hook**: next to `zoom_convert`, a hook on the call in `ConvertH264FormatResolution` that scales the LV frame to the codec size (1920x1088 / 1280x720 / 640x480; `GetMapSizeH/V` 0x408e49b4/0x408e4a2c) into the input bank and delivers the "resizer done" message path the same way `zoom_convert` does. `scale_plane` already exists.
3. **Stream source**, in two steps:
   - Canned: x264 output made once per size and fps (`ffmpeg ... -c:v libx264 -bf 0 -f h264`), replayed NAL by NAL. No ffmpeg at run time, deterministic, but bitrate is fixed.
   - Live: one persistent `ffmpeg -f rawvideo -pix_fmt nv12 -i - -c:v libx264 -preset ultrafast -tune zerolatency -bf 0 -g GOP -b:v TARGET -maxrate MAX -bufsize MAX -f h264 -` child, fed with the converted frames. Parsing Annex B into NALs is about 40 lines (normalize 3-byte start codes to 4). The house pattern is `kp-framesrc.c` (child plus reader threads) and `kp_time_stop()` around the host work.
4. **VSYNC period**: done (2026-11-30) without the movie fps enum: `kp-stub-liveview.c` takes the period from the HD x VD the firmware writes to the sync generator (SG setters 0x409FC370 / 0x409FC3A0, 72.115 MHz), so each sensor drive mode runs at its own rate (still LV 59.98 Hz, 758 x 3174 lines = 29.97 Hz).
5. **Movie LV buffers**: `LiveViewBufferManager::AllocateMovieBuffer` 0x4054db6c, `LiveViewService::SetupMovieConfig`. The existing ring-buffer fill may need a movie recipe (frame size, format). [G]
6. **Audio** (stage 4): a hook on `FUN_4055ecf0` that fills the buffer (silence, a tone or a WAV) and raises the 0x93 done path every 30 ms; play (0x4055ee40, GIC 145, QEMU audio voice) is done in `kp-stub-audio.c`.
7. **Card capacity**: `CAPACITY` hook in `kp-stub-files.c` returns a fixed 1 GB, half free, or for C: what QOM `/machine/kp-files free-kb` says (2026-12-23). Movie time on screen and the budget use it; a clip takes it at its start and subtracts what each GOP really took.

No change to the MOV writer, the file layer or the muxer: they are firmware.

## 4. Staged plan

Each stage ends with a test `tests/test_qemu_movie_*.py` in the style of `test_qemu_lv_capture.py` (`Session`, `hold`, `wait`, `sdcard=tmp`), icount mode where timing matters. Efforts are agent-days, for one agent with review.

### Stage 0: probe, no model (1 day)

- Find the REC key: `hold movie`, then try `swr`, `sws`, `green`, `afstart`, the `SW_movie` shell path; log which one reaches `OnActionRequest(0xb)` and `LiveViewService` messages 0x4010007/8.
- Add taps (logging only) on `BootH264Codec` 0x408e6420, `StartH264Encode` 0x408e3c8c, `SetupMovieMain` 0x408e772c, `fn_408ea01c` and `-d unimp` on 0xD0010000; log which wait the firmware stops at, which GIC lines are enabled after REC (compare with standby), and the Python `soc` run for the same.
- Find the codec ISR and its GIC (or EXIU) number. Dump the movie recipe buffer sizes and the VSYNC period asked for.
- Test `test_qemu_movie_probe.py`: after REC the log shows `BootH264Codec`, `StartH264Encode` and then repeated `fn_408ea01c` calls (frames offered), no assert, no crash. Output: this document updated with the REC key, the IRQ number and the first blocking wait.

### Stage 1: canned stream, firmware writes a MOV (2 to 3 days)

- `kp-h264.c` with the registers above, plus the frame-in hook (frames can be dropped on the floor: the canned stream ignores pixels).
- Replay a pre-made 1080p30 x264 stream (1 s GOP of 15, I and P only).
- Test `test_qemu_movie_canned.py`: REC for 5 s guest time, stop, then the card has `DCIM/.../*.MOV`; `ffprobe` shows h264, 1920x1080, 29.97 fps (30000/1001, `GetDuration` 0x408e722c), nb_frames within 2 of 150; `ffmpeg -v error -i f.MOV -f null -` prints nothing; the firmware logged no `Card Full`, `Index Of Bank ERROR` or `DROP FRAME`; mode goes 3 -> recording mode -> 3.
- Done when this passes 3 times in icount and 3 times MTTCG.

### Stage 2: live stream from the LV source with the real bitrate plumbing (2 days)

- Live x264 child fed by the frame-in hook. Rates from the parameter block.
- Test `test_qemu_movie_live.py`: source `testsrc` clip, record 10 s. The decoded frames differ from one another and the first frame matches the source (PSNR above a threshold, ffmpeg `psnr` filter). The mean bitrate is within 25 % of the target (21 Mbit/s at 1080p30 ★★★) or below max (23.3). With the debug flag the target is 0.8 Mbit/s. [G] the thresholds.
- Bitrate mod check (`test_qemu_movie_bitrate.py`): boot with the patch from `docs/bitrate.md` (x2), record 5 s, assert the file is about 2x larger and `StartH264Encode`'s param block holds the doubled values; with x3 assert the wrapped 16-bit value reaches the block (the known wrap, 70000 -> 4464).

### Stage 3: stop, finalise, limits (1 to 2 days)

- Stop with a second press. Check the MOV is complete after stop (moov present, `ffprobe` duration equals the frames) and that the file is closed before mode 3 returns.
- Make `CAPACITY` a property (free bytes). Tests: (a) the remaining-time number on screen / `MS_RECORDABLE` result 0x408e72e8 for 1080p30 ★★★ is 18:01 (4 GB cap) with an unlimited card and 25:00 for ★ (matches `docs/bitrate.md`); this runs in seconds, no recording; (b) a card with 20 MB free: recording stops itself with `Card Full Error` and the file is playable; (c) optional long run for the real 25 min cap: icount with `sleep=off` so the idle guest time warps. Whether it is fast enough is open (section 6).
- Host disk: 25 min at 23 Mbit/s is 4.3 GB. Use a tmpfs card directory, delete after the test, keep the long test out of `./kp test quick`.

### Stage 4: audio (2 days)

- Hook the record DMA, 30 ms chunks, done id 0x93 (see 2.6). First prove the start path with the sound flag off (stages 1 to 3 run with sound off, if the menu or the movie config allows it; otherwise the stage 4 stub is needed earlier).
- Test `test_qemu_movie_audio.py`: the MOV has an audio stream, duration within 1 frame of the video, 48 kHz stereo; with a 1 kHz tone source the decoded audio shows a 1 kHz peak (ffmpeg `astats` or a small FFT).
- Optional: the play side for Doom (open item in `docs/handoff.md`).

### Stage 5: movie AF (1 day)

- `LiveViewUiState::StartContrastAfMovieRec` 0x406cd8c4 and the movie contrast AF in the DC (`docs/af.md`) run on the existing AF detect unit (`kp-stub-liveview.c`, `AF_BASE` 0x20042000), so mostly this needs the movie frame cadence from stage 2.
- Also needed (2026-11-30, `docs/af-loop-model.md` 4): the AF detect unit's frame interrupt (factor 0x8000000f: GIC 64, summary 0x20040018 bit 16, AFINTFLG 0x20042014 bit 0 write-1-to-clear, AFINTENB 0x20042010 bit 0). Movie AF with a scan-engine lens waits for it every frame. Done 2026-11-30: `kp-stub-liveview.c` `af_irq` raises it with every VSYNC that writes AF values (`docs/af.md`, scan-engine run).
- Test `test_qemu_movie_af.py`: record with AF-C on, move `/machine/kp-af target` mid-clip, assert the log shows a contrast-AF search during recording and that it ends in focus; the file is still valid; the AF speed-cap and wobble mods (`docs/af.md`) change the search time as in `test_qemu_lv_af.py`.

### Stage 6: overheat and RAM (1 to 2 days)

- Temperature: `docs/temperature.md` says no movie-specific stop exists; status 4 or a hot card or Wi-Fi module shuts the camera down with cause 6. Test `test_qemu_movie_overheat.py`: set the status (or the card-temperature source used by the temperature tests) to 4 mid-recording; assert the shutdown log and cause 6, and record the state of the file afterwards (probably cut without a moov: [G]; this is a finding, not a pass/fail yet).
- RAM: tap the allocator (the free-RAM proof used for live view) during recording, 30 s at 1080p30 ★★★; report the lowest IMAGE-pool address and the codec work area (about 28 MB, 2.1). Closes the open item "Measure the lowest IMAGE-pool address during movie recording". Test `test_qemu_movie_ram.py` asserts it stays above 0x49C00000, the end of the KPHB app slots (`docs/handoff.md`).

### Stage 7, optional: modes and playback

- Done 2026-12-23: 1080p24/25, 720p50/60 (`tests/test_qemu_movie_modes.py`, the settings written into the store).
- 1080i field-coded (second `ReflectEncode` pass when +0x25d5 is set; two streams per entry), 720p, 480p, plus the movie menu lists (setting 0x21b).
- In-camera movie playback: done 2026-12-23, see "Movie playback" at the end.

Total about 10 to 14 agent-days, with stages 1 and 2 the risky ones. The first two stages already give a real `.MOV` and the bitrate plumbing.

## 5. What QEMU will not tell us

- Real encoder behaviour: rate control, quality, motion search. x264 stands in for a different encoder. The tests prove that the firmware hands the right numbers to the encoder and that the file stays valid, not that the hardware can sustain them.
- Real limits that decide whether a bitrate mod works on the camera: codec bandwidth, DRAM bandwidth, SD card write speed, heat. Only the camera can answer these (owner test, never flashed without approval).
- Timing under load: the stub encodes with the guest clock stopped (`kp_time_stop`), so the encoder is never "too slow". That is deliberate (as for the JPEG stub) and means no real frame drops.

## 6. Risks and open questions

Risks:
- The codec CPU interface is only known from the ARM side: info-table entry fields (time stamps, frame type bits, +0x00/+0x04) are guesses until a run shows what the muxer needs. A wrong field can make `MovWriter` assert or write a bad index. Mitigation: stage 0 logs and stage 1 starts from the canned stream, where the values can be tuned by trial.
- The interrupt path: if the codec IRQ is raised through an ISR table we cannot reach, the fallback in section 3 needs a way to wake a task from a hook. [G]
- The encoder input handshake (what tells the codec CPU that a bank is ready) is unknown. If a second register is involved, only stage 1's trial run shows it.
- Movie live view uses another recipe, size and sensor mode than still live view; `kp-stub-liveview.c` may need new sizes (a Stage 2 risk).
- The `ResolutionConvertService` wait: the H.264 resize path may block on a different interrupt than the zoom path (the zoom note says an "unused wait at 0x403be020" had to be skipped).
- Long recordings: x264 at 1080p30 may be slower than real time on a loaded host. The guest clock is stopped meanwhile, so it only costs wall time.
- Under MTTCG the DC and CC race; recording touches both (CC for switches, AF). Use icount for the acceptance runs, as `test_qemu_lv_capture.py` does.
- File size on the host (4 GB for the cap test) and 32-bit file offsets in the stub (`kp-stub-files.c` seek/tell with 32-bit values, [G]); the firmware's own cap is 0xFF7FFFFF, so it stays below 4 GiB.

Open questions:
1. Which key starts REC (and stops it), and does the camera need the movie lever or the mode dial? (stage 0)
2. Codec IRQ: GIC or EXIU number, and which register tells the ISR what happened (+0x50 / +0x54)? (stage 0)
3. Encoder start: does the codec start from the doorbell (reg 0x28, 0x100) and the bank flags, or is another register written per frame?
4. Meaning of the info-table entry words +0x00, +0x04, +0x08..+0x14, +0x48..+0x5c (frame type, IDR flag, PTS/DTS), and the NAL-size table layout. (stage 1)
5. Movie LV recipe: frame format and size, VSYNC for 24/25/50/60, and the sensor mode the DC asks for.
6. Is sound recording switchable off in the movie config (flag +0x4d1 and its menu item), so that stages 1 to 3 can skip audio?
7. The file name and folder the movie writer uses, and whether the muxer writes moov at the end or reserves it up front (decides what an interrupted file looks like).
8. Can `-icount shift=0,sleep=off` warp an idle recording fast enough for the 25 min cap test, or must that limit be tested by value only (patching `0x408e7524` and `0x408e910c`)?
9. Does the audio record DMA done id 0x93 map to a GIC line, and is it the same line family as the play id 0x91 ("GIC 145?" in `docs/handoff.md`)?
10. In-camera movie playback: answered, built on 2026-12-23 ("Movie playback").

## S0 results (2026-11-27)

Stage 0 was run in QEMU (icount, `lens=kaf`, `hold movie`, gdb breakpoints through `tools/qemu_movie_probe.py`) plus static reading. Result in one line: **REC does not start today, and it stops before any movie code runs: the codec was never reached, so no 0xD0010000 sequence was recorded.** The codec IRQ is found. Tags as above: [F] seen in a run or in code, [G] guess.

### Movie standby, as it runs today

- [F] `hold movie` gives `New Mode Id 2`, then `3`. The live view recipe becomes 2000x1126 (16:9; still LV is 2000x1334 / 2000x800 in the same stub), `LiveViewService::UpdateMovieSequence` 0x40672d04 is called about once per frame (about 50 calls per second in the log), `DspMainStateService::SetMovieMode` 0x4034af54 runs. No `[MS]`, `H264CS` or `MovieService` log line appears, and `BootH264Codec`, `StartH264Encode`, `SetupMovieMain`, `fn_408ea01c`, `ConvertH264FormatResolution` and `SetRequestInterrupt` are never hit, with any key.
- [F] At the first movie LV frames the firmware logs `ColorProcessWriteUnit.cpp:63 EnableOutputCh2()` and `AhipService.cpp:185/572/575` asserts (`[AS] FdStart ERROR: Buffer`). They are non-fatal. Cause of the first: `EnableOutputCh2` asserts that bit 0 of the register 0x20061204 is set (base from the literal at 0x4037d7d4), but 0x20061xxx is only the unimplemented device (reads 0; `kp-stub-liveview.c` models just 0x20061080/84). The movie LV path enables output channel 2 (the H.264 branch of the colour process), still LV does not. This register block must become plain storage in the movie stage. [F] code, [G] that it is enough.

### The REC key path

- [F] Keys reach the GUI as event codes at `FUN_405275cc` (the mode-3 handler, called through a vtable from `FUN_404989fc` 0x404989fc, which turns switch-block changes into codes). Observed in QEMU, movie standby:
  - `sws` (half press) and `afstart`: code 0 -> `FUN_40526414(this, 0)` -> `OnActionRequest(9)` (contrast AF start), and code 7 on release -> `OnActionRequest(0xc)`. Movie contrast AF works on the existing AF model.
  - `swr` (full press): code 0xa -> `FUN_4052663c(this, 0)` -> `FUN_406cd708` -> `LiveViewUiState::OnActionRequest(7)`, which sends command 0x1110013 to `CaptureProcessService::OnNotifyCommand` 0x40632454 (returns 1) and then **waits for event flag 0x40 with an infinite timeout** (breakpoint at 0x406ccb78: flag object 0x42f9e7f4, bits 0x40). The flag is set by completion 0x111000f (case 9 of `OnNotifyCompletion` 0x406ce030; completion id = 0x1110006 + case) or 0x1110021 (case 0x1b). Neither comes: the only completion seen after `swr` is 0x1110027 (case 0x21: AF result). The firmware then idles (both cores sampled in the WFI hook at 0x4041334c). In still LV the same key gives `OnActionRequest(5)` and completion 0x1110016, which starts `ReleaseSequence` 0x40637eb0.
  - `green`, `ok`, `info`, `erase`: nothing movie-related (`ok` gives `OnActionRequest(6)`).
- [F] The REC start itself is at the end of `FUN_4052663c`: `FUN_4070e4a4(...) == 2` -> `FUN_40526414(this, 2)` -> `LiveViewUiState::StartContrastAfMovieRec` 0x406cd8c4 -> `OnActionRequest(0xb)` (REC start with contrast AF; request 0xa is the same without AF, 9 is AF start). So the REC key is the shutter release (`swr`) in movie mode, as guessed. [F] code; [G] that the `swr` path is the only one: the `SW_movie` / `StartMovieRecording` (0x40428eac, remote/Wi-Fi) path was not run.
- [F] With the wait at 0x406ccb78 jumped over (gdb `set $pc = 0x406ccb7c`, so `OnActionRequest(7)` returns 1), the code reaches 0x40526924, and `FUN_4070e4a4` (`ModeInformationService::GetInformation_2(info, 4)`) returns **1, not 2**, also 15 s after entering movie standby. So `FUN_40526414(this, 2)` is not called: the DC thinks the live view kind is 1 although the LV recipe is the movie one. What sets mode-information field 4 to 2 is not found: it comes from the CC's mode block or from the DC after the lever edge, [G] a field the CC fills from the lever (`FUN_400d2600`, byte 0 bit 7 / byte 1 bit 7 of the switch block) that the QEMU CC does not report as movie. This is the first thing to look at in S1.

### The codec interrupt (found)

- [F] `FUN_406fc64c` 0x406fc64c is the interrupt-controller dispatcher; its `param_2` is the **GIC interrupt number** (the stub's VSYNC 65 = case 0x41 reads 0x2004002C with mask 0x1111, ColorProcess 81 = 0x51; case 0x46 asserts line 0x91, which is the audio "IRQ 0x91" of `docs/handoff.md`, i.e. GIC 70 = 0x46 for the audio play line, [G]).
- [F] **H.264 codec: GIC 194 (0xC2) and GIC 195 (0xC3)**, both on the 0xD0010000 block (16-bit registers):
  - GIC 194, part 1 (`FUN_406fb6e4`): `st = R16(+0x34)`; `W16(+0x34, st)` (acknowledge, write the bits back); `en = R16(+0x44)`; if `st & en` then call the registered handler with id **0x8000004a** and bits `st & en`.
  - GIC 194, part 2 (`FUN_406fb694`): if `(R16(+0x38) & 0x1ff) >> 8` (bit 8) and the same bit in `R16(+0x48)`: `W16(+0x38, 0x100)`, handler id **0x8000004b**, bits 1 (parameter error: logs `[H264CS] IRQ PARAM H264 ERROR`, reads +0x4c / +0x50 words of the error info).
  - GIC 195 (`FUN_406fb688`): handler id **0x8000004c**, bits 1: `[H264S] IRQ PARAM H264 WATCH DOG`, sets the movie service flag 0x40.
- [F] The handler is `FUN_408e3500` 0x408e3500 (`H264CodecService`'s notify callback, `this` = the service, +0x34 = MovieService queue, +0x3c = its event flag). For id 0x8000004a it acts on the bits of `+0x34 & +0x44`: **0x1000 sends message 0x4040005** (stream encoded: `UpdateStream`) and **0x2000 sends 0x4040006** (free VRAM info) to the MovieService queue; 0x100 / 0x400 / 0x800 post three other messages to the service at +0x18; 0x200 sets flag 0x20; 0x1, 0x2, 0x4, 0x8 set service flags 1, 2, 4, 8 (encode start/end, frame done). Then `thunk_FUN_403c3950` (the "clear" of the codec). So the emulated codec raises GIC 194 with `+0x34` bit 0x1000 set (and +0x44 bit 0x1000 enabled by the firmware), per encoded frame. The meaning of the other bits is [G] (0x1 / 0x2 for start / done of an input).
- [F] Register helpers (`0x40416744..0x40416870`, base 0xD0010000): +0x34 / +0x38 status A / B (read, write), +0x44 / +0x48 enable A / B, +0x50 / +0x54 16-bit reads, +0x80 / +0x84 / +0x88 / +0x8c, +0x100, +0x120, +0x130, +0x134 (32-bit), and the 16-bit array at +0x8000 + 2n. 0xD0010000 is inside the unimplemented device 0xD0000000..0xD00FFFFF (`kp.c`), so it reads 0: any poll on it would hang.

### What stops where (the first blocking waits)

1. **Wait 1, `OnActionRequest(7)` flag 0x40 (infinite)**: needs completion case 9 / 0x1b from `CaptureProcessService`. Its command 0x1110013 is handled in `OnNotifyCommand` through the compare tree (index 0x12 after 0x1110001: it sets event bit 0x2000000 on the flag at +700; the consumer of that bit in the CPS task was not found, and the LV service flag 0x42feb4fc also gets 0x2000000 at 0x406711f0). Why the movie variant never completes is not understood; [G] a state of the CPS task (mirror / shutter model of the still release sequence) that the still path leaves differently.
2. Behind it, **mode information field 4 = 1 instead of 2**, which blocks `StartContrastAfMovieRec`.
3. Not reached, therefore not known: the 0xD0010000 sequence, `ConvertH264FormatResolution`, `SetMemoryMap`, the wait on `SetRequestInterrupt`.

### Revised S1 plan

The stage was meant to feed a canned stream; the real first cost is to get REC to run the firmware's own start. New order:

1. **Make REC start** (about 0.5 day, no new device): find the writer of mode information 4 (set it to 2 in movie standby: check the CC's mode block in `emu/kp/keys.py` and the DC reader `FUN_40732e2c`; if it is a CC byte, let `kp-keys` report it) and the completer of wait 1 (breakpoints at the CPS task entry for bit 0x2000000, the event consumer; the movie variant of the release sequence). A hack for the probe only: `SKIP=0x406ccb78:0x406ccb7c` in `tools/qemu_movie_probe.py` jumps the wait; then look at `OnActionRequest(0xb)` and the queue message 0x4010007.
2. **ColorProcess regs as storage**: map `kp-plain` over 0x20061000..0x20061FFF (size 0x1000) with `kp-liveview`'s 0x20061080 window kept on top (priority 1 already), so that `EnableOutputCh2` and its siblings stop asserting. Check that the still LV tests stay green.
3. **`kp-h264` skeleton with the registers above** (0xD0010000, 0x1000 bytes + the 16-bit array at +0x8000..), reads/writes as storage, `+0x34` / `+0x38` as write-to-clear status, IRQ out to GIC 194 and 195, and logging of every access. First target: `BootH264Codec` and `StartH264Encode` run to the end with the log showing the real register sequence (this is the S0 deliverable that is still missing).
4. Only then the frame-in hook and the canned stream as in section 4 (stage 1).

Probe usage: `.venv/bin/python -I tools/qemu_movie_probe.py /tmp/out swr` (breakpoint list inside; `BPS=`, `SKIP=`, `LEVER=`, `PRE=`).

- [x] Find what sets mode information field 4 (`FUN_4070e4a4`) to 2 in movie standby
- [x] Find why completion 0x111000f / 0x1110021 never follows command 0x1110013 in movie standby
- [ ] Map the ColorProcess register block 0x20061000 as storage and re-run the still LV tests
- [ ] Add `kp-h264` (0xD0010000, GIC 194 and 195) with an access log and run `BootH264Codec` to its first wait
- [ ] Record the 0xD0010000 sequence and the last log lines after REC (needs the items above)

## S1a results (2026-11-27)

Result in one line: **REC starts.** A full press (`swr`) in movie standby now runs the firmware's own start into `MovieService`: `SetupMovieMain`, `AllocateMovieBuffer`, `IMGP0001.MOV` created on the card, `BootH264Codec`. It then waits for the codec's boot interrupt, which nothing raises yet. Test: `tests/test_qemu_movie_start.py` (icount). Tags as above.

- Lever live -> movie (2026-11-28): REC also starts right after a live-view session. The firmware first shows ShootingGuideMode (GUI mode 2, about 3.1 s of guest time) and then movie standby (mode 3); a full press during the guide ends it at once and records. Same under icount and MTTCG, so the "mode 2, no recording" of the 2026-11-27 demo was most likely read during the guide; not reproduced, no emulator fault found. `tests/test_qemu_movie_start.py` checks both a fresh boot and live view -> movie.

### Blocker 1: the wait in `OnActionRequest(7)` was the microphone monitor

- [F] Command 0x1110013 is CPS command index 0x12: `OnNotifyCommand` sets bit 0x2000000, `OnMultiPurposeOperation` 0x4063cfd8 runs `FUN_406386f8` (remaining shots / time, it ran fine). The UI's flag 0x40 comes from a different place: CPS turns LiveViewService notices into UI completions in `FUN_40631418` 0x40631418 (table at 0x40632208): notice **0x4010007** (movie sequence start) gives completion 0x111000f, 0x4010015 gives 0x1110021. So `OnActionRequest(7)` is the REC start itself, and it waits until LiveViewService has started the movie sequence.
- [F] `LiveViewService::UpdateMovieSequence` 0x40672d04 gets the start request (event bit 0x20) every frame after the press. It sends the movie config to MovieService (`SetupMovieConfigForRemainigTime` -> `FUN_408ea8f0`, MovieService flag 0x80 -> `FUN_408e7ecc` -> notice 0x30a0005, both OK in QEMU), then stopped at 0x40672dd8: `FUN_406e46f0(audio) == 0`, i.e. the AudioService state byte +0x3e was not 1.
- [F] In movie standby the AudioService runs the microphone monitor: lever -> `FUN_4049ddcc` -> `FUN_406e478c` (state 1 -> 0xb, message 6) -> `FUN_406e5828` (`AudioDriver::StartRecCodecCh` 0x4055f358, state 0xc). The full press calls `FUN_406e47bc` from `FUN_4052663c` (state -> 0xd, message 7) and the state goes back to 1 only on driver event 0x10 (`FUN_406e5550` 0x406e5550, dispatch table 0x406e5b9c), which `AudioDriver::OnInterrupt` 0x4055f034 sends when the last record chunk is done (id 0x93 with no next buffer).
- [F] Id 0x93 is GIC **147**: the record DMA is HDMAC0 channel 4 (registers 0x2C020050..0x5C, set up by `FUN_4055ecf0` 0x4055ecf0), whose interrupt handler 0x4036e01c gets the GIC number in r1 (the DMA row of `docs/mmio.md`: 143..158 = HDMAC channels). By the same table the play id 0x91 is GIC 145, which fits the "GIC 145?" guess in `docs/handoff.md`. QEMU had no HDMAC, so the chunk never ended.
- Fix: `qemu/hw/misc/kp-stub-audio.c`: a hook at `FUN_4055ecf0` sets a timer for the chunk length at 192000 B/s (0x1680 B = 30 ms) that raises GIC 147; a tap at 0x4036e01c (r1 == 147) lowers it. shortcut: the buffer is not written and the HDMAC registers stay unimplemented. With it the monitor runs in standby (one IRQ per 30 ms) and REC passes.
- [F] Play (id 0x91, GIC 145): `AudioDriver::OnInterrupt` 0x4055f034 starts the driver's next buffer (drv+0x84, `FUN_4055ee40`) and posts event 1 to AudioService only when the stop status it gets is 0x50000. That status is DMACB bits 16..18 of the channel, loaded by the HDMAC handler at 0x4036df40 (`FUN_4036df34`, entered from the thunk 0x4036e01c); 5 = normal end. Record (0x93) has no such check, so the unimplemented registers (read 0) only broke play: every done IRQ was ignored and Doom's queue moved only by its kick (`FUN_4055f584`) and 400 ms watchdog, 4 buffers per stall. Fix: a tap at 0x4036df48 sets the loaded value to 0x50000 for GIC 145 and 147. Doom then plays ~41 buffers in 1.8 s with 1 start, 0 kicks, 0 stalls (before: 12 buffers, 4 starts, 4 kicks, 3 stalls); `test_qemu_launcher.py` asserts stalls == 0. The firmware restarts the play DMA in the IRQ (no hardware chaining), so on the KP the gap per buffer is the IRQ latency.

### Blocker 2: mode information field 4 is the movie AF setting, not a REC condition

- [F] Field 4 is byte +0x269 of the capture-condition object (0x430574dc in QEMU), copied by `FUN_404ea964` and computed by `FUN_404eaad4`. In movie mode (+0x213 = movie lever, from switch 0x0d) it is `UserDataInformationService` item **0xb0** (+0x2b3, a user setting) when the lens reports `LensInformationService` item 0x13 (+0x209), else 1. In QEMU +0x2b3 = 1, so field 4 = 1.
- [F] It only decides whether `FUN_4052663c` adds `StartContrastAfMovieRec` (contrast AF at REC start, `OnActionRequest(0xb)`) after `OnActionRequest(7)` has returned. The recording itself starts from request 7, so nothing in the model needs changing. [G] item 0xb0 is the movie AF mode menu entry (AF at REC start on when 2).

### Codec boot and the next wait

- [F] Sequence seen after the press: `SetupMovieConfig` -> MovieService flag 0x100 -> `SetupMovieMain` 0x408e772c -> `AllocateMovieBuffer` -> `files: open C:\DCIM\100_0101\IMGP0001.MOV (create)` -> `BootH264Codec` 0x408e6420 -> `FUN_408e3b28`: `SetMemoryMap` 0x403a2a08, interrupt enables (id 0x8000004a with 0x800, 0x8000004b with 1), `FUN_404140b4` (codec CPU start), `FUN_40414148` (codec firmware load), `FUN_40414260`.
- [F] `FUN_404140b4` writes 0xD0010000 +0x100 = 0x20120910, +0x120 = 7, +0x130 = 0x599ec728, +0x134 = 0x6c677f70, then the control word 0xD0020000: bit 24 = 0, bit 31 = 1, bit 16 = 1, and **spins without yielding until bits 1..0 of 0xD0020000 read 3** (0x404140f8). That spin starved every lower DC task (the DC went silent). `qemu/hw/misc/kp-stub-h264.c` returns 3 from the getter `FUN_40426b38` (shortcut: the codec CPU reports ready at once and does nothing).
- [F] `FUN_40414148` then copies the codec firmware in six pieces (tables 0x40e4019c / 0x40e401dc, at most 0xbbf4 bytes each) through the window 0xD0030000 (bank select 0xD0020010), plus two DRAM pieces at `*0x41012aa0 + 0x517000 / 0x597000`, then `svc #0xa`. `FUN_40414260` writes 16-bit 0xD0010000+8 = 0xa680, codec register 0x1f = 2, register 0 = 0.
- **Next wait** [F]: `BootH264Codec` waits for MovieService flag 0x200 with an infinite timeout (`EventFlag::WaitOr_2` after `FUN_408e3b28`). `MovieService::OnMessage` 0x408e5e84 sets 0x200 on messages 0x4040001..0x4040004, which the H.264 handler `FUN_408e3500` posts for status bits 0x100 / 0x400 / 0x800 of the GIC 194 status 0xD0010000+0x34 (masked by +0x44). Only 0x800 is enabled before the boot, so [G] the codec signals "booted" with GIC 194, +0x34 bit 0x800 (-> 0x4040004). `StartH264Encode` then enables 0x3100 and waits for flag 0x200 again, [G] on bit 0x100 (-> 0x4040001, encode started).
- In that wait the camera is alive: both cores run, the CC logs, the guest clock advances; the DC only logs rarely in standby anyway.
- Probe note: `-d unimp` (in `tools/qemu_movie_probe.py`) fills the Python log with millions of lines once the codec firmware copy runs (MMIO writes to the unimplemented 0xD0030000 window) and the host kills the probe for memory; run the probe without it from REC on.

- [ ] Add `kp-h264` (0xD0010000 status +0x34 / enable +0x44, GIC 194): raise bit 0x800 after the firmware load so `BootH264Codec` passes, then bit 0x100 after `StartH264Encode`
- [ ] Model the HDMAC0 registers (stop status, enable bit) instead of the record-DMA timer once real audio data is wanted
- [x] Find the play DMA channel behind GIC 145 (id 0x91) the same way and drain the Doom sound queue (stop status 0x50000 tap, see Blocker 1)

## Codec protocol (2026-12-23, as built in `kp-stub-h264.c`)

Read in the DC code and confirmed by a recording in QEMU, unless marked [G]. n = 16-bit register at 0xD0010000 + 0x8000 + 2n. "base" = the codec work area, register +0x188 of block 0xD0014000 plus 0x40000000.

**Interrupt and doorbell.** GIC 194. Status +0x34 (write 1 to clear), enable +0x44; errors +0x38 / +0x48. The DC writes a bit to register 0x28 (doorbell) and waits for the same bit in the status:

| Bit | Doorbell: the DC says | Codec answers |
|---|---|---|
| 0x1, 0x2 | 1: took the raw banks (queue 0x25E9/EB/ED); 2: gave back raw banks (0x25EF/F1/F3) | same bit |
| 0x4, 0x8 | 4: read the done streams (0x25F5/F7/F9); 8: gave back stream banks (0x25FB/FD/FF) | same bit |
| 0x100, 0x200, 0x400 | encode start, stop, end | same bit |
| 0x1000, 0x2000 | acknowledge of the two events below | none |

Unasked events: 0x800 = the codec CPU booted (after register 2 = 0x1F); 0x1000 = streams wait (message 0x4040005, `UpdateStream`); 0x2000 = a raw bank is free (0x4040006, `FreeVramInfo`). A queue is 6 bytes ended by 0xFF.

**Tables** (big-endian words):

| Where | What |
|---|---|
| base + 0, 0x40 per bank | raw frames: +4 valid 0x1000000, last << 16, type << 8; +8/+0xC time stamp; +0x28 bank |
| base + 0xC00, 0x60 per entry | streams: +0x24 size, +0x28 address, +0x58 NAL count; second field +0x34 / +0x38 / +0x5C. The address is a plain offset from the base |
| base + 0xAE0800, 0x40 per entry | NAL sizes without the 4-byte start code; second field at +0x20 |
| base + 0x2000 (u16) | parameters: +4 rate mode, +6 max and +8 target kbit/s, +0xA frame rate, +0x38C bit 15 interlaced |
| base + 0xC00000 .. +0x13FFFF8 | stream ring |
| registers +0x1A0, +0x1A4, +0x1A8, +0x1AC of 0xD0014000 | raw bank base, luma size, frame size, pitch (12 bits) |

Time stamps count 360000 per second. Frame rate codes: 0x200 = 29.97, 0x201 = 59.94, 0x400 = 23.98, 0x500 = 25, 0x501 = 50.

**Stream.** Every frame starts with an access unit delimiter (NAL type 9): `EditEncodeStream` counts on it, and without it the first MOV sample is broken. The parameters copy the camera's own files: High, level 4.0, no B frames, a key frame every 15 frames, full range.

**Frames in.** The movie task sends 0x708004 / 0x708007 to two small services that hand the config to `ResolutionConvertService::ConvertResolution` (0x403B0900 scaler 0, 0x403A8150 scaler 1), not to `ConvertH264FormatResolution` as section 2.3 says. `kp-stub-capture.c` scales there: the live-view window to 1920x1088, and 1920x1080 to 640x360 for the thumbnail. Its sampling code 5 is 4:2:0; until the playback work the model took it for 4:2:2, so the colour of recorded clips and thumbnails was stretched to twice its height.

**Stop.** Three things have to answer before the camera leaves the recording; without them the first clip was fine but no second one started:

- Image macros 0x2002A100 and 0x20024104 (run bits, +0x100 enable, +0x200 status; GIC 72, factors 0x80000042 and 0x8000003A): bit 0 started, bit 16 stopped (`FUN_408E3884`, `FUN_408E477C`).
- AHIP at 0x24140000 (GIC 80, factor 0x80000049, version register +0x40C = 0x221; `kp-stub-ahip.c`): frame motion for `MovieShakeReductionService`. If the engine does not initialise, that task ends at once and `LiveViewService` waits for its stop answer for ever (`FUN_4095B02C`). The same engine finds faces (`kp-stub-face.c`, `docs/features.md` 6); the model reports no motion.
- The clip ends at a whole GOP: every length is a multiple of 15 frames, as in eight clips from the KP. A stop press still held when the file is done starts the next recording in QEMU (not checked on the KP).

**Power cycle.** The codec, the image macros and AHIP go idle on a machine reset (`tests/test_qemu_movie_reset.py`); until 2026-12-23 an engine that ran at power-off kept its enables and its pending interrupt through the next boot.

**Live view with AHIP.** [QEMU] The firmware's face detection now runs in live view, as on the KP: one interrupt and about 36 register accesses per frame (scaled picture, detector; before, the engine did not initialise). In guest time that costs nothing: under `-icount` the LiveView task takes every frame within 0.1 ms and drops none, with AHIP, without it, and after a power-off and wake-up. Under MTTCG `Frame Drop by Process` follows the host load on every build (runs of 40 s side by side, stock against this branch: 97/102, 23/36, 5/12, 3/15, 14/14, 8/17). Three copies side by side, 6 runs of 40 s: 21.5 drops a run without AHIP, 23.3 with it; during four screendumps 2.2 against 4.5, because face detection also meets the ~140 ms lock of a screendump (decision #41). A tick locked to the live-view VSYNC instead of the free 60 Hz did not help (29.3 and 3.0). So `test_qemu_wake_liveview`, whose limit is four drops, can fail on a loaded host with any build.

**Sound.** `kp-stub-audio.c` writes a 1 kHz tone into the record buffer.

shortcut: progressive only (x264 has no field pictures, so 1080i is not modelled), and the encoder never runs late, so QEMU shows no dropped frames.

## Movie playback (2026-12-23, as built)

[F] here = read in the code and seen to work in QEMU; [G] = guess. Nothing was compared with the camera.

**Path** [F]. Playback key, a MOV on the LCD, `up`: GUI mode 190 (PlaybackSingleMode) -> 204 (PlaybackMovieMode). `PlaybackMovService::OpenFile` 0x40605b88 -> `GetH264CodecParam` 0x406056dc -> `BootH264Codec` 0x40605458 -> `AllocImageBuffer` 0x40604f74 -> the loop `_Play` 0x4060324c. `up` pauses and resumes, `left` / `right` step a frame in the pause, `down` stops; the end of the file goes back to mode 190.

**Reading** [F]. `H264ContentsReadService::EventStreamDataRead` 0x40320dc4 reads one GOP (15 frames) and its sound; the player turns NAL sizes into start codes (Annex B).

**Codec** [F]. The engine of the recording (0xD0010000, GIC 194) with its own firmware. The parameter pointer 0xD0014130 is base + 0x2000 (recording: base + 0x108000); the model tells the two apart by it.

| Doorbell | Meaning |
|---|---|
| 0x100 | start |
| 1 | take one stream entry: register 0x25F9 |
| 2 | publish a freed stream entry: 0x25FA number waiting, 0x25FB entry |
| 4 | publish a decoded picture: 0x25FC number waiting, 0x25FD bank |
| 8 | take back a picture bank: 0x25FF |

Unasked: 0x1000 a picture is ready, 0x2000 a stream entry is free. The player counts these events (`FUN_405ff24c`), so there must be exactly one per picture and per entry.

- Stream table at base + 0, 0x40 bytes an entry, big endian: +0 serial, +4 valid, +0xC PTS, +0x10 DTS, +0x14 offset from base, +0x18 size.
- Picture table at base + 0xC00, 0x60 bytes an entry: +0 serial, +4 valid, +0xC PTS, +0x10 DTS, +0x40 serial of the stream entry, +0x44 error code (high half). 20 banks; address, luma size, picture size and pitch are at 0xD0014100..0x410C.
- [G] the "number waiting" registers, the error code's values, a DTS equal to the PTS, and the decoding time (10 ms a picture).

**To the LCD** [F]. `ResizePipeService::ConvertH264FormatResolution` 0x403b5444 scales 1920x1080 to 720x404 (hook at its call, 0x403b5548). Sampling code 5 is the codec's 4:2:0. The firmware shows a picture when its PTS is due.

**Sound** [F]. One GOP is one play DMA of 96096 bytes (0.5 s). So a pause takes effect at the end of the GOP, or of the next one if its sound is queued already (up to 1 s after the key); on resume the player reads that GOP again, silences the frames already shown (`FUN_40603d64`) and goes on.

**Reading takes time**: `kp-stub-files.c` lets the file task sleep 100 ms [G] before each GOP. With an instant card the third GOP is read before AudioService has queued the second, and `FUN_406e494c` puts the third in its place: a half second of sound is lost and another plays twice. This is a race in the firmware that a real card's speed hides [G].

**The still view of a MOV** [F]. The firmware patches the thumbnail's height at byte 0x93 of the JPEG header, so the JPEG model writes the camera's header layout.

**Limits**: without libavcodec at build time the pictures are grey. Not tried: a MOV from a real KP, fast forward and rewind, saving a frame, trimming, playing the other sizes and rates, 1080i.
