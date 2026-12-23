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

| Mode ID | Bayer Table (`GetCaptureBayerParameterNumber`) | Active NV12 (`w × h`, pitch) | Sync ID | Exact Sensor FPS | Notes |
|---|---|---|---|---|---|
| `0x01` | 10 | `2000 × 1126` (`0x800`) | 5 | **23.99 fps** | Factory 24p Movie sensor readout |
| `0x06` | 4 | `2000 × 800` (`0x800`) | 10 | **59.98 fps** | Stock Still LiveView (zero `.text` patch) |
| `0x07` | 9 | `2000 × 1334` (`0x800`) | 12 | **29.97 fps** | 3:2 Open Gate readout |
| `0x09` | 0 | `6000 × 1200` (`0x17C0`) | 13 | **30.00 fps** | 1:1 unbinned full-width strip (AF-zoom mode) |
| `0x10` | 9 | `2000 × 1334` (`0x800`) | 14 | **50.00 fps** | True `>1080`-line progressive readout at 50 Hz (stock `1080i60` mode `0x03` only reads `2000×600`) |
| `0x11` | 4 | `2000 × 800` (`0x800`) | 15 | **100.00 fps** | Factory high-speed CAF 100 Hz readout |
| `0x12` | 4 | `2000 × 800` (`0x800`) | 16 | **150.22 fps** | Factory high-speed CAF 150 Hz readout |
| `0x13` | 6 | `2000 × 572` (`0x800`) | 17 | **200.30 fps** | Factory high-speed CAF 200 Hz readout |
| `0x24` | 13 | `3000 × 2000` (`0xBE0`) | 25 | **7.49 or 14.99 fps** (see "True 3K") | 2×2 binned 6 MP readout via `eDebugLiveViewMode = 6` (pure RAM data write) |

## Pipeline Architecture `[code]` `[QEMU]`

1. **Frame source discovery (`get_lv_frame_src`):**
   - Calls `LiveViewServiceFactory` (`FUN_4054c470`, `0x4054C470`):
     - `lv = *(fac + 0x04)` (`LiveViewService`; VSYNC counter at `lv + 0x7E8`)
     - `lvbm = *(fac + 0x1C)` (`LiveViewBufferManager`; 4 YCC slot bases at `lvbm + 0x4C + slot*4`, UV plane offset at `*(lvbm + 0x108)`)
     - `bset = *(fac + 0x20)` (`CaptureBayerParameterSetting`; active `CaptureBayerParameter*` at `*(bset + 0x17E4)`, `w/h/pitch` at `+6/+8/+10`)
   - Still LV: slot 0. Rotating sources (movie, drive modes 0x10..0x17, `3k_rot=1`): slot `(YWBANK bank - 2) & 3`, see "Steady timing" at the end. Falls back to `LCD_MAIN` (`720×480`) only if `ColorProcess` buffers are unavailable.
2. **Reversible sensor mode switching:**
   - **Zero-patch (`0x06`):** uses stock Still LV directly.
   - **Pure data write (`eDebugLV = 6` -> `0x24`):** writes `*(u32*)(*(fac + 0x14) + 0x10) = 6` and `*(u8*)(*(fac + 0x14) + 0x0F) = 1`; cleared on preset change / exit.
   - **Sync-table redirect (`0x11`, `0x12`, branch `lv-sensor-modes`):** keeps stock mode 6 and points SynchronousSignalDriver sync entry 0xA at entry 0xF/0x10 (100/150 Hz), a heap data write; see "Sensor drive modes in still LV".
   - **1-word RAM patch (`0x01, 0x07, 0x09, 0x10, 0x13`):** patches `SelectSensorDriveMode` (`0x406795CC`, stock `mov r4, #6` = `0xE3A04006`) via the uncached RW DRAM alias to `0xE3A04000 | mode`, then evicts the line from the L1 I-cache (64 `bx lr` stubs at the same VA mod 8 KB), and restores `0xE3A04006` on exit.
3. **1-pass HW JPEG encode + closed-loop adaptive Q, overlapped with the CPU work:**
   - Center-crops MCU16-aligned `(out_w, out_h)` directly via `(ysa, csa, pitch)` — zero resize, zero CPU pixel copy.
   - `hw_jpeg_submit` calls `JpegCodecService::EncodeProcess` (`0x40508AC4`, `eCacheFlush = 2`: no full L1 flush; the only cache op is a range clean+invalidate over the encoded bytes). EncodeProcess takes the codec mutex (`jcs+0x20`), programs the codec and returns; the listener's event flag ends the frame (`hw_jpeg_wait`, 250 ms timeout, then `FUN_405092d8` stop + unlock).
   - Two 1 MiB output buffers (ping-pong): while the codec encodes frame N, the loop copies frame N-1 into the ring and draws the HUD.
   - Adjusts `g_jpg_q` (`180..900`) between frames based on previous frame size vs target KB — zero retries per frame.
4. **Capture loop and card writer (branch `mjpeg-fast`):**
   - The recording loop raises its own task to priority 8 (above `LiveViewSvc`, 9; apps start at 20, the GUI runs at 16) and goes back on stop. It never spins: it waits on the LV VSYNC event flag, sleeps to the timed start and waits on the codec's event flag ("Steady timing" at the end).
   - Chunks go into a RAM ring of 4 blocks (`ring_mb`, default 32 MB = 4 x 8 MB, from the IMAGE pool per clip). A writer task (priority 15, 8 KB stack) writes full blocks to the card; capture never calls `file_write`. With all 4 blocks queued, frames are dropped and counted (`drop=`).
   - On stop: last block to the writer, wait for it, delete the task; `idx1` and the RIFF/AVI header (4096 B, `00dc` chunks from `0x1000`) are written by the main task. The AVI rate is the measured one (see below).
   - Caps at `0xEC000000` B (FAT32 safe) and 36000 frames per clip. Output: `C:\KPHB\MJPEG\MJP_NNNN.AVI`.
5. **RAM burst (slow-mo presets 6..9, `burst_s`, default 3):** one IMAGE pool block for `burst_s` x preset fps x 1.5 x target size, at most the largest free block minus 64 MB (`POOL_MARGIN`; a still capture takes ~57 MB); under 8 MB the clip is refused with `BURST: no RAM, pool max N MB` on the HUD. No writer runs: frames stay in RAM until `burst_s` has passed or the block is full, then the main task writes the block in 4 MB pieces (`BURST -> card N%` on the HUD), and frees it. JPEG, not raw NV12: the codec takes 1-3 ms at 640x368 and 3-9 ms at 720p on the KP, a 848x480 NV12 frame is 610 KB (5-10x a JPEG frame), and raw frames would need a CPU copy and cache maintenance over every frame plus a second encode pass afterwards.
   **Pre-record (`prerec_s=N`):** the same block used as a loop (`loop_room`): each frame pushes out the oldest ones, by place
   and by count (N s of sensor frames). RAW, a half press of the shutter or leaving live view stops it and `loop_close` writes
   what is kept, oldest first, with a fresh index. N is an upper limit: 3K reserves ~14 MB per second and the block leaves 64 MB of
   the pool free. The screen shows `PRE-REC` once at the start and is not redrawn. In the GREEN list INFO steps it: off, 3, 5, 10 s, 5 s + ON, 5 s + motion. `tests/test_mjpeg_prerec.py` checks the loop
   on the host, `run_prerec_steps` in QEMU.
   **Pre-record that goes on (`prerec_go=1`, "5 s + ON" in the list):** RAW does not end the clip but starts it: what the loop
   holds becomes its beginning (`loop_go`), and the block stays in use as one ring of bytes that the writer task empties from the
   oldest one (`go_write`) while new frames go in behind (`go_room`). One more RAW ends it. A card that is too slow costs frames
   only when the whole block is full (`drop=`). The SAVED line has `go`. Not together with `motion`.
   **Clip on movement (`motion=1..9` with `prerec_s`):** from 1 s after the start the loop looks at the LCD's live view picture
   12 times a second (24 x 16 cells, `kphb_motion.h`, the same detector as Motion Shot). Four moved cells end the clip a third
   of N seconds later, so two thirds of it show what came before; then the next clip is armed, at most 20 after one RAW. No
   picture is seen while a clip is written to the card. `run_motion_steps` in QEMU.

## Presets (0..10)

| # | Name | Sensor Mode | Source (`w×h`) | Output (`w×h`) | Target Capture | AVI Playback FPS | Target Size/Frame |
|---|---|---|---|---|---|---|---|
| 0 | `2K 24p Cinema` | `0x01` | `2000×1126` | `2000×1120` | 24.0 fps | 24 fps | ~320 KB (~7.7 MB/s) |
| 1 | `2K 3:2 30p OpenGate` | `0x07` | `2000×1334` | `2000×1328` | 30.0 fps | 30 fps | ~300 KB (~9.0 MB/s) |
| 2 | `2.5K Scope 1:1 30p` | `0x09` | `6000×1200` | `2560×1088` | 30.0 fps | 30 fps | ~360 KB (~10.8 MB/s) |
| 3 | `3K 16:9 15p` | `0x24` (`eDebugLV=6`, sync `0x19` stock timing, div=1) | `3000×2000` | `2992×1680` | 14.99 fps (KP) | 15 fps | ~480 KB (~7.2 MB/s) |
| 4 | `1080p50 True` | `0x10` | `2000×1334` | `1920×1088` | 50.0 fps | 50 fps | ~220 KB (~11.0 MB/s) |
| 5 | `1080p60 Scope (stock)` | `0x06` (zero patch) | `2000×800` | `1920×800` | 60.0 fps | 60 fps | ~180 KB (~10.8 MB/s) |
| 6 | `720p100 Slow-Mo` | `0x11` | `2000×800` | `1280×720` | 100.0 fps | 24 fps (4.2× slow) | ~110 KB (~11.0 MB/s) |
| 7 | `540p150 Slow-Mo` | `0x12` | `2000×800` | `960×544` | 150.2 fps | 24 fps (6.3× slow) | ~75 KB (~11.3 MB/s) |
| 8 | `480p200 Slow-Mo` | `0x13` | `2000×572` | `848×480` | 200.3 fps | 24 fps (8.3× slow) | ~55 KB (~11.0 MB/s) |
| 9 | `360p200 Slow-Mo` | `0x13` | `2000×572` | `640×368` | 200.3 fps | 24 fps (8.3× slow) | ~38 KB (~7.6 MB/s) |
| 10 | `HW Bench (JPEG+SD)` | `0x06` (zero patch) | active LV | all `<= src` | bench | — | logs to `MJPEG.LOG` |
| 11 | `3K 3:2 22p` | `0x24` (`eDebugLV=6`, sync `0x19` 758x4240) | `3000×2000` | `2992×2000` | 22.44 fps | 22 fps | ~560 KB (~12.6 MB/s) |
| 12 | `3K 16:9 24p` | `0x24` (`eDebugLV=6`, sync `0x19` 708x4248) | `3000×2000` | `2992×1680` | 23.98 fps | 24 fps | ~480 KB (~11.5 MB/s) |

> **Real-world FPS note:** Actual sustained capture FPS on the KP is bounded by `min(sensor_fps, 1000 / hw_jpeg_ms, sd_MB_s / target_MB_per_frame)`. Run **Preset 10 (`HW Bench`)** first on the real KP to measure both hardware bottlenecks before tuning `quality_pct`.

## Controls & Configuration

- **Launch:** open the launcher (AF mode button + `INFO`, or `GREEN+INFO`), OK on **MJPEG Video** (`bg=1`); the launcher closes by itself.
- **AF mode button or `GREEN` (alone, on release, on the status screen, the control panel or in live view):** opens the preset list. UP/DOWN picks the preset, LEFT/RIGHT the quality (50..150 %), OK takes them, MENU or GREEN cancels. The choice is written into `MJPEG.INI` (other lines are kept). A preset picked inside live view needs leaving and re-entering it, so the sensor starts in the new drive mode. GREEN+INFO (the launcher) does not touch the preset.
- **`RAW/Fx` (in Live View):** Start / stop recording (`MJP_NNNN.AVI`) or run `HW Bench`. A shutter half or full press or leaving live view also stops (and saves) the clip, a burst too.
- **Stop app:** Toggle **MJPEG Video** off in Launcher — automatically restores `0x406795CC` to stock `0xE3A04006` and clears `eDebugLiveViewMode`.
- **Optional config `C:\KPHB\MJPEG.INI`:**
  ```ini
  preset=0            # 0..9 or bench (default 0)
  quality_pct=100     # 50..150 scaling of target KB/frame (default 100)
  slowmo_out_fps=24   # 0=measured capture fps, 24, 25, or 30 (default 24)
  max_frames=0        # 0=unlimited up to 36000 frames / 3.68 GiB; counts encoded frames
  override_sensor=1   # 1=enable sensor mode switching, 0=keep stock LV mode 0x06
  burst_s=3           # slow-mo presets 6..9: seconds into RAM, then to the card; 0 = stream to the card (0..60)
  prerec_s=0          # pre-record, every preset: RAW arms a loop in RAM, the next RAW writes the last N s (0..30, 0 = off)
  prerec_go=0         # 1: that RAW writes them and goes on recording, one more RAW ends the clip
  motion=0            # with prerec_s: a movement saves the clip by itself (1..9 = sensitivity, 0 = off)
  sound=1             # 1 (default) = 48 kHz stereo sound from the camera's microphone; 0 = silent clips (docs below)
  ring_mb=32          # RAM between capture and the card writer, 4 blocks (8..256)
  lv_cap=1            # 1 (default) = LV AE exposure of at most one sensor frame; 0 = the firmware's 2..6 (docs below)
  ```
- **High frame rates (KP, 2026-11-30):** pick the preset on the status screen (or leave LV and re-enter: the sensor mode changes only at LV entry). Preset 6 gives real 100 fps when the LV auto-exposure keeps its exposure under one frame (`lvae svr=0` in `MJPEG.LOG`): bright light, or the exposure cap (on by default since 2026-12-23). The M-mode shutter and ISO do not set the LV exposure; with `svr=1` the sensor skips every other frame (50 fps).
- **Logs:** `C:\KPHB\MJPEG.LOG` records every saved clip and full `HW Bench` tables. A clip line: `SAVED <path> WxH f=<frames> cap=<measured fps> play=<AVI fps> <MB/s from first to last frame> enc=<avg ms per encode> max=<ms> sub=<ms in EncodeProcess: codec mutex wait + setup> fail=<timeouts>/<overflow or empty>/<no SOI> pink=<frames from an unwritten LV buffer, 0 expected> drop=<ring full> miss=<sensor frames never encoded> blk=<blocks written> | burst wmax=<slowest card write ms> stop=<raw|shutter|lv|time|full|max|card|src|app>`, then `buffer freed: pool free A -> B`. Each LV entry adds (2.5 s in) `sensor` (drive mode, sync, SG HD x VD, measured VD/s), `lvae` (the LV AE's SVR/SHR and limits, `lvcap`) and `yw` (ColorProcess Ch0 bank registers vs the LV slots).
- **AVI frame rate:** normal presets get the measured capture rate (`cap=`, frames 1..N over their capture times) in `avih` (us/frame) and `strh` (rate/scale = fps x 1000 / 1000) (a clip with sound: see "Sound", Length); slow-mo presets get `slowmo_out_fps` (`play=`), the real rate stays in `cap=`.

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
   - Uses `eDebugLiveViewMode = 6` (pure RAM data write, zero `.text` patch, zero I-cache risk). Start the app before LV is entered; verify `SRC:3000x2000` on HUD and `2992×1680` AVI playback (steps and expected log lines: "True 3K").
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

Frame wait: the KPHB API has no vsync wait, so the loop still polls the vsync counter with `sleep_ms(1)` (it yields; at most ~1-2 ms late per frame). The LV VSYNC event flag and how to wait on it: "LV VSYNC event flag" at the end (the app change is the owner's).

### KP test plan for the rework (owner present; RAM only)

Card: `MJPEG.KPHB` from `mjpeg-fast`; read `C:\KPHB\MJPEG.LOG` after each step.
1. Preset 5 (1080p60 Scope, stock LV mode, no patch), `burst_s` irrelevant: record 10 s. Expect `drop=0`, `cap=` near 59.8 if `enc=` < 16 ms, `wmax=` (card stalls) no longer lowering `cap=`; the clip plays at real speed. Note `enc/max/sub/fail/miss`.
2. Preset 6 (720p100), `burst_s=0` (streaming): 10 s. Compare `cap=` with the first test's 26-39 fps; if `enc=` is again 75-89 ms, the new `fail=`, `sub=` and `max=` show which cause it is.
3. Preset 6 with the default `burst_s=3`: HUD `BURST -> card N%` after 3 s, `stop=time`, `buffer freed: pool free A -> A`; then take a still photo (memory is back).
4. Burst abort: start a burst and half-press the shutter (`stop=shutter`), and once by leaving live view with the lever (`stop=lv` or `stop=src`: the source falls back to the LCD plane before the GUI mode changes; before the fix it kept encoding that plane at ~500 fps until `stop=full` and starved the GUI, KP 2026-11-29): both AVIs play.
5. Big burst: `burst_s=60` on preset 6: the block is clamped to the largest free block minus 64 MB (~250 MB in LV), the clip ends `stop=full`; then a still photo.
6. `ring_mb=8` on preset 1 or 2 (big frames) to see `drop=` counting when the card cannot keep up.

Risks on the KP: the capture task at priority 10 and the writer at 15 sit above the GUI, so the camera UI may lag while recording (both block in waits; a hang is possible if something spins); writes come from a second task (fine in QEMU, the KP's `FileSystemService` serializes calls); a shot during a burst's card write has only the 64 MB margin; a codec that never answers still costs 250 ms per frame (`fail=` counts it).

### KP test of the rework (owner, 2026-11-29) `[KP]`

All 6 steps passed (MJPEG.LOG, `ffprobe`/`ffmpeg` 0 errors on the downloaded clips):

| step | clip | result |
|---|---|---|
| 1. preset 5, 10 s | `MJP_0013` 1920x800 | **59.97 fps** (was 17.9-30.8), enc 5 ms max 9, drop 0, card stall wmax 285 ms absorbed by the ring |
| 2. preset 6 streaming | `MJP_0014` 1280x720 | **50.02 fps** (was 26-39), enc 5 ms, drop 0; = the sensor rate (`vd/s*10=500`): the app is no longer the limit, 100 Hz is not reached |
| 3. preset 6 burst 3 s | `MJP_0015` | 151 f, 50.2 fps, `stop=time`, pool restored |
| 4. burst + half press / lever | `MJP_0020` / `MJP_0021` | `stop=shutter` 117 f / `stop=src` 204 f, both 50 fps, UI as stock |
| 5. burst 60 s + still | `MJP_0022` | 3000 f, 49.99 fps, `stop=time`, pool restored, the still shot fine |
| 6. preset 1, `ring_mb=8` | `MJP_0023` 2000x1328 | **30.01 fps** (was 19), enc 10 ms, drop 0, wmax 85 ms; sensor mode 7 (`vd/s*10=299`) |

Found and fixed during the test: leaving LV with the lever mid-burst encoded the LCD-plane fallback (its "vsync" is the
ms tick) at ~500 fps until `stop=full` and starved the GUI (slow UI); the clip now ends `stop=src` when the source stops
being the full-size LV buffer. The HUD is not drawn outside LV, and OSD0 is only turned off while it shows the app's
buffer (turning it off blindly blanked the firmware's status screen). `miss=` ignored backward vsync steps (was 64k).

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

## Sensor drive modes in still LV (2026-11-29, branch `lv-sensor-modes`)

Tags: [code] fw 1.31 disassembly/decompilation, [QEMU] gdb breakpoints and memory reads on the QEMU `kp` machine (no I-cache, VSYNC stub fixed at 30 Hz), [G] guess.

### 1. Who picks the drive mode

- [code] Only `LiveViewService::SelectSensorDriveMode(lv, movie, zoom, r3)` 0x406795C0 computes a mode; no other code writes one. Its 7 call sites: `SetupLiveView` 0x4067B708 (`movie = lv+0x959C`, zoom 0x100), `FUN_40679814` 0x406798B0/0x406799E4 (LV re-select on flags `lv+0x7D4` bit 0/1, zoom 0x100), `FUN_4067a274` 0x4067A3D8 (zoom `lv+0x94B8`, set by magnify `FUN_4067c540`), `FUN_4067a4c8`/`FUN_4067a628` (zoom `*(lv+0xA80)+0x3428)+8`), `FUN_4067ab78` 0x4067AD90 (recipe +0x442/+0x450). The result goes to FrontEndViewDriver (`lv+0xA38`) +0x24 (next) / +0x20 (current).
- [code] Still LV at zoom 1x (`zoom <= 0x100`, movie 0): `lv+0x7DB` (StartLiveView kind; 0 still, 1 movie, 2/3 with request bit 0x80000/0x100000) = 2 or 3 gives 0xB; else eDebugLiveViewMode on (below) gives 0x18..0x24; else the default `r4 = 6` set at **0x406795CC**. So 0x406795CC **is** the still-LV path (and the only default). Zoom 1x-8x gives 7/8/0xC/0xD, >= 8x gives 9/10/0xE/0xF, movie gives 1..5. Modes 0x10..0x17 are never returned: the high-speed modes are dead code on the KP (no AF-C gating either, they are simply unused).
- [code] The mode reaches the sensor only through `LVS::fn_40673c10` (SLVS-EC training) -> `FUN_409d02d8` -> `FUN_409d0290`: `FUN_409cff94` sets the sensor readout from `GetCycleFieldUniversal(mode)`, and `FUN_409cfcb8(mode)` (GetSyncSignal) gives the sync id that `FUN_409fafe8` programs into the SG (`SynchronousSignalDriver` = `*(*(lv+0xA38)+0x10)+0x14`; its PWM register driver `m_PPUControlPwmRegDriver` at +0x90: HD period-1 at +0x64, VD lines at +0x6A). That happens in `SetupLiveView` and in `FUN_40676bac`/`FUN_40678474` (mode change while LV runs). `FUN_4067ab78` can change +0x24 and the Bayer window without reprogramming the sensor.
- [QEMU] Still LV entry calls SelectSensorDriveMode once (from SetupLiveView, `lr` 0x4067B70C, kind 0, zoom 0x100) and never before it at boot; stock: mode 6, sync 0xA, SG HD 758 x VD 1586, Bayer table 4 = 2000x800. With `mov r4,#0x11` written before LV: mode 0x11, sync 0xF, HD 540 x VD 1334 (100 Hz). With 0x13: sync 0x11, HD 540 x VD 666, Bayer 6 = 2000x572. So in the logic the patch works.
- [code] `lv+0x7E8` is incremented by `FUN_406710d0` on interrupt 0x80000001, the ImageInterruptDriver enable bit 0 at 0x2004002C (mask 0x1111), which the QEMU stub models as the sensor VSYNC (GIC 65); it is reset only in SetupLiveView. So it counts sensor (SG) VD, not the display [code, 75%].
- Why the KP stayed at 59.8/s: not settled. The patched word did land in DRAM (read back). The likely cause is a stale L1 I-cache line (USR mode cannot invalidate; QEMU has no I-cache, and its boot never runs the function before LV, so it would need an earlier LV in that power cycle or a prefetch) [G]. The KP's "still LV source 2000x1334" in the 3K run is Bayer table 9 or 2, i.e. modes 7/0xC/0x10/0x22 or 0x14/0x19, not 6 or 0x24: most likely a magnified LV (zoom > 1x gives mode 7, 2000x1334 at 30 Hz) or a later re-select [G]. The new `sensor_diag` line answers both on the next run.

### 2. What the high-speed modes need

- [code] Sync table (`FUN_409f92c4`, entry k at `ssd+0x14+4k` -> u16 {HD clocks, 100, div, VD lines, half, alt}): 0xA = 758 x 1586 (mode 6, 59.98 Hz); 0xF = 540 x 1334 (100.0 Hz), 0x10 = 540 x 888 (150.2 Hz), 0x11 = 540 x 666 (200.3 Hz), 0xE = 540 x 2668 (50 Hz). Same SG clock, so the rates follow from HD x VD.
- [code] Modes 0x11 and 0x12 have the **same** sensor readout (`GetCycleFieldUniversal` 9 -> readout 4) and Bayer window (table 4, 2000x800) as mode 6; only the sync entry differs. Mode 0x13 uses readout 5 and table 6 (2000x572), needed because 800 lines do not fit a 666-line frame.
- [code] For sync ids 0xE..0x11 the VD count is scaled by `ssd+0x94`/1024 (vfunc +0x30; 1024 in QEMU), also in `GetAnySycSignalVSyncTimeUs`. AE and the display delay read the timings through the same SSD (`FEVD+0x14` = the same object [QEMU]) by sync id, so a redirected entry is seen consistently.
- Who sets `ssd+0x94` (2026-11-30, code + QEMU gdb, `tools/qemu_movie_af_probe.py`): getter vtable +0x30 = 0x40a5d510 (`ldrh [r0,#0x94]`), **setter vtable +0x2c = 0x40a5d518** (`strh r1,[r0,#0x94]`; not +0x34: +0x34 of vtable 0x40e2024c is the -8 offset of the second base), each the only pointer to it. The SSD constructor `FUN_409f92c4` sets 0x400. The only callers go through `FUN_409d0568(fevd, v)` (FEVD+0x14 -> vfunc +0x2c), called at two sites:
  - `LiveViewServiceAeAfAwb::SetupAutoExposure` 0x4069c9f8: 0x400 when its argument 2 is non-zero (a reset; [QEMU] once at the movie lever, lr 0x4069c9fc).
  - `FUN_4069cc5c` 0x4069cdc8 (the AF exposure apply, from `FUN_4069cf80`; [QEMU] at each half press, lr 0x4069cdcc): `FUN_409c28a0` first splits the AF exposure time t (LVA +0x594) by the VD time T of the AF sensor mode: LVA +0x59c = n = t / T (whole VDs), +0x5a0 = L = the rest as lines (≥ 4, even). n = 0 gives **0x400**; else, with V = the VD lines of that mode's sync entry (`GetHdInVdContrastAfOriginal` 0x409d0578, modes 0x10..0x17 -> sync 0xE, 0xF, 0x10, 0x11, 0x14, 0x16, 0x17, 0x18; another mode asserts), **scale = ceil(1024 ((n+1) V - L + 1) / V)** (code: `udiv(1024 V n + 1025 V - 1024 L + 1023, V)`): the frame is stretched to fit the exposure.
  - Effect: the SG programming `FUN_409f9d28` writes VD = (VD x div x scale + 512) >> 10 lines for sync 0xE..0x11 only. So the scale lengthens the frame only in those four syncs and only for an AF exposure of a VD or more (50 Hz: 20 ms, 100 Hz: 10 ms, 200 Hz: 5 ms). The 100 Hz redirect (sync id stays 0xA) is never scaled; the mode 0x11 / 0x13 word patch is, in a dark scene.
  - [QEMU] The movie-standby contrast AF switches the SG to sync 0x11 (200 Hz) during the search and back to sync 6 on release (`docs/af.md`, scan engine in QEMU), so the scale is live during every such search. Value 0x400 throughout (boot, movie lever, AF; the AF exposure there is below one VD, n = 0).
  - KP comparison (needs the owner): `sensor_diag`'s `hs=` reads it 2.5 s after LV entry, outside AF, where it is 1024 by construction. A useful reading is during a half press in a dark scene (AF exposure ≥ 5 ms at 200 Hz), e.g. a KPHB poll of `ssd+0x94` and `ssd+0x80` (sync id) every frame while AF runs; expected > 1024 there.
- [code] The VD can be lengthened at run time (`FUN_409fa27c`: div x n lines, [G] AE for long shutter times) and is toggled by +-1 line (`FUN_409fa2b4`, +0x98/+0x9A; [G] display phase lock). So shutter times longer than the frame (10 ms at 100 Hz) will lower the rate: use M mode, 1/250 s or shorter.
- No DC/CC handshake depends on the drive mode in this path [code: none found; CC traffic in LV is AF/aperture].

### 3. eDebugLiveViewMode

- [code] LiveViewState (`lv+0xA7C` = `factory+0x14`): +0xF on/off, +0x10 index (0..12 -> 0x21,0x19,0x1B,0x1D,0x1F,0x22,**0x24**,0x1A,0x1C,0x1E,0x23,0x18,0x20; > 15 logs "Error eDebugLiveViewMode Max"). Set by the LiveViewDebugService shell command `m` (`FUN_4098d54c`, "Fixed Sensor Mode %d %d"); cleared only by the constructor. Adjust bit 0x34 (`FUN_40728cc0`) forces it on with the index from adjust +0xCC.
- [code] It is read on every SelectSensorDriveMode call (still, zoom 1x, kind 0/1), by the LV buffer setup `FUN_4054d118` (6096x4144 buffers; index 6 picks buffer ids 0x10/0x11), and it disables the normal display update in `FUN_40671aa8`. It takes effect at the next SetupLiveView, so it must be written before LV entry. [QEMU] 3K preset gives mode 0x24, 3000x2000.
- The KP result (2000x1334) is not explained by the code path; see the diag line.

### True 3K: preset 3, drive mode 0x24 (2026-12-01, branch `mjpeg-3k`; QEMU and static analysis, no KP run yet)

- [KP, 2026-12-01] Works on the camera: `sensor mode=36 sync=25 hd=758 vd=6348 ... vd/s*10=149..157 dbg=1:6`; `MJP_0050`/`MJP_0051` 2992x1680, cap 14.99/15.02 fps, 6.9 MB/s, enc 13 ms (max 15), drop 0, pink 0, square pixels (DAR 187:105). So 0x24 runs at **15 fps** (the SG registers were right, the firmware's VD time 133 ms is not). Armed with `live=1` (gui 22) the first diag still said mode 6; after leaving and re-entering LV it was 0x24. `cpw=39/41/to213`: in 0x24 (YWCTL 0xF11) ColorProcess status never reads idle within the 40 ms bound, so the still-LV idle wait does not protect 3K frames; tear check with a pan pending.

Tags: [code] fw 1.31 disassembly/decompilation, [QEMU] gdb and memory reads on the `kp` machine, [KP log] the owner's `MJPEG.LOG` of 2026-11-30, [G] guess.

What the firmware does with the flag:
- [QEMU] With eDebugLV on=1, index=6 written before the lever goes to LV, `SetupLiveView` calls `SelectSensorDriveMode` once (lr 0x4067B70C, kind 0, zoom 0x100) and gets **0x24**; the buffer setup `FUN_4054D118` runs three times (twice as the allocation pre-check `LVS::fn_4067C7F4`, once in SetupLiveView) and sees the flag each time. Diag: `sensor mode=36 sync=25 hd=758 vd=6348`, Bayer table 13 = 3000x2000, pitch 3040, 4 YCC slots 50,524,160 B apart (6096x4144x2), UV plane at +0x1817700. The same after: app started from the launcher while the lever is at LV (the INFO key of GREEN+INFO puts the GUI in the control panel, mode 28, which ends the LV session; LV starts again on the way back), and after a stock LV session earlier in the boot.
- [code] Nobody resets the flag. The object is `LiveViewDebugService` (factory+0x14 = `lv+0xA7C`, also held by LVA+0x3C and recipe+0x88; 0x18 bytes, constructor `FUN_4098CDF8`). Its fields are reached through its own methods (0x4098CD00..0x4098D800); the only one that writes +0xF/+0x10 is `FUN_4098D54C`, called only by the shell command `VIEW_Mode` (0x409F0000) [~90 %: an inlined setter elsewhere is not excluded]. So the app's write is the same as Ricoh's own `VIEW_Mode m 6`. [QEMU] gdb write watchpoints on +0xC..+0x13 over the app start, a 3K LV session with a half press (AF: SelectSensorDriveMode runs twice more, 0x24 each time) and a clip, playback, MENU and a second LV session: the app's two writes and nothing else.
- [code] The flag is read only while an LV session is being set up (`SelectSensorDriveMode`, `FUN_4054D118`) and per frame for side effects (`FUN_40671AA8`, `FUN_40678D88`, sub-image off in `SetupDevelopmentDestinationCh1`: recipe+0x188 = 0). A write while a session is up changes nothing until LV is left and entered again. `FUN_40679814` (the still/movie re-select on `lv+0x7D4` bits 0/1) would pick 0x24 in a running session, but without `FUN_4054D118`, so with the 6080x1334 slots: not used.
- [code] Movie LV never reads the flag (`SelectSensorDriveMode` with movie != 0 returns 1..5): 3K is still LV only.

Why the KP's "3K" was 2000x800:
- [KP log] `MJP_0048`: `sensor mode=6 sync=10 hd=758 vd=1586 kind=0 zoom=256`, slots 0xF78800 (16.2 MB) apart. Mode 6 and the 6080x1334 slots both mean the flag was 0 when that LV session was set up.
- [code + QEMU] With the flag set, that outcome is impossible in the firmware's logic. So the flag was written after that session's SetupLiveView: the preset was picked with GREEN inside LV (the old build then recorded the stock frame and only said "Re-enter LV"), or the app was started while an LV session was up and the session was not restarted (for example started through the USB agent, not the launcher) [G, ~70 %]. Not excluded: something outside the firmware's LV code clears the flag on the KP [G]. The new log lines below tell these apart in one run.

Other readouts wider than 2000 [code; Bayer sizes read in QEMU]:

| eDebugLV index | mode | Bayer table: frame | sync entry (HD x VD, div) | rate |
|---|---|---|---|---|
| 6 | 0x24 | 13: 3000x2000, pitch 3040 | 0x19 (1516 x 3174, 2) | 7.49 Hz by the firmware's own VD time (`GetAnySycSignalVSyncTimeUs`: LVA+0x6848 = 133,447 us [QEMU]); 14.99 Hz if the SG counts as programmed (HD 758 x VD 6348, the way every div 1 mode counts) [G]. The KP's `vd/s*10` decides. |
| 0 / 12 | 0x21 / 0x20 | 8 / 14: **6000x4000**, pitch 6080 | 0x13 (1620 x 8888, 1) | 5.0 Hz |
| 11 | 0x18 | 1: 6000x1200 | 0x13 | 5.0 Hz |
| 1, 2, 3, 4, 5, 7, 8, 10 | 0x19, 0x1B, 0x1D, 0x1F, 0x22, 0x1A, 0x1C, 0x23 | 2000 wide (x 1334, 800, 572, 160, 1334, 1126, 676, 1126) | 0x1A (758 x 3174) | 29.97 Hz |
| 9 | 0x1E | none: `GetCaptureBayerParameterNumber` asserts | | do not use |

- So the data-only choices above 2000 wide are 3000x2000 and 6000x4000 at 5 Hz (the 6096x4144 debug buffers are made for it; a 3840x2160 1:1 crop would be one preset line, not added). 6000x1200 at 30 Hz is mode 9 (preset 2, `2.5K Scope`): the 0x406795CC word patch, which the KP runs since the I-cache eviction ([KP log]: `mode=7 sync=12 vd/s*10=299` on preset 1).

Buffers and codec for the 3000x2000 frame:
- [QEMU] The app reads w/h/pitch 3000/2000/3040 from the active Bayer table, slot 0, UV offset `lvbm+0x108` = 6096x4144; the encode call gets pitch 3040, 2992x1680, Y start = slot + 160 lines (x offset 0); `MJP_0003` in `test_qemu_mjpeg` is 2992x1680 with the test picture in every frame. The LCD shows the picture and the HUD `SRC:3000x2000`.
- [code] `JpegCodecService::EncodeProcess` has no size check: width/height/pitch go into 16-bit register fields (`FUN_403958FC`, `FUN_403954E8`, `FUN_403958A4`). The QEMU codec is libjpeg, so the real codec at 2992 wide is [G] (stills use the same service at 6000 wide). 2000x1328 took 10 ms on the KP; about 20 ms expected for 5 MP [G].
- [code] `FUN_4054D118` in debug mode sets the YCC slot size `lvbm+0x118/0x11A/0x120/0x122` to 6096x4144 and nothing sets it back (6080x1334 comes from `LiveViewBufferManager::Initialize` 0x4054CD7C at boot): every later LV session would take 4 x 50.5 MB. [QEMU] IMAGE pool free in LV 601.9 MB stock, 465.3 MB in 3K. The app now writes 6080x1334 back when the preset is left and no LV session is up ([QEMU] the next LV entry has 16.2 MB slots again).
- [code] LV entry waits for the buffers: `FUN_4063B514` polls `LVS::fn_4067C7F4` every 100 ms and SetupLiveView retries `FUN_4054D118` every 100 ms, both without a limit. If the KP's pool cannot give 4 x 50.5 MB blocks, LV never starts (a hang, power off).

App changes (`mjpeg.c`, sensor-mode part and three main-loop calls):
- RAW in a 3K preset whose mode the sensor does not run (`FrontEndViewDriver+0x20` != 0x24) records nothing; the box says `Leave and re-enter live view` for as long as that holds.
- `MJPEG.LOG`: at arming `[MJPEG] eDebugLV=6 armed, LV session live=<0|1> gui=<mode>` (live = `lvbm+0x181`, LV buffers allocated); every `sensor` line ends with `dbg=<on>:<index>`; `[MJPEG] eDebugLV was reset (on=.. idx=..), written again` if the main loop ever finds the flag changed.

KP test (owner present; RAM only, no .text patch in this preset: two heap fields, plus four u16 put back afterwards):
1. Card with `MJPEG.KPHB` from `mjpeg-3k`, `MJPEG.INI`: `preset=3`. Lever at the viewfinder position, power on, start MJPEG Video in the launcher on the status screen, close the launcher and do not open it again before the clip ([QEMU] GREEN+INFO with GREEN down first moves the running app to preset 4).
2. Lever to LV, bright scene. Expected: LV starts (maybe a little later than usual), HUD `MJPEG [3] 3K 2x2 Bin 7.5p` and `SRC:3000x2000`, a slow LCD picture (7.5 or 15 frames/s). No half press (AF changes the drive mode and a half press ends the clip).
3. After 3 s press RAW, record 10 s, RAW again. Lever back, read `MJPEG.LOG`. Expected:
   - `[MJPEG] eDebugLV=6 armed, LV session live=0 gui=28` (or `gui=1`: 28 is the control panel that INFO of GREEN+INFO opens)
   - `[MJPEG] sensor mode=36 sync=25 hd=758 vd=6348 hs=1024 kind=0 zoom=256 vd/s*10=<about 75 or 150> dbg=1:6`
   - `[MJPEG] yw ... slots=` four addresses 0x0302F000 apart
   - `[MJPEG] SAVED ...MJP_NNNN.AVI 2992x1680 f=<75..150> ... pink=0`; look at frames of the clip (sharp, no seam, 3:2 scene cropped to 16:9).
4. Then GREEN twice on the status screen (preset 5), lever to LV: `sensor mode=6 ... dbg=0:0` and `slots=` 0x00F78800 apart (the slot size is back).
- What a failure means: `live=1` or the HUD hint: the flag came after LV entry, move the lever out and back. `mode=16`: the app is on preset 4 (the launcher was opened again). `mode=6 ... dbg=1:6` with `live=0`: the flag was there and SetupLiveView still chose 6, which the code does not allow (report it; the word patch `mov r4,#0x24` with the debug buffers would be the next try). `dbg=0:0` or `eDebugLV was reset`: something on the KP clears the flag. No LV picture and no HUD after 5 s: the buffer wait loop, power off.
- Risks: a hang at LV entry (above); the LCD picture may freeze or look wrong, since the debug mode turns ColorProcess's sub-image off and skips `FUN_40671AA8` [G]; the LV AE gets a 0.8 s exposure limit (6 VDs), so dim light lowers the frame rate (`lvae svr`); stopping the app inside 3K LV leaves the 50 MB slot size until power-off (less pool, nothing else). No NAND write, no flash, no .text patch.

### 4. Minimal RAM-only 100 Hz (prototype in `mjpeg.c`)

- **Redirect sync entry 0xA to 0xF**: `ssd = *(*(*(*(0x4054C470())+4)+0xA38)+0x10)+0x14)` (QEMU: 0x4306E6DC); `*(ssd+0x3C) = *(ssd+0x50)` (150 Hz: `*(ssd+0x50+4)` = entry 0x10). Checked before the write: entry 0xA is {758, .., 1586}, the source {540, .., 1334/888}. Restored on preset change and exit. A heap write, no .text, no I-cache. Mode stays 6, so readout, window, AE switches and mode-6 checks are stock; the SG gets exactly what stock mode 0x11 would program (except the `ssd+0x94` scale, 1024 in QEMU). [QEMU] diag `mode=6 sync=10 hd=540 vd=1334`; test_qemu_mjpeg green.
- 200 Hz needs mode 0x13 (other readout): still the 0x406795CC word patch, now followed by an I-cache eviction. [QEMU] `mode=19 sync=17 hd=540 vd=666`.
- Confidence: SG programmed to 100 Hz on the KP 75%; sensor and LV pipeline running steadily at 100 Hz 50% (unknown: ColorProcess/display at 100 VD/s, "Frame Drop by Process"); recording 100 distinct fps also needs the faster record loop (the loop tops out at ~39 fps today).
- `sensor_diag`: 2.5 s after each LV entry (vsync sampled at 1.5 s, no sleep in the main loop: an earlier 1 s sleep there swallowed key presses), one line in `MJPEG.LOG`: `[MJPEG] sensor mode=<FEVD+0x20> sync=<ssd+0x80> hd=<SG+0x64+1> vd=<SG+0x6A+1> hs=<ssd+0x94> kind=<lv+0x7DB> zoom=<lv+0x94B8> vd/s*10=<lv+0x7E8 over 1 s>`.

### Why still LV tops out at 50/s (2026-11-30, static analysis + web, not yet checked on the KP)

- [KP] With the redirect the SG runs 540x1334 (100 Hz) or 540x890 (150 Hz), but `lv+0x7E8` counts 50/s in both: every 2nd / 3rd VD. M mode 1/400 s, ISO 3200.
- [code] `lv+0x7E8` counts the **MPI input** VD interrupt (0x20040030/2C, REG_MPI_VHDINTFLG/ENB per `CImageInterruptDriver::Dump` `FUN_405f1c00`), not the SG (REG_SGVHDINT* at 0x20040074/78): frames really arrive from the sensor at 50/s.
- [code] Lead hypothesis (~70%): LV AE integrates over several VDs. LV sensor exposure never takes the M shutter directly; the LV AE program `FUN_409b3c94` (`FUN_409b378c` exposure, `FUN_409b315c` SVR = (t-1)/VD_us) writes LVA (`*(lv+0xAA4)`) +0x69B0 gain, +0x69B4 time us, +0x69B8 SVR, +0x69BC SHR, applied by `FUN_4069cf80` -> `FUN_4069b750` -> FEVD vfunc 5 `FUN_409d03c4` (FEVD+0x18 SVR, +0x1A SHR) -> `ImageSensorDriver::SetSVR/SetSHR`. `SetupAeConfig` 0x4069BA28 allows VD x 6 for mode 6. SVR >= 1 makes a Sony sensor drop XVS pulses [web: IMX322 datasheet, same SVR/SHR names]. 50/s fits an LV exposure of 13.3-16.7 ms (e.g. 2 x 1/120 s anti-flicker [G]). The factory high-speed CAF path (`FUN_4069cc5c`) sends SVR 0, SHR 2 and stretches VD via `ssd+0x94` instead.
- [code] Modes 6, 0x11, 0x12 share cycle field 9 / readout 4 and the same `ImageSensorDriver::SetupRegister` table: stock 0x11 sends no extra sensor registers (readout floor at a 540-clock line still possible, ~20%).
- [code, 70%] Correction: modes 0x10..0x16 are not dead: `LiveViewServiceAeAfAwb::GetSensorDriveMode` 0x406976D0 returns them from LVA+0x58C and `FUN_4069cc5c` writes FEVD+0x24 (contrast AF); only `SelectSensorDriveMode` never returns them.
- `sensor_diag` now adds `[MJPEG] lvae svr=<FEVD+0x18> shr=<FEVD+0x1A> lva=<+0x69B0,+0x69B4,+0x69B8,+0x69BC,+0x6810,+0x6814,+0x6818,+0x681C,+0x6848,+0x6968>` (QEMU: `svr=0 shr=4 lva=8544,9992,0,4,59994,50040,9999,5,9999,4992`).
- Next KP run (E1, logging only): stock and 100 Hz preset, each at ISO 3200 1/400 s and at ISO 100 in bright light 1/2000 s. Lead hypothesis: the 100 Hz run shows svr=1 and time ~13-17 ms; bright ISO 100 gives svr=0 and ~100/s. E2 (only if E1 points there, needs the owner): force a short LV exposure through the debug object `FUN_40725b30()` (D+4 on; LV_INTEG_TIME D+0x17 = 1, D+0x9C = 4000 us); D+4 enables the other debug flags too, log them first.

### Which LV buffer holds the frame (2026-11-30, static analysis; fix not yet checked on the KP)

- [KP] Many frames of every clip since the first test were uniform pink (NV12 all 0xFF: a buffer never written) or noise, alternating with good ones; `ffprobe`/`ffmpeg` decode such JPEGs without errors, so only looking at frames shows it.
- [code] 0x410037DC is the YCC index of `AllocRecipeBuffer` 0x4054DE64 (index block 0x410037D0): the last slot handed to a recipe, not a written or completed bank. `FUN_4054D118` (from SetupLiveView, every LV entry) allocates 4 YCC slots (w*h*2+0x40, lvbm+0x4C aligned, +0x5C raw, +0x108 = w*h C offset).
- [code, 85%] Still lever LV uses recipe type 0 (+0x440 = 1, `FUN_406748D0`); `SetupDevelopmentDestinationCh0` 0x409C7708 forces the start bank to 0 then, and `SetupResizeProcessConfig` 0x409C8030 (~0x409C8130) feeds the LCD resize from slot 0 (`FUN_409CD7B0(lvbm, 0)`). So in still LV the full-size frame is always in slot 0; the app's `(ridx + 2) & 3` hit slot 0 one time in four. Movie LV (+0x440 = 0) uses the recipe's own slot (recipe+0x58); the movie clips looked right with the old guess, so movie LV keeps it.
- Fix: still LV (`lv+0x7DB` = 0) reads slot 0; a new frame is a change of `lv+0x7E8` only. Slot 0 is rewritten every frame while the codec reads it [G: at most a tear, no pink]. Self-check: `pink=` in the SAVED line (5 Y words all 0xFF, lines invalidated first) and once per LV entry `[MJPEG] yw ctl=<0x20061204> bank=<0x20061210> a=<0x20061240..4C> slots=<lvbm+0x4C..58>` (expect the bank addresses = slots, start bank 0).

### KP result: real 100 fps, no pink frames (owner, 2026-11-30) `[KP]`

- Slot-0 fix: `MJP_0045` 1920x800 60.01 fps, `MJP_0046` 1280x720 **99.47 fps**, `MJP_0047` 50.07 fps, all `pink=0`; every sampled frame is a real picture and no decoded frame equals the previous one (framemd5); at 100 fps the light bulb's flicker changes frame to frame. Owner: "100 Hz is slow motion". `yw` line: Ch0 bank addresses = lvbm slots, start bank bits 4-5 = 0; bits 6-7 of 0x20061210 vary 0..3 per sample (meaning not settled).
- The LV AE decides the rate, as predicted: every 100 Hz LV entry logs either `svr=0` with `vd/s*10` ~1000 or `svr=1` with ~500 (150 Hz: `svr=2`, ~500); svr=1 at ISO 3200 1/400 s in the dim room, svr=0 in brighter light. M-mode shutter and ISO do not set the LV exposure.
- Movie LV (`kind=1`, mode 3) never showed pink frames with the old slot guess either.
- Next: cap the LV exposure to one frame at 100/150 Hz (E2 in "Why still LV tops out at 50/s", debug object, owner's word needed), then 150/200 Hz.

### Exposure cap (`lv_cap`, on by default since 2026-12-23) `[code]` `[QEMU]`

- The 2026-11-30 version wrote LVA+0x6810 (max exposure in us). That field is read only in a debug branch of `FUN_409ACD64`, so `lv_cap=1` did nothing useful; no KP clip was ever made with it.
- [code] The LV AE programs (`FUN_409ACD64`, `409B2578`, `409AD7C0`, `409AFCF8`, `409B1134`, `409B1750`) limit the exposure by the number of sensor frames in **LVA+0x6974** (AE struct +0x198). Its only writer is `SetupAeConfig` (0x4069BF70), at LV entry: 6 for drive mode 6 and 0x18..0x24 (still LV, 3K), 2 for 0x10/0x11, 4 for 0x12/0x13, 1 for the movie modes 1..5. In dim light the AE uses them, the sensor then delivers every 2nd..6th frame (KP 2026-11-30: 100 Hz -> 50/s with svr=1).
- The app writes 1, the movie modes' own value, once per LV session, only over a 2..8 and only for recording presets with `override_sensor=1`. App exit in LV restores the old value; an LV entry rewrites it anyway. The `lvae` line has the field last, then `lvcap=<0|1>` and ` max=1vd` while applied.
- Cost: in dim light the picture gets more gain (noise) and, at the gain limit, gets darker. `lv_cap=0` gives the long exposures back.
- Rejected: the debug object's LV_INTEG_TIME (`FUN_40725B30()`, flag 0x26 = D+0x17, D+0x9C us). `FUN_40728CC0` reads one byte per flag only while the master byte D+4 is set, but the app must not call the LV factory outside LV either: both showed up as a `rel_mpl` data abort (0x4046C11C) in QEMU. That abort turned out to be the LV stub feeding the buffers of ended LV sessions (fixed: recipes are dropped at LV stop), so the debug route is not proven bad, only unneeded.

### Rotating slots: movie LV and drive modes 0x10..0x17 (branch `mjpeg-slots`, 2026-11-30, static analysis)

- [code, 90%] YWBANK 0x20061210 bits 4-5 = Ch0 start bank (`FUN_4037DAA0`, recipe+0x14C), bits 6-7 = **Ch1** start bank (`FUN_4037DAC4`, recipe+0x1C0; the small YCC / VRAM ring): the 0..3 values seen in still LV were Ch1. YWCTL 0x204 bits 8-9 / 10-11 = Ch0 / Ch1 bank mode. `ColorProcessService::SetupWriteUnit` 0x409566A8; per frame `FUN_409575D4` writes only the banks.
- [code, 85%] `CreateRecipeSequence` sets +0x440 = 1 only for recipe types 0 (still LV) and 3 (magnified); type 2 = movie (lv+0x959C), 1/4 = remote LV (lv+0x7DB 2/3), **5 = drive modes 0x10..0x17** (`FUN_409D0760`) all rotate Ch0 over the 4 slots (bank = recipe+0x74). So the **200 Hz preset (mode 0x13) and 1080p50 True (preset 4, mode 0x10) on emu-level1 read slot 0 and will be right one frame in four** (pink/stale frames), and the movie-LV guess `(ridx + 2) & 3` races the LV task.
- [code, 70%] The frame-start step `FUN_40678424` busy-polls ColorProcess status 0x20060004 bits 0-3 until set, then programs the next recipe; idle (bits clear) is between frames, and then the bank already names the next frame's slot: last finished = `(bank - 1) & 3`. CP-done interrupt YINTF 0x20061084 bit 0x80 is cleared by the ISR at once (`FUN_406FB994`) and EventFlag lv+0x9848 bit 0x20 is never cleared: no usable edge.
- (Replaced 2026-12-23, "Steady timing" at the end.) Branch change: rotating sources wait (at most 12 ms, busy) for CP idle after the VD counter moves, then take `(bank - 1) & 3`; still/magnified LV keeps slot 0 (KP-proven). The SAVED line of such a clip adds `cpw=<avg>/<max ms waited>/to<timeouts>` (QEMU skips the CP poll, so only the KP tells; a separate blocking measurement after LV entry swallowed RAW presses, so it lives in the capture loop).
- Not handled: magnified LV resizes Ch0 when bayer table +0xE/+0x10 differ from +6/+8 (the app takes +6/+8); the debug "Output Bayer" (LiveViewState +0xD) sends Ch0 to PDSP SRAM.
- KP test (owner): (1) a movie-standby clip: `cpw=` small, `to0`, `pink=0`; (2) a movie-standby clip: no duplicate frames (framemd5), no tear line on a fast pan; (3) preset 8 (200 Hz): `pink=0` and distinct frames, compared with emu-level1's build (expect pink ~3/4 there).

### JPEG quality scale (branch `mjpeg-slots`, 2026-11-30, static analysis)

- [code] `EncodeProcess` 0x40508AC4 hands cfg+0x20 to `FUN_40508888`: q = u/10 (IJG quality), s = (q > 50 ? (100 - q)/50 : 50/q) x 1000, each Annex K entry (luma 0x40B3F867, chroma 0x40B3F8A7) = clamp((base x s + 500)/1000, 1, 255), into the codec at 0x24138100 / 0x24138140. 900 = Q90 (0.2 x Annex K), 950 = 0.1 x, 1000 = all 1; above 1000 the same as 1000 [85%]. cfg[6] >> 9 is only a hard size cap (overflow), no rate control.
- [code] The firmware never uses a fixed Q: `JpegCodecPipeService` aims at a byte target in 3 passes (Q 950 first), picking Q from a size model (1001 u16 at 0x41002E44, Q 950 = 10000; Q 900 = 6740, 1000 = 19030), Q clamped 1..1000. Still targets 0.57 / 0.25 / 0.125 B per pixel (`FUN_408E2690`); remote LV 70 / 30 / 10 KB.
- So the app's old 100..900 clamp held KP frames at about a third of the target (1280x720 35-65 KB for 110 KB). Branch change: clamp 100..1000, start 900, and when a frame leaves the target +-12.5 % the next Q is the model's Q for (current size x target / got, at most 4x), half way there. Host check: a scene giving 50 KB at Q 900 settles at Q 971 / 97 KB for a 110 KB target in 5 frames.
- HUD (branch): while recording a 100+ fps preset, the status line shows `AE N frames: more light` (not in a RAM burst) when the LV AE integrates over N frames (FEVD+0x18 SVR = N - 1), i.e. the clip runs at 1/N of the rate.
- KP test: preset 5/6 clips: frame sizes near target (MB/s ~ target x fps), `enc=` (bigger output may take longer), `drop=`/`wmax=` with ~2-3x the card rate, `fail=` overflow count, and a look at the picture against an emu-level1 clip.

### Still LV: torn frames and squeezed aspect (branch `mjpeg-slots`, 2026-12-01)

- [KP] `MJP_0048` (owner's "3K" try: preset 3 clamped to the 2000x800 still-LV source, `sensor mode=6`, so not 3K, and not 2K either: 800 real lines): a horizontal seam at ~48% height, the upper part one frame newer than the lower; and the picture looks stretched sideways.
- Tear [code + KP frame]: still LV has one Ch0 slot (0), rewritten every frame. The app encoded from the VD on, while ColorProcess was already writing; the faster codec overtook it at the seam. Fix: the CP-idle wait (status 0x20060004 bits 0-3) now also runs for slot 0, bounded at 40 ms with 1 ms sleeps (rotating slots keep the 12 ms spin); after idle the ~7 ms encode stays ahead of the next frame's write. `cpw=` in SAVED now also covers still LV. [QEMU] the status reads 0, so this is a KP-only check.
- Aspect [KP frame]: the still-LV source is the whole 3:2 sensor area at any size; 2000x800 has pixels 0.6 wide. The AVI header now has an OpenDML `vprp` chunk (strl 0xD4..0x11F, JUNK from 0x120) with the display aspect `(w*3*src_h) : (h*2*src_w)` (2000x800 -> 3:2, the 1920x800 crop -> 36:25); movie LV stays square (unknown). ffprobe of a header from the app's own code: SAR 3:5, DAR 3:2. Studio's clip player draws frames at that aspect (`parseAvi().aspect`). Old clips have no vprp: `ffmpeg -i MJP_0048.AVI -vf scale=iw:ih*5/3,setsar=1 out.mp4`.
- KP check: preset 5 or the 2000x800 source, pan quickly: no seam; `cpw=` avg/max under ~16 ms and `to0`; the clip plays at 3:2 in Studio and VLC.

### KP test (owner present, one LV entry per step, bright light, M mode 1/250 s or shorter)

1. Preset 5 (stock, no write): expect `mode=6 sync=10 hd=758 vd=1586 ... vd/s*10=~600`. Confirms the pointer chain and the counter.
2. Cold boot, `preset=6`, start the app on the status screen, enter still LV once: expect `hd=540 vd=1334 vd/s*10=~1000`. Watch the LCD (stutter or hang is acceptable); record 3 s.
3. Same with `preset=7` (150 Hz): `vd=888`, ~1502.
4. `preset=8` (200 Hz, word patch + eviction): `mode=19 sync=17 vd=666`, ~2003. `mode=6` here means the patch still was not fetched.
5. `preset=3` (3K): `mode=36 sync=25`; any other mode with `zoom` or `kind` not 256/0 names the path that overrode it.

## LV VSYNC event flag (2026-11-30, [code] + [QEMU] gdb; for the frame wait, app not changed)

- [code] `LiveViewService` (`lv`, `*(fac + 4)`) holds an `EventFlag` object at **`lv + 0x9848`** (C++ wrapper: +4 = the uITRON flag id, > 0 once created). `LiveViewService::Create` 0x4066F784 creates it with `EventFlag::Create_2(obj, 0)` 0x40740E74: `acre_flg` with attribute **0x2 = TA_WMUL** (literal at 0x40D9DDCC; also read at run time in QEMU), no TA_CLR, initial pattern 0. So several tasks may wait on it at once and nothing clears a bit on wake-up.
- [code] **Bit 0x4 = sensor VSYNC.** The VSYNC interrupt 0x80000001 (dispatch `LVS::fn_40671150`) runs `FUN_406710D0`: `lv+0xAB4`++, `lv+0x7E8`++ (the counter the app polls), then `set_flg(id, 0x4)` (`FUN_40741084`). Every VSYNC, unconditionally.
- [code] The LV task's frame loop (0x4067BE40..0x4067BFF0, entered from 0x4067BD80) starts each frame with `LVS::fn_406715A8(lv, 0)`: `Clear(4)`, `WaitOr_2(4, 1000 ms)` (timeout logs `[LVS] VSYNC ERROR`), `Clear(4)`; then the frame work (`FUN_4067AB78`, ..., `FUN_40671F1C`). So bit 4 is set from the VSYNC until the LV task wakes and clears it, then clear until the next VSYNC.
- [code] The only other reader of bit 4: `FUN_40671E48` (via `FUN_40671E14`, `ref_flg`) from `FUN_40671F1C` for 4-bank recipes (+0x441; not in drive mode 0x13): if bit 4 is **not** set it stops and re-kicks ColorProcess (`FUN_40957848`, poll 0x40671D60, `FUN_4037D558(.., 1)`). So **an app must never clear bit 4**: a clear between a VSYNC and that check would run the restart path.
- Other bits (not per-frame waits for an app): 0x20 ColorProcess done (`LVS::fn_40670FE0`, interrupt 0x8000002B bit 0x80; cleared only in `FUN_4066A0BC`), 0x8000000 PrePro write-DMA done on both channels (`LVS::fn_40671040`), 0x4000000 / 0x8 / `lv+0x804` bits: the LV task's own handshakes.
- How to wait (uITRON through the firmware's wrappers the app already calls for its codec flag): `EventFlag::WaitOr_2(lv + 0x9848, 4, &ptn, tmo_ms)` 0x40741154 = `twai_flg(id, 4, TWF_ORW, &ptn, tmo)`; returns true on E_OK, false on timeout (E_TMOUT is not asserted). Check `*(int *)(lv + 0x984C) > 0` first (the wrapper asserts it). Bit 4 may still be set from the VSYNC the app has already consumed (the app at priority 10 can run before the LV task clears it), so keep the counter as the truth:
  `last = cnt; while (*(u16 *)(lv + 0x7E8) == last) { if (!WaitOr_2(lv + 0x9848, 4, &p, 50)) break; /* no VSYNC in 50 ms: LV ended */ if (*(u16 *)(lv + 0x7E8) == last) sleep_ms(1); /* stale bit: let the LV task clear it */ }`
  It blocks until the VSYNC interrupt in the normal case (no 1 ms polling), wakes in the same scheduler pass as the LV task, and never writes the flag. Leaving LV: the flag stays (the service lives from boot), VSYNCs stop, the wait times out; the app's existing "LV gone" checks still apply.
- [QEMU] gdb on the shared build, 3 s of still LV (59.98 Hz): VSYNC ISR `FUN_406710D0` 175 hits, LV task wake after `fn_406715A8` (0x4067BE54) 175, `FUN_4067AB78` 175: one set and one wake per VSYNC. Movie standby (29.97 Hz) 88 / 86 / 86 (two VSYNCs merged into one wake while gdb breakpoints slowed the guest).

## Rotating Ch0 slots in QEMU (2026-11-30, [code] + [QEMU])

- Correction to the handoff note of 28b9db8: the per-frame YWBANK writer **does run** under the stub. `FUN_4067AB78` -> `FUN_40677F5C` -> `SetupImageDevelopmentProcessConfig(recipe, 1, ..)` -> `FUN_409575D4` (banks only, when recipe +0x441) -> `FUN_4037DAA0` (Ch0, bits 4-5) / `FUN_4037DAC4` (Ch1, bits 6-7): once per VSYNC in gdb. Still LV: 3 recipes in turn, all +0x440 = 1 / +0x441 = 1, Ch0 bank 0 every frame, Ch1 bank 1, 2, 3 (the KP's `yw` line showed the same: bits 4-5 = 0, bits 6-7 moving). Movie standby: 4 recipes (+0x440 = 0, +0x441 = 1, recipe+0x74 = 0..3), Ch0 bank 0, 1, 2, 3 in turn. The flat value seen before was most likely YWCTL (0x20061204 reads 0xF13 now: bit 0 on, Ch0/Ch1 bank mode 3) or a model that did not store the write; with plain storage YWBANK reads e.g. 0x51 / 0xA1.
- Model (`kp-stub-liveview.c`): 0x20061200..0x200612FF plain storage; at each VSYNC, Ch0 of a +0x441 recipe is written only into the bank YWBANK bits 4-5 name (the bank the LV task programmed after the previous VSYNC, i.e. the one this frame's ColorProcess run uses); the other three keep older frames. Then the LV task wakes and programs the next bank, so once it has run, the newest complete frame is `(bank - 1) & 3`, which is what branch `mjpeg-slots` reads. Still LV is unchanged (bank 0 only). Bank addresses 0x20061240..4C = the LV buffer manager's 4 slots.
- [QEMU] `test_qemu_liveview.py` `movie_banks`: movie standby with a 60 fps `testsrc2` source, guest stopped 3 times: the 4 slots (from 0x20061240..4C) hold 4 different frames each time and the YWBANK Ch0 bank moves; `EnableOutputCh2` no longer asserts. Before the model all 4 slots got every frame (identical).
- What the model does not cover: ColorProcess status 0x20060004 (busy bits 0-3) still reads 0, so the branch's CP-idle wait (`cpw=`) returns at once in QEMU and the race "app reads YWBANK before the LV task rewrote it" gives the previous frame (a duplicate, not pink). The frame lands at the VSYNC, not at CP done. Remote LV (types 1/4) and drive modes 0x10..0x17 use the same +0x441 path [code] but were not run here.

## Real 3K (`3000×2000` 2×2 binned, branch `mjpeg-3k-alt`, 2026-12-01) `[code]` `[QEMU]`

Merged into emu-level1 on 2026-12-01 with the presets renamed to a safe ladder for the KP: 3 = 15p (stock SG timing), 11 = 3:2 22p (stock line time, less V-blank), 12 = 24p (line time -6.6%); 30p only through `3k_mode=30`. The KP-checked parts of branch `mjpeg-3k` (refusal of a fake 3K, `armed live=`, `dbg=on:idx`) stay.

KP ladder (owner, 2026-12-01) `[KP]`: every tier runs on the sensor with a clean picture: 15p `vd/s*10=148` (`MJP_0053`, 14.99 fps), 3:2 22p `vd/s*10=226` (`MJP_0054`), 24p `vd/s*10=235..247` (`MJP_0056`/`0057`). With the 40 ms ColorProcess wait the app kept 22p/24p at 15-20 fps (`enc` 21-31 ms under the faster readout); with the 3K wait cut to 12 ms (`c8dcf6c`) 24p records at the full rate: `MJP_0058` 2992x1680 **24.00 fps**, 579 frames, enc 17 ms (max 21), 11.3 MB/s, `drop=0 pink=0`, `cpw=11/39/to574`; frames of a hand-held pan are sequential (no duplicates) and show no seam. One 22p LV entry logged `vd/s*10=640998` (a counter glitch, no clip). 22p after the wait change and 30p (`3k_mode=30`) are not tried yet.

Seam and timed start (KP, 2026-12-01) `[KP]`: the 12 ms start of `MJP_0058` left a seam floating at rows ~800-920 of 1680 (the codec overtook ColorProcess, which in 0x24 writes slot 0 line by line through the whole ~40 ms frame; found by a per-row jump scan of full-size frames, the owner saw it as a line moving up and down). Timed start at VD + 28 ms (`1b7d6ce`) removed it (owner: no seam) but recorded every other VD (11.3 fps) until the VD time was taken from a recent read (`f58f24c`, 12.6 fps) and then predicted from the last VD + dv periods clamped into (last unchanged read, now] (`2ab0f9d`): `MJP_0066`/`0067` **21.1-21.2 fps** at 23.7 VD/s, `k3=60/444/unk1/late14/lag5:85`, enc 20 ms avg, 59 max; owner: "a nice video". The missing ~11 % are frames whose encode spiked past one frame time (bus shared by codec, ISP and the 10 MB/s card writer); the AVI rate is the measured 21.09, so playback speed is right.

Full-width APS-C (1.0× crop, square pixels) 3K via factory sensor drive mode `0x24` (`eDebugLiveViewMode = 6`, `GetCycleFieldUniversal` = `0x13`, `ImageSensorDriver::SetupRegister(7)`, `Bayer 13` = `3000×2000` pitch `0x0BE0`, `SynchronousSignalDriver` sync entry `0x19`) — **100% pure RAM data writes, zero `.text` patches, zero L1 I-cache risk**.

### Firmware findings `[code]`

1. **Stock `sync[0x19]` is already 14.99 Hz in hardware, with a firmware `div = 2` bug in LV AE & SHR:**
   - `FUN_409f92c4` allocates `ssd->sync[0x19]` (`ssd + 0x78`) as `{ hd = 1516 (0x5EC), pulse = 100, div = 2, vd = 3174 (0xC66), half = 1586 (0x632), alt = 1032 (0x408) }` — the only sync entry in the entire firmware with `div = 2`.
   - `FUN_409f9b30` writes `SG_HD = hd / div - 1 = 757` (`758` clocks = `10.511 µs` per XHS, identical to stock mode 6), and `FUN_409f9d28` writes `SG_VD = vd * div - 1 = 6347` (`6348` XHS ticks = `66.726 ms` = **14.99 Hz**, not 7.49 Hz).
   - However, `FUN_409fa130` (`GetAnySycSignalVSyncTimeUs`) multiplies `alt / 49.09 MHz` (`21.022 µs`, already 2 XHS) by `vd * div` (`6348`), double-counting `div = 2` into `133,452 µs` (7.49 Hz). Simultaneously, `FUN_409f9fc0` returns `vd = 3174`, so `FUN_409d03c4` clamps `SHR <= 3172` (half the frame; `SetSHR` shifts right by 1 to `<= 1586` output lines).
   - Normalizing `sync[0x19]` to **`div = 1`** (`{ hd = XHS, 100, div = 1, vd = VD_XHS, half = VD_XHS/2, alt = round(XHS * 49090 / 72115) }`) programs the **bit-for-bit identical** `SG_HD` and `SG_VD` hardware registers while fixing both `GetAnySycSignalVSyncTimeUs` and `SetSHR` across the full exposure range (`4..VD_XHS-2` -> `2..VD_XHS/2-1` output lines).
2. **1122 lines of wasted vertical blanking + 47% SLVS-EC horizontal headroom:**
   - `Bayer 13` (`3000×2000`) has `2000` active lines + `20` V-blank + `12` OPB + `20` offset = `~2052` output rows (`4104` XHS ticks at 2 XHS/row). Stock `vd = 3174` (`6348` XHS) pads `1122` empty lines.
   - `ImageSensorDriver::SetupRegister(7)` differs from `SetupRegister(4)` (100/150 Hz LV) in only 2 of 87 registers (`0x017 = 0x0C`, `0x420 = 0x7E`), and 8-lane SLVS-EC is proven up to `3.76 px/clk` (`2032 / 540` in 100 Hz LV and `6088 / 1620` in mode `0x09`). `Bayer 13` (`3044` raw px/line) at `XHS = 758` (`1516` clk/row) uses only `2.01 px/clk`, at `XHS = 708` (`1416` clk/row) uses `2.15 px/clk`, and at stock high-speed `XHS = 540` (`1080` clk/row) uses `2.82 px/clk` (25% below the proven SLVS-EC ceiling).
3. **`LiveViewBufferManager` (`FUN_4054d118`) permanent 202 MB overwrite fixed:**
   - Entering LV with `eDebugLiveViewMode` on overwrites `lvbm + 0x118/0x11A/0x120/0x122` from `6080×1334` (`0x17C0 × 0x0536`, 65 MB YCC) to `6096×4144` (`0x17D0 × 0x1030`, 202 MB YCC), and `FUN_4054ce04` never restores them. The app now restores `0x17C0 / 0x0536` once LV buffers are freed (`lvbm + 0x181 == 0`) after leaving a 3K preset.
4. **Why `eDebugLiveViewMode = 6` is kept instead of patching `SelectSensorDriveMode`:**
   - Zero `.text` patch / I-cache risk; disables ColorProcess Ch1 sub-image (`SetupDevelopmentDestinationCh1` `bVar15 = 0`, avoiding downscale asserts and saving ISP bandwidth); selects `recipe + 0x38d = 1` in `SetupResizeProcessConfig` for >2000 px LCD resize; and picks DPC tables `0x10/0x11` in `FUN_4054d118`.
5. **LV AE `lv_cap=1` & JPEG buffer headroom:**
   - `SetupAeConfig` sets `iVar7 = 6` (up to 6 VDs) for mode `0x24`. The app caps it to 1 ("Exposure cap"), and the recording HUD warns on `SVR >= 1` in 3K presets.
   - `JPG_MAX_BYTES` raised `1 MiB -> 2 MiB` so detailed 5–6 MP 3K frames never overflow the codec DMA buffer; initial Q starts at `820` for >4 MP outputs.

### 3K timing tiers (`MJPEG.INI`: `3k_mode`, `3k_hd`, `3k_vd`)

| `3k_mode` | `SG_HD` (`XHS`) | `SG_VD` (XHS) | Output lines (+blank) | Exact HW & AE FPS | SLVS px/clk | Notes |
|---|---|---|---|---|---|---|
| `stock` | `758` | `6348` | `3174` (+1122) | `14.99` (AE `7.49`) | `2.01 / 3.76` | Untouched Ricoh `sync[0x19]` control |
| `15` | `758` | `6348` | `3174` (+1122) | **14.99 fps** | `2.01 / 3.76` | Preset 3; 100% stock SG timing, fixes AE/SHR `div=2` bug (KP: 15 fps measured) |
| `22` | `758` | `4240` | `2120` (+68) | **22.44 fps** | `2.01 / 3.76` | Preset 11 (`2992×2000`); 100% stock `XHS=758`, trims wasted V-blanking |
| `24` | `708` | `4248` | `2124` (+72) | **23.98 fps** | `2.15 / 3.76` | Preset 12 (`2992×1680`); not KP-tested |
| `30` | `540` | `4456` | `2228` (+176) | **29.97 fps** | `2.82 / 3.76` | `3k_mode=30` only (no preset); stock HS `XHS=540`, line time -29%: riskiest |

Optional `3k_hd=<450..1620>` and `3k_vd=<4060..9000>` allow bisecting the IMX271 `RO=7` hardware timing limits directly via `MJPEG.INI` without recompiling.

### QEMU verification `[QEMU]`

`tests/test_qemu_mjpeg.py` (all pass, zero firmware asserts/aborts, zero decode errors, zero flat frames):
- Preset 3 (`3K 16:9 24p`): `sensor mode=36 sync=25 hd=708 vd=4248 dbg=1,6`, `lvae svr=0 shr=3228 ... lva[8]=41706 lvcap=1 max=vd`, `2992×1680` valid AVI.
- Preset 4 (`1080p50 True`, right after Preset 3): `LiveViewBufferManager` slots restored to stock `6080×1334` (`9.26 MB`, not stuck at `25+ MB`).
- Preset 11 (`3K 3:2 OpenGate`): `2992×2000` full 3:2 sensor valid AVI.
- Preset 12 (`3K 16:9 30p`): `sensor mode=36 sync=25 hd=540 vd=4456 dbg=1,6`, `lvae` VD `~33.4 ms`, `lvcap=1 max=vd`, `2992×1680` valid AVI.

### KP hardware test ladder (owner present, RAM-only, start on status screen before LV)

Copy `mjpeg.kphb` from branch `mjpeg-3k-alt`, set `lv_cap=1` in `C:\KPHB\MJPEG.INI`, always select preset **before entering still LV**:
1. **Baseline (`preset=3`, `3k_mode=15`)**: verify `sensor mode=36 sync=25 hd=758 vd=6348 dbg=1,6 vd/s*10=~150`, `SRC:3000x2000` on HUD, clean LCD preview, proper exposure, `2992×1680` clip (`cpw=`, `enc=`, `pink=0`).
2. **Stock-XHS speedup (`preset=3`, `3k_mode=22`)**: verify `hd=758 vd=4240 vd/s*10=~224`, check bottom of frame for any line truncation and `cpw=` + `enc=` against the `44.6 ms` frame budget.
3. **24p Cinema (`preset=3`, `3k_mode=24`, default)**: verify `hd=708 vd=4248 vd/s*10=~240`, `cap=~24.0fps`, `drop=0`, no tear on a pan.
4. **3K 3:2 OpenGate (`preset=11`, `3k_mode=24`)**: verify `2992×2000` full-sensor 3:2 clip, `enc=` and `drop=0`.
5. **3K 30p (`preset=12`, `3k_mode=30`)**: test whether IMX271 `RO=7` accepts stock HS `XHS=540` (`vd=4456`, `vd/s*10=~300`); if `RO=7` rejects `540` or ColorProcess+JPEG exceeds `33.3 ms`, bisect `3k_hd` between `540` and `708` in `MJPEG.INI`.
6. **Exit check**: leave LV, cycle to Preset 5 (`1080p60`), enter LV and verify `LV slots` returned to stock 65 MB and normal still capture works.

## 3K 24p bottleneck analysis & fixes (branch `mjpeg-3k-perf`, 2026-12-01) `[code]` `[QEMU]`

Why `MJP_0066`/`0067` (480 KB target, 24p timed start at `VD + 28 ms`) averaged **21.1 fps** (`enc=20 ms avg / 59 max`, `k3=60/444/unk1/late14/lag5:85`) — and how to reach full **24.00 fps without shrinking JPEG quality**:

### Root causes & fixes

1. **Synchronous 15,360-iteration L1+PL310 cache sync in `hw_jpeg_wait()` (~7–10 ms/frame on critical path, lockless PL310 race) `[code]`:**
   - `cache_sync_range(dst, 480 KB)` ran `svc #13` for 15,360 MVA iterations on a **32 KB L1 cache** (1,024 lines) plus 15,360 lockless MMIO writes to `PL310+0x7F0` on a **256 KB PL310 L2** (8 ways) synchronously inside `hw_jpeg_wait()` — delaying VD detection past 8 ms on 186/490 frames (`f5b803d`) and adding ~8 ms to `enc` (`lag=5 ms avg`).
   - **Fix:** `cache_inv_dma()` uses the firmware's own thread-safe L2-first order (`0x40a284e0` architecture): for `>= 32 KB`, calls **`0x40982A88`** (per-way PL310 clean+inv all 8 ways with `svc #7` + HW spinlock `0x40342190` — 8 MMIO writes, ~0.25 ms) followed by **`svc #10`** (L1 clean+inv all 32 KB, 1,024 lines); for `< 32 KB`, **`0x40982AEC`** (thread-safe PL310 inv range) + **`svc #11`** (L1 inv range).
   - **Zero critical-path latency:** `hw_jpeg_wait()` now invalidates only **32 B** (1 cache line) for SOI verification (`0xFF 0xD8`); full `cache_inv_dma(g_jpg_buf[pend_k], pend_n)` runs **in parallel while the next frame encodes in HW JPEG** (logged as `ci=` in `SAVED`).

2. **Monolithic 8 MiB `file_write()` bursts causing 59 ms `enc` / 85 ms `lag` stalls `[code]`:**
   - `RING_BLKS = 4` (`32 MiB / 4 = 8 MiB` blocks) handed 8 MiB to `api->file_write()` in one call; firmware's cache dispatcher `0x40a284e0` switches from IRQ-disabled per-line PL310 clean (`0x40982B54`, `svc #7` across the entire loop) to 8-way PL310 clean (`0x40982A24`) at **`>= 0x100000` (1 MiB)** (`0x40a28514`).
   - **Fix:** `RING_BLKS` raised to **8** (`4 MiB` blocks, 7-block cushion); `writer_task()` slices writes into **`[1 MiB, 2 MiB)`** chunks (every full-block slice stays `>= 1 MiB` so it hits the fast 8-way clean path, with a 1 ms yield between slices so SD DMA never starves DDR across multiple frames).

3. **`sleep_ms(1)` VSYNC & JPEG polling jitter + per-frame overhead `[code]`:**
   - Replaced `sleep_ms(1)` frame polling with the firmware's **VSYNC `EventFlag` (`lv + 0x9848` bit 4, TA_WMUL, never cleared)** via `lv_wait_vsync()`, waking directly on the VSYNC ISR pass (0 ms polling lag).
   - Removed the 3K `while (!g_jcs_done) sleep_ms(1)` polling loop; `hw_jpeg_wait()` blocks directly on `g_eflg` (`WaitOr_2`).
   - Upgraded `mem_copy()` to 8-word (`32 B`) `ldmia/stmia` bursts (4-aligned) and 4-word unrolled shift-merge (2-aligned).
   - Sampled `y_unwritten()` (5× cache invalidates) on frames `0..7` and every 64th frame instead of every frame; throttled recording `hud_draw()` (213 KB `dcache_clean`) from 250 ms to 500 ms.

4. **4-slot rotating 3K (`3k_rot=1` in `MJPEG.INI`, eliminates the 28 ms single-slot wait completely) `[code]` `[QEMU]`:**
   - In still LV (`CreateRecipeSequence` `0x406748D0`), recipe type 0 sets `recipe+0x440 = 1` (single-slot direct line-by-line Ch0 into slot 0, forcing a 28 ms timed wait out of 41.7 ms).
   - Patching `0x4067495C` (`movne r5, #2` `0x13A05002` -> `mov r5, #2` `0xE3A05002`, with multi-VA `icache_evict` fix and clean restore on exit) switches 3K into the firmware's own **4-slot rotating recipe type 2** (`recipe+0x440 = 0`, `lv+0xF4C = 0`, Ch0 rotates over all 4 already-allocated 3K `lvbm` slots via `YWBANK`, LCD resize reads `recipe+0x58` with `recipe+0x38d = 1`, Ch1 disabled under `eDebugLV`).
   - `get_lv_frame_src()` verifies `*(uint8_t *)(lv + 0xF4C) == 0` as ground truth: when active (`rot=1`), `k3_d = 0` (codec starts immediately at VSYNC on completed slot `(YWBANK - 1) & 3` with a **3-frame / 125 ms tear-free window**); if not active (`f4c=1`), it falls back automatically to the optimized 1-slot `k3_d` path.
   - Default remains `3k_rot=0` (100% pure RAM, zero `.text` patches) so fixes #1–#3 can be validated on KP first, then `3k_rot=1` tested via `MJPEG.INI`.

### QEMU verification (`tests/test_qemu_mjpeg.py`) `[QEMU]`
- All 13 clips (`MJP_0001..0013`) + `test_kphb_build.py` pass with zero firmware asserts/aborts:
  - 1-slot 3K 15p/22p/24p (`3k_rot=0`), 400-frame ring wrap across 8 blocks (`blk=39, miss=0, drop=0`), RAM bursts, clean restores.
  - 4-slot rotating 3K 24p (`3k_rot=1`, `MJP_0013.AVI`): `0x4067495C -> 0xe3a05002`, `sensor mode=36 sync=25 hd=708 vd=4248 dbg=1:6 f4c=0`, `REC START ... rot 1`, 6 valid `2992×1680` frames (`pink=0, ci=0, cpw=0/0/to0`, no `k3=` timed wait), clean restore `0x4067495C -> 0x13a05002`.

### KP test steps (2-step comparison at full 480 KB quality)
1. **Default (`3k_rot=0`, zero `.text` patch, full 480 KB target)** — Preset 12 (`3K 16:9 24p`), `lv_cap=1`: check `MJPEG.LOG` for `enc=` drop (~20 ms -> ~11–13 ms), `ci=0`, `lag=0..1`, `cap=` ~23.9–24.0 fps, `miss=0`, no seam.
2. **4-slot rotating 3K (`3k_rot=1` in `MJPEG.INI`)** — Preset 12 (`3K 16:9 24p`, then Preset 11 `3K 3:2 22p` and `3k_mode=30`): verify `f4c=0`, `rot 1`, `pink=0`, `cpw=` small, no seam on a fast pan, and full sensor FPS at 480–560 KB/frame.

## Steady timing (branch `mjpeg-next`, 2026-12-23)

Causes of the 3K stalls and the slow-motion pacing errors, from the KP's `MJPEG.LOG` / `camera.log` of 2026-12-01 and the code. Fixes are QEMU-tested; QEMU has no codec time, no row-by-row ColorProcess and no busy-wait, so the frame rates below need the KP.

1. **The VSYNC counter restarts.** `[code]` `[KP log]` `FUN_4067B11C` (LV task, every frame) compares the counter lv+0x7E8 with the expected lv+0x7EA; when the task missed a VSYNC it logs `Frame Drop by Process` and sets them to 0 and 1. The app took the step back for 65535 lost frames and filled in its maximum of 24. `MJP_0069`: `dup=474` = 19 x 24 + 18, with about 20 such lines in `camera.log` during the clip. The empty chunks of `58cf75e` would have frozen the picture for a second per restart instead.
   Fix: after a step back the ms clock and the programmed frame period (SG HD x VD / 72.115 MHz) say how many frames passed. `rst=` counts the restarts. A clip now fills every lost sensor frame of any preset with one empty `00dc` chunk, also those a full ring dropped, so slow motion keeps an even pace.
2. **The LV task holds the CPU.** `[code]`, KP timing agrees, not proven: `LiveViewSvc` runs at priority 9 and waits for ColorProcess by polling (`FUN_40671D60`, no sleep, up to 1 s). At 3K 24p ColorProcess ends ~1.4 ms before the next VD; when the task is late it polls for a whole frame, and the recorder at priority 10 stood still: `enc` max 57..59 ms = 17 + 41.7, `lag` max 84..90 ms = two frames, and no such spikes at 15p (max 15 ms), where the codec never overlaps the VD.
   Fix: the capture loop runs at priority 8 and never spins. The LV task may still drop frames of its own (`rst=`), which costs the clip those frames only.
3. **Slow motion waited for an idle that hardly exists.** `[code]` ColorProcess is busy ~6.0 of 6.7 ms at 150 Hz, so polling its idle state every 1 ms missed it (as in 3K before the timed start). Fix: the timed start now covers every still-LV source whose row time is known (drive mode 6: 60/100/150 Hz, 1 XHS per row; 3K: 2 XHS): VD + time to write the last row read - half the codec time (at most 8 ms). Log line `timed start: VD + N us of M`; 3K 24p keeps its 28 ms. A start that comes after the next VD is skipped (`late`), at most two in a row.
4. **The 200 Hz / 1080p50 slot.** The 12 ms spin for the idle state took most of the CPU at 200 Hz. Fix: two slots before the YWBANK bank is a finished frame whether or not the LV task has set up the next one; the loop sleeps until that slot changes. `cpw=` avg/max ms and `to` = the slot did not change within a frame + 2 ms (a repeated picture).
5. **Exposure over one frame**: see "Exposure cap".

Also changed: a card write error (card full) keeps the chunks that reached the card, with a matching index and header, and says `CARD ERROR` (`WRITE ERROR` in the log); a clip without frames is deleted; RAW stops a clip even when every encode fails; no clip overwrites `MJP_9999.AVI`; `MJPEG.INI` may have 2047 bytes (it was ignored from 512 on).

`SAVED` line: `dup=` empty chunks, `rst=` LV frame drops, `miss=` sensor frames without an encode, `drop=` frames lost to a full ring, `k3=<exact>/<predicted>/unk/late/lag` the timed start (all still-LV presets now), `cpw=` as above.

If 3K 24p still shows `rst=` over ~5 per 10 s, try `3k_hd=680` with `3k_vd=4424`: the same 23.97 fps with ~3 ms instead of 1.4 ms between the end of ColorProcess and the next VD (a guess from the row timing, never run on the sensor).

KP steps: `docs/handoff.md`, "MJPEG `mjpeg-next`".

## Sound (branch `mjpeg-sound`, 2026-12-23) `[code]` `[QEMU]`, no KP run yet

A second AVI stream, PCM s16le 48 kHz stereo. No firmware patch: the app calls what the stock movie (`MovieService`) and the firmware's own WAV test recorder (`AudioDebug`, start 0x409484B8) call. `AudioDebug` runs without the movie sequence, so the path does not depend on the stock recorder.

### How the firmware records sound `[code]`

- `AudioService` = `*(FUN_408d63d8() + 4)`, task priority 15. `svc+0x3E` is the record state: 1 idle, 8 start asked, 9 recording, 10 stopping, 11/12 level meter, 13 meter stopping. `svc+0xC0` = `AudioDriver`, `svc+0xC8` = the listener (MovieService's, set once at boot by `MovieService::Initialize` 0x408E59D0), `svc+0xAE` = stereo.
- Queue of buffers: `FUN_406e4708` empties it, `FUN_406e4700(svc, desc)` appends. Descriptor: +0 address, +4 bytes, +0x10 tag, +0x14 samples. Only 0x2D00, 0xB400, 0xBBB0, 0x16800 and 0x17760 bytes pass the driver's assert (60, 240, 250, 480, 500 ms).
- Start: `FUN_406e4720` (only from state 1) -> message 4 -> `FUN_406e58ac` -> `AudioDriver::StartRecCodecCh` 0x4055F358 -> DMA `FUN_4055ecf0`, 0x1680 bytes (30 ms) at a time. `AudioDriver::OnInterrupt` 0x4055F034 (id 0x93) starts the next chunk itself; `drv+0x68` = the chunk being filled (0 = stopped), `drv+0x60` = the next buffer, `drv+0x5D` = 2 while recording.
- Buffer full: `FUN_406e5550` takes it off the queue, gives the driver the one after next and calls the listener's third vtable entry `(listener, 1, tag)` in the AudioService task; event 2 = stopped. If nobody gives the driver a next buffer in time the DMA stops and the service stays in state 9.
- Stop: `FUN_406e4750` -> state 10; state 1 when the buffer being filled is full (`FUN_406e5434`). The listener is called once for every buffer left in the queue.
- Level: `Err::fn_406e3c04(svc, FUN_40712d30(FUN_4070a264()))` = the movie menu's sound level, 0 = off.
- In movie standby the level meter owns the input: start `FUN_406e478c`, stop `FUN_406e47bc`. The stock movie waits for state 1 (`FUN_406e46f0`).

### What the app does

- One ring of 8 x 0xB400 bytes (1.92 s, 360 KB of the IMAGE pool, only during a clip). The listener only puts the full buffer back at the end of the queue, so the DMA goes round without the recording loop. 240 ms buffers and not the meter's 60 ms: AudioService (15) runs below the LV task (9), which can hold the CPU for a whole frame.
- With every stored frame the loop reads `drv+0x68`, never waits, and puts the sound up to that frame's time into one `01wb` chunk before the frame's `00dc` chunk (at most 149 ms per frame; the rest follows). The first frame has no sound before it; after the last one a tail of one frame's time is added. The size of the `01wb` chunk is kept per frame (`g_idx_aud`), so the pre-record loop throws a frame and its sound away together, and a kept clip starts at its first frame's own `00dc` chunk.
- Time: sample 0 = the ms at which the DMA started, then the smallest (now - sound recorded) of every 64 looks, because the ms and audio clocks drift apart in a loop that waits for hours. At 30 fps and slower a pre-recorded clip's sound starts exactly at its first frame; faster (frame shorter than a 30 ms chunk) up to 15 ms early at 60p (host test).
- Length: the picture's rate is measured with the ms clock, the sound runs on its own. When the two lengths end over half a frame apart, the AVI gets the rate that makes the picture as long as the sound (`play=`; `cap=` stays the measured rate). Over 1/32 apart it is not the clocks, and after a card error the end is cut anyway: then the measured rate stays. In QEMU the ms clock is 0.5 % off with `-icount` and up to 2 % without; the KP's difference is not known, `play=` against `cap=` in a long clip shows it.
- Trouble never reaches the picture: no input, no RAM, level 0 -> a clip without a sound track and `no sound: <why>` in the log; the DMA dead (no chunk for 200 ms) -> silence for the rest of the clip, the length stays right.
- After the clip: the stop is asked for right after the last sample; at event 2 (at most 240 ms later) the listener itself puts MovieService's listener back, so a stock movie started by a full press gets its own calls. The ring is freed after the file is closed, so the power switch does not wait for the sound. A dead DMA never ends the recording: then the app does it after 400 ms (`FUN_406e5434`). In movie live view the level meter is started again 2 s later with the shutter button up, so it never gets between a press and the stock movie.
- Card full: the clip ends at the last picture that reached the card, its sound at most one picture earlier. What the failed write left behind the index is now inside a `JUNK` chunk: ffmpeg read on there and played two torn pictures (also in clips without sound).
- **Slow motion has no sound** (presets 6..9 with `slowmo_out_fps` 24..30): it would have to be stretched 4 to 8 times. `slowmo_out_fps=0` plays at the capture rate, so it has sound.
- **Default `sound=1`**: a video without sound is the surprise, the cost is 192 KB/s next to 2.5..13 MB/s, and every failure gives today's silent clip. `sound=0` calls nothing of the above and writes the same file as before.
- `SAVED` line: `snd=<ms of sound>/<ms of it that is silence>`; missing = no sound track.

### Not known before a KP run

- `[G]` Left and right: the firmware writes the DMA words to its WAV file unchanged, so the app does too (playback swaps the halves of each word, recording does not). QEMU's tone is the same on both sides.
- `[G]` Lip sync: the frame's time is the start of its encode, which is up to one frame after the exposure; QEMU's microphone has no delay. Expect sound within a frame of the picture.
- `[G]` That reading the ring needs only the cache invalidation used for the JPEG buffer. The firmware's own code never invalidates there.
- The LV and AF noise the microphone picks up, and whether the first ms have a click.
