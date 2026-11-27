# Movie recording in QEMU: plan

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
4. **VSYNC period** from the movie fps (enum at MovieService +0x4d0: 24, 25, 30, 50, 60 with 1001 divisors) in `kp-stub-liveview.c`, which is fixed at 30 fps today.
5. **Movie LV buffers**: `LiveViewBufferManager::AllocateMovieBuffer` 0x4054db6c, `LiveViewService::SetupMovieConfig`. The existing ring-buffer fill may need a movie recipe (frame size, format). [G]
6. **Audio** (stage 4): a hook on `FUN_4055ecf0` that fills the buffer (silence, a tone or a WAV) and raises the 0x93 done path every 30 ms; later the same for play (0x4055ee40).
7. **Card capacity**: `CAPACITY` hook in `kp-stub-files.c` returns a fixed 1 GB, half free. Movie time on screen and the budget use it. It needs real numbers (a property) for the limit tests.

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
- Test `test_qemu_movie_af.py`: record with AF-C on, move `/machine/kp-af target` mid-clip, assert the log shows a contrast-AF search during recording and that it ends in focus; the file is still valid; the AF speed-cap and wobble mods (`docs/af.md`) change the search time as in `test_qemu_lv_af.py`.

### Stage 6: overheat and RAM (1 to 2 days)

- Temperature: `docs/temperature.md` says no movie-specific stop exists; status 4 or a hot card or Wi-Fi module shuts the camera down with cause 6. Test `test_qemu_movie_overheat.py`: set the status (or the card-temperature source used by the temperature tests) to 4 mid-recording; assert the shutdown log and cause 6, and record the state of the file afterwards (probably cut without a moov: [G]; this is a finding, not a pass/fail yet).
- RAM: tap the allocator (the free-RAM proof used for live view) during recording, 30 s at 1080p30 ★★★; report the lowest IMAGE-pool address and the codec work area (about 28 MB, 2.1). Closes the open item "Measure the lowest IMAGE-pool address during movie recording". Test `test_qemu_movie_ram.py` asserts it stays above 0x49C00000, the end of the KPHB app slots (`docs/handoff.md`).

### Stage 7, optional: modes and playback

- 50/60 fps, 1080i field-coded (second `ReflectEncode` pass when +0x25d5 is set; two streams per entry), 720p, 480p, plus the movie menu lists (setting 0x21b).
- In-camera movie playback (`PlaybackMovService::BootH264Codec` 0x40605458 and a decoder model; the thumbnail/first frame via ffmpeg). Not needed for the owner's goals.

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
10. In-camera movie playback: wanted at all? It needs a decoder model and is a different codec boot (`PlaybackMovService::BootH264Codec`).
