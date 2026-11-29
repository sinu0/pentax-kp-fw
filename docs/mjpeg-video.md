# Hardware MJPEG Video Recorder (`mjpeg.kphb`)

RAM-only KPHB background app (`bg=1`, slot `0x49C00000`) that records standard RIFF/AVI (`MJPG` + `idx1`) video using the stock M-7M hardware JPEG encoder (`JpegCodecService::EncodeProcess`, `0x40508AC4`) directly on the full-resolution `ColorProcess` NV12 ring buffer — bypassing the stock H.264 codec's Level-4.1 macroblock ceiling (`docs/movie-progressive.md`).

Evidence tags: `[code]` = static disassembly/decompilation of fw 1.31 `main.bin`; `[QEMU]` = verified in QEMU; `[KP]` = verified on real hardware (none yet — see KP test plan below).

## Why MJPEG instead of H.264

The Pentax KP's H.264 encoder is capped at Level 4.0/4.1 (~245.8k macroblocks/s = `1920×1088 @ 30p` or `1280×720 @ 60p`) and has no stock `1080p50/60`, `2K+`, or `>60 fps` encoding path (`docs/movie-progressive.md`). By contrast:

- The IMX271 sensor + Milbeaut M-7M front-end already ship with **factory-calibrated** sensor drive modes up to **6000×1200 @ 30 Hz**, **3000×2000 @ 7.5 Hz**, **2000×1334 @ 50 Hz**, and **2000×800 / 2000×572 @ 100 / 150 / 200 Hz** `[code]`.
- `LiveViewBufferManager` (`0x4054CD7C`, `FUN_4054d118`) already writes full-resolution NV12 frames into a 4-slot ring buffer in RAM (`6080×1334×2` bytes per slot by default; `6096×4144×2` when `eDebugLiveViewMode` is enabled) `[code]`.
- `JpegCodecService::EncodeProcess` (`0x40508AC4`) encodes arbitrary MCU16-aligned NV12 rectangles (`pitch >= w`, up to 24 MP) in hardware with zero CPU pixel copy and zero resize overhead `[code]`.

## Factory IMX271 LiveView Sensor Drive Modes `[code]`

Decoded from `LiveViewService::SelectSensorDriveMode` (`0x406795C0`), `CaptureBayerParameter` (`FUN_40958a20`), `FUN_409cfcb8`, and `SynchronousSignalDriver` (`FUN_409f92c4`, exact `hd_alt` clock `49,090 kHz`):

| Mode ID | Bayer Table | Active NV12 (`w × h`, pitch) | Sync ID | Exact Sensor FPS | Notes |
|---|---|---|---|---|---|
| `0x01` | 0 | `2000 × 1126` (`0x800`) | 5 | **23.99 fps** | Factory 24p Movie sensor readout |
| `0x06` | 10 | `2000 × 800` (`0x800`) | 10 | **59.98 fps** | Stock Still LiveView (zero `.text` patch) |
| `0x07` | 2 | `2000 × 1334` (`0x800`) | 12 | **29.97 fps** | 3:2 Open Gate readout |
| `0x09` | 4 | `6000 × 1200` (`0x17C0`) | 13 | **30.00 fps** | 1:1 unbinned full-width strip (AF-zoom mode) |
| `0x10` | 2 | `2000 × 1334` (`0x800`) | 14 | **50.00 fps** | True `>1080`-line progressive readout at 50 Hz (stock `1080i60` mode `0x03` only reads `2000×600`) |
| `0x11` | 10 | `2000 × 800` (`0x800`) | 15 | **100.00 fps** | Factory high-speed CAF 100 Hz readout |
| `0x12` | 10 | `2000 × 800` (`0x800`) | 16 | **150.22 fps** | Factory high-speed CAF 150 Hz readout |
| `0x13` | 11 | `2000 × 572` (`0x800`) | 17 | **200.30 fps** | Factory high-speed CAF 200 Hz readout |
| `0x24` | 13 | `3000 × 2000` (`0xBE0`) | 25 | **7.49 fps** | 2×2 binned 6 MP readout via `eDebugLiveViewMode = 6` (pure RAM data write) |

## Pipeline Architecture `[code]` `[QEMU]`

1. **Frame source discovery (`get_lv_frame_src`):**
   - Calls `LiveViewServiceFactory` (`FUN_4054c470`, `0x4054C470`):
     - `lv = *(fac + 0x04)` (`LiveViewService`; VSYNC counter at `lv + 0x7E8`)
     - `lvbm = *(fac + 0x1C)` (`LiveViewBufferManager`; 4 YCC slot bases at `lvbm + 0x4C + slot*4`, UV plane offset at `*(lvbm + 0x108)`)
     - `bset = *(fac + 0x20)` (`CaptureBayerParameterSetting`; active `CaptureBayerParameter*` at `*(bset + 0x17E4)`, `w/h/pitch` at `+6/+8/+10`)
   - Reads completed slot `(ridx + 2) & 3` where `ridx = *(uint32_t *)0x410037DC` (`AllocRecipeBuffer(2)`). Falls back to `LCD_MAIN` (`720×480`) only if `ColorProcess` buffers are unavailable.
2. **Reversible sensor mode switching:**
   - **Zero-patch (`0x06`):** uses stock Still LV directly.
   - **Pure data write (`eDebugLV = 6` -> `0x24`):** writes `*(u32*)(*(fac + 0x14) + 0x10) = 6` and `*(u8*)(*(fac + 0x14) + 0x0F) = 1`; cleared on preset change / exit.
   - **1-word RAM patch (`0x01, 0x07, 0x09, 0x10, 0x11, 0x12, 0x13`):** patches `SelectSensorDriveMode` (`0x406795CC`, stock `mov r4, #6` = `0xE3A04006`) via the uncached RW DRAM alias to `0xE3A04000 | mode`, and restores `0xE3A04006` on exit.
3. **1-pass HW JPEG encode + closed-loop adaptive Q, overlapped with the CPU work:**
   - Center-crops MCU16-aligned `(out_w, out_h)` directly via `(ysa, csa, pitch)` — zero resize, zero CPU pixel copy.
   - `hw_jpeg_submit` calls `JpegCodecService::EncodeProcess` (`0x40508AC4`, `eCacheFlush = 2`: no full L1 flush; the only cache op is a range clean+invalidate over the encoded bytes). EncodeProcess takes the codec mutex (`jcs+0x20`), programs the codec and returns; the listener's event flag ends the frame (`hw_jpeg_wait`, 250 ms timeout, then `FUN_405092d8` stop + unlock).
   - Two 1 MiB output buffers (ping-pong): while the codec encodes frame N, the loop copies frame N-1 into the ring and draws the HUD.
   - Adjusts `g_jpg_q` (`180..900`) between frames based on previous frame size vs target KB — zero retries per frame.
4. **Capture loop and card writer (branch `mjpeg-fast`):**
   - The recording loop raises its own task to priority 10 (apps start at 20, the GUI runs at 16) and goes back on stop. It polls the LV vsync counter (`LiveViewService+0x7E8`) with `sleep_ms(1)`; the KPHB API has no vsync wait.
   - Chunks go into a RAM ring of 4 blocks (`ring_mb`, default 32 MB = 4 x 8 MB, from the IMAGE pool per clip). A writer task (priority 15, 8 KB stack) writes full blocks to the card; capture never calls `file_write`. With all 4 blocks queued, frames are dropped and counted (`drop=`).
   - On stop: last block to the writer, wait for it, delete the task; `idx1` and the RIFF/AVI header (4096 B, `00dc` chunks from `0x1000`) are written by the main task. The AVI rate is the measured one (see below).
   - Caps at `0xEC000000` B (FAT32 safe) and 36000 frames per clip. Output: `C:\KPHB\MJPEG\MJP_NNNN.AVI`.
5. **RAM burst (slow-mo presets 6..9, `burst_s`, default 3):** one IMAGE pool block for `burst_s` x preset fps x 1.5 x target size, at most the largest free block minus 64 MB (`POOL_MARGIN`; a still capture takes ~57 MB); under 8 MB the clip is refused with `BURST: no RAM, pool max N MB` on the HUD. No writer runs: frames stay in RAM until `burst_s` has passed or the block is full, then the main task writes the block in 4 MB pieces (`BURST -> card N%` on the HUD), and frees it. JPEG, not raw NV12: the codec takes 1-3 ms at 640x368 and 3-9 ms at 720p on the KP, a 848x480 NV12 frame is 610 KB (5-10x a JPEG frame), and raw frames would need a CPU copy and cache maintenance over every frame plus a second encode pass afterwards.

## Presets (0..10)

| # | Name | Sensor Mode | Source (`w×h`) | Output (`w×h`) | Target Capture | AVI Playback FPS | Target Size/Frame |
|---|---|---|---|---|---|---|---|
| 0 | `2K 24p Cinema` | `0x01` | `2000×1126` | `2000×1120` | 24.0 fps | 24 fps | ~320 KB (~7.7 MB/s) |
| 1 | `2K 3:2 30p OpenGate` | `0x07` | `2000×1334` | `2000×1328` | 30.0 fps | 30 fps | ~300 KB (~9.0 MB/s) |
| 2 | `2.5K Scope 1:1 30p` | `0x09` | `6000×1200` | `2560×1088` | 30.0 fps | 30 fps | ~360 KB (~10.8 MB/s) |
| 3 | `3K 2x2 Bin 7.5p` | `0x24` (`eDebugLV=6`) | `3000×2000` | `2992×1680` | 7.5 fps | 8 fps | ~450 KB (~3.4 MB/s) |
| 4 | `1080p50 True` | `0x10` | `2000×1334` | `1920×1088` | 50.0 fps | 50 fps | ~220 KB (~11.0 MB/s) |
| 5 | `1080p60 Scope (stock)` | `0x06` (zero patch) | `2000×800` | `1920×800` | 60.0 fps | 60 fps | ~180 KB (~10.8 MB/s) |
| 6 | `720p100 Slow-Mo` | `0x11` | `2000×800` | `1280×720` | 100.0 fps | 24 fps (4.2× slow) | ~110 KB (~11.0 MB/s) |
| 7 | `540p150 Slow-Mo` | `0x12` | `2000×800` | `960×544` | 150.2 fps | 24 fps (6.3× slow) | ~75 KB (~11.3 MB/s) |
| 8 | `480p200 Slow-Mo` | `0x13` | `2000×572` | `848×480` | 200.3 fps | 24 fps (8.3× slow) | ~55 KB (~11.0 MB/s) |
| 9 | `360p200 Slow-Mo` | `0x13` | `2000×572` | `640×368` | 200.3 fps | 24 fps (8.3× slow) | ~38 KB (~7.6 MB/s) |
| 10 | `HW Bench (JPEG+SD)` | `0x06` (zero patch) | active LV | all `<= src` | bench | — | logs to `MJPEG.LOG` |

> **Real-world FPS note:** Actual sustained capture FPS on the KP is bounded by `min(sensor_fps, 1000 / hw_jpeg_ms, sd_MB_s / target_MB_per_frame)`. Run **Preset 10 (`HW Bench`)** first on the real KP to measure both hardware bottlenecks before tuning `quality_pct`.

## Controls & Configuration

- **Launch:** Open KPHB Launcher (`GREEN+INFO`), select **MJPEG Video** (`bg=1`), close menu (`MENU`).
- **`GREEN` (alone):** Cycle preset `0..10` (on status screen before entering LV, or inside LV followed by re-entering LV so the sensor re-initializes in the new drive mode).
- **`RAW/Fx` (in Live View):** Start / stop recording (`MJP_NNNN.AVI`) or run `HW Bench`. A shutter half or full press or leaving live view also stops (and saves) the clip, a burst too.
- **Stop app:** Toggle **MJPEG Video** off in Launcher — automatically restores `0x406795CC` to stock `0xE3A04006` and clears `eDebugLiveViewMode`.
- **Optional config `C:\KPHB\MJPEG.INI`:**
  ```ini
  preset=0            # 0..9 or bench (default 0)
  quality_pct=100     # 50..150 scaling of target KB/frame (default 100)
  slowmo_out_fps=24   # 0=measured capture fps, 24, 25, or 30 (default 24)
  max_frames=0        # 0=unlimited up to 16384/3.95 GiB
  override_sensor=1   # 1=enable sensor mode switching, 0=keep stock LV mode 0x06
  burst_s=3           # slow-mo presets 6..9: seconds into RAM, then to the card; 0 = stream to the card (0..60)
  ring_mb=32          # RAM between capture and the card writer, 4 blocks (8..256)
  ```
- **Logs:** `C:\KPHB\MJPEG.LOG` records every saved clip and full `HW Bench` tables. A clip line: `SAVED <path> WxH f=<frames> cap=<measured fps> play=<AVI fps> <MB/s> enc=<avg ms per encode> max=<ms> sub=<ms in EncodeProcess: codec mutex wait + setup> fail=<timeouts>/<overflow or empty>/<no SOI> drop=<ring full> miss=<sensor frames never encoded> blk=<blocks written> | burst wmax=<slowest card write ms> stop=<raw|shutter|lv|time|full|max|card|src|app>`, then `buffer freed: pool free A -> B`.
- **AVI frame rate:** normal presets get the measured capture rate (`cap=`, frames 1..N over their capture times) in `avih` (us/frame) and `strh` (rate/scale = fps x 1000 / 1000); slow-mo presets get `slowmo_out_fps` (`play=`), the real rate stays in `cap=`.

## QEMU Verification `[QEMU]`

`tests/test_qemu_mjpeg.py`, two boots on one card (2026-11-29, branch `mjpeg-fast`, ~165 s; zero firmware asserts, zero `ffmpeg -v error` output, `drop=0` in every clip). QEMU's codec stub takes ~50 ms per frame, so its rates say nothing about the KP's.

| Clip / Step | Preset / source | Checked |
|---|---|---|
| `MJP_0001..0004` | 2K 24p (0x01), 2.5K 1:1 (0x09), 3K (eDebugLV=6), 1080p50 (0x10) | size, 3 frames, `avih`/`strh`/ffprobe rate = measured `cap=` (~20 fps in QEMU) |
| `MJP_0005..0006` | 720p100 (0x11), 480p200 (0x13) | 24 fps (`slowmo_out_fps`) in the AVI, `cap=` logged |
| HW Bench, clean stop | stock 0x06 | `MJPEG.LOG` tables; `0x406795CC` back to `0xE3A04006` |
| `MJP_0007` (second boot, one LV entry) | 1080p60 Scope, `ring_mb=8` (4 x 2 MB) | 400 frames, 33 MB through the writer task (`blk=17`: the ring wrapped 4 times), no drop, `wmax=7ms` |
| `MJP_0008` | same LV, GREEN to 360p200, `burst_s=2` | burst block 22.8 MB, `stop=time` after 2 s, 41 frames at 24 fps, pool free total back to its value before the clip |
| `MJP_0009` | same, shutter half press after 0.7 s | `stop=shutter`, 16 frames, valid AVI, pool free restored |

Emulator trap found here: `kp-stub-liveview.c` keeps every LV recipe it has seen since boot and fills all of them each vsync (`fill_recipe`, "all get the frame"). After an LV exit the firmware frees those buffers (the slot addresses change with every LV entry), the pool hands them to the next big allocation, and the stub keeps writing frames into them: in a single-boot test the 8 MB ring got LV pixels over 2.9 MB of `MJP_0007` (frames 228..398 broken). The KP does not do this. The test therefore records the ring and burst clips in a second boot with one LV entry; the stub fix (forget a recipe at `on_stop`) is a handoff task.

## KP Hardware Test Plan (for Owner)

All tests are RAM-only (zero NAND writes). Start from the safest zero-patch step and inspect `C:\KPHB\MJPEG.LOG`:

1. **Step 1 — Hardware Benchmark (`HW Bench`, zero `.text` patch):**
   - Put `preset=bench` in `C:\KPHB\MJPEG.INI` (optional) or cycle to Preset 10 (`HW Bench`).
   - Start **MJPEG Video** from Launcher, enter Still Live View, press `RAW/Fx`.
   - Read `C:\KPHB\MJPEG.LOG`: note real HW JPEG `ms/f` at `640×368..1920×800` and sequential SD `MB/s` + `max stall ms`. This gives the exact hardware FPS ceiling of your KP + SD card.
2. **Step 2 — Zero-patch recording (`1080p60 Scope`, Preset 5):**
   - Uses stock LV mode `0x06` (`2000×800 @ 60 Hz`), zero `.text` patch. Record a 5 s clip with `RAW/Fx`, play `MJP_0001.AVI` on PC, check sustained `cap=` FPS in `MJPEG.LOG`.
3. **Step 3 — Pure-RAM high-res (`3K 2x2 Bin`, Preset 3):**
   - Uses `eDebugLiveViewMode = 6` (pure RAM data write, zero `.text` patch, zero I-cache risk). Verify `SRC:3000x2000` on HUD and `2992×1680` AVI playback.
4. **Step 4 — Sensor-mode presets (`2K 24p`, `1080p50 True`, `720p100`, `540p150`, `480p200`):**
   - **Important L1 I-cache tip:** On a fresh cold boot, start **MJPEG Video** and select the desired preset (or set `preset=0` / `6` / `8` in `MJPEG.INI`) **before entering Live View for the first time**. That way `SelectSensorDriveMode` (`0x406795CC`) is patched before the CPU caches the stock instruction in L1 I-cache.
   - Enter Live View, confirm `SRC:` on the OSD0 HUD (`2000×1126` for `2K 24p`, `2000×1334` for `1080p50`, `2000×800` for `720p100`/`540p150`, `2000×572` for `480p200`/`360p200`), record a 3–5 s clip, and check `MJPEG.LOG` + `ffprobe`.
   - For high-speed presets (`100/150/200 fps`), use Manual exposure (`M` mode) with shutter speed `>= 1/200s` (or `>= 1/400s` at 200 fps) so exposure time doesn't cap sensor frame rate!

## Throughput rework (branch `mjpeg-fast`, 2026-11-29) `[code]` `[QEMU]`

The first KP test capped capture at ~39 fps with an 8-9 ms codec. Changes, one commit each: measured AVI rate; card writes in a writer task behind a RAM ring; codec overlapped with the CPU work; RAM burst for slow motion.

Why some clips encoded at 75-89 ms/frame (from the code; not proven on the KP, the new log fields will tell):
- The old `enc=` was misleading: the time of every encode *attempt* (a codec timeout costs 250 ms) divided by the *saved* frames. A few timeouts per second give 75-89 ms. Now `enc=` is per attempt, plus `max=` and `fail=timeout/overflow/no-SOI`.
- The app task ran at priority 20, below the GUI (16) and the LV tasks. The codec's completion only sets an event flag; the task then waits for every ready task above it. The KP already showed 80-150 ms starvation of a priority-22 task (`ExtTransferSvc`) in busy live view (`docs/usb-live.md`). Capture now runs at 10.
- `EncodeProcess` takes the codec mutex (`jcs+0x20`): a stock codec user holding it blocks the call. `sub=` now measures the time inside `EncodeProcess`.
- Not the cache: with `eCacheFlush=2` EncodeProcess flushes nothing (`FUN_4073b7c0`/`c8` only for 1); our only cache op covers the encoded bytes. Not the crop: it is address arithmetic, no scaler (`cfg+0x24 = 0`).
- The 4-6 fps clips took 175-245 ms per saved frame, more than `enc=`: the SD stalls (up to 86 ms in the bench) were in the same loop. They are in the writer now.

The agent's "asynchronous `JpegCodecPipeService`" path: `hw_jpeg_encode_lv` uses the same direct `EncodeProcess` and waits for it; the `JpegCodecPipeService` mailbox job (`0x00C00001`) is only its fallback, a 3-pass rate-controlled encode through the low-priority `JpegPipeSrv` task (5-16 ms instead of 1-2 ms at 720x480 per agent.c). The Studio's 60 fps comes from small frames. So the app keeps `EncodeProcess` and uses its asynchrony instead: submit, store the previous frame and draw the HUD, then wait. One codec means one frame in flight; the overlap saves the copy and HUD time, not the encode.

Frame wait: the KPHB API has no vsync wait and no LV event flag is known, so the loop still polls the vsync counter with `sleep_ms(1)` (it yields; at most ~1-2 ms late per frame).

### KP test plan for the rework (owner present; RAM only)

Card: `MJPEG.KPHB` from `mjpeg-fast`; read `C:\KPHB\MJPEG.LOG` after each step.
1. Preset 5 (1080p60 Scope, stock LV mode, no patch), `burst_s` irrelevant: record 10 s. Expect `drop=0`, `cap=` near 59.8 if `enc=` < 16 ms, `wmax=` (card stalls) no longer lowering `cap=`; the clip plays at real speed. Note `enc/max/sub/fail/miss`.
2. Preset 6 (720p100), `burst_s=0` (streaming): 10 s. Compare `cap=` with the first test's 26-39 fps; if `enc=` is again 75-89 ms, the new `fail=`, `sub=` and `max=` show which cause it is.
3. Preset 6 with the default `burst_s=3`: HUD `BURST -> card N%` after 3 s, `stop=time`, `buffer freed: pool free A -> A`; then take a still photo (memory is back).
4. Burst abort: start a burst and half-press the shutter (`stop=shutter`), and once by leaving live view with the lever (`stop=lv`): both AVIs play.
5. Big burst: `burst_s=60` on preset 6: the block is clamped to the largest free block minus 64 MB (~250 MB in LV), the clip ends `stop=full`; then a still photo.
6. `ring_mb=8` on preset 1 or 2 (big frames) to see `drop=` counting when the card cannot keep up.

Risks on the KP: the capture task at priority 10 and the writer at 15 sit above the GUI, so the camera UI may lag while recording (both block in waits; a hang is possible if something spins); writes come from a second task (fine in QEMU, the KP's `FileSystemService` serializes calls); a shot during a burst's card write has only the 64 MB margin; a codec that never answers still costs 250 ms per frame (`fail=` counts it).

## First KP test (owner, 2026-11-29) `[KP]`

Card: emu-level1 + `MJPEG.KPHB`, `MJPEG.INI` per step; clips checked with `ffprobe`/`ffmpeg` (MJP_0002, MJP_0007 downloaded: decode clean, sharp frames).

| Step | Result |
|---|---|
| HW Bench (5 runs, LV source 2000x600, lever in movie) | JPEG 640x368 1-3 ms, 848x480 2.6-10.5 ms, 960x544 2.8-14 ms; SD 16-23 MB/s, stalls up to 86 ms |
| Preset 3 (3K), lever movie | 2000x592, 38.7 fps captured, written as 8 fps (2.4-4.8x too slow on playback) |
| Preset 3 (3K), still LV | **2000x1328**, 19.0 fps, enc 22 ms: eDebugLiveViewMode=6 did not switch the sensor (source stayed 2000x1334) |
| Preset 6 (720p100), cold boot, app started before LV | 1280x720: two clips 26.5/38.9/33.6 fps (enc 8-9 ms), three clips 4.1-5.7 fps (enc 74-89 ms); with and without USB the same |
| Sensor rate in that LV | `SelectSensorDriveMode` word patched (`mov r4, #0x11` at 0x406795CC) but the LV vsync counter (LiveViewService+0x7E8) ran at **59.8/s**: the patch does not change the still-LV sensor mode |

Findings: the ~39 fps ceiling is the recording loop, not the encoder (8-9 ms/frame at 720p): synchronous `EncodeProcess`, SD writes in the same loop (stalls up to 86 ms) and 1 ms sleep polling. The Studio feed reaches 60 fps with asynchronous `JpegCodecPipeService` jobs (lv-jpeg.md). The AVI frame rate is the preset's target, not the measured capture rate.

Memory for a RAM burst (KP, `shell SYS_mplt`, 2026-11-29): pool IMAGE on the status screen 698,984,448 B free, largest gettable block 423,733,248 B; in LV (GUI mode 12, FramingAdjustMode) 759,347,200 B free, largest gettable **316,292,096 B**. About 250 MB leaves margin: ~400 raw 848x480 NV12 frames (2 s at 200 fps) or ~2300 720p JPEG frames.
