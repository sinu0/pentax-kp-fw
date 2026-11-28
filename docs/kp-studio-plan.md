# KP Studio (product name: Prism Studio) — Engineering Plan & Handoff for Implementation

**Status (2026-11-28):** Stages 0–2 are done and in use on the real KP (HW JPEG live view up to 56 fps, keys, dials, focus, shoot, gallery, tether); the tabs of Stages 3–6 exist in part. Tabs renamed on 2026-11-29: Studio → Capture, Gallery & Tether → Library, Automation → Automations, KP Body and Dev → Tools (KP Body and Developer inside it); the old names below are historic. What is open is in the two Studio sections of `docs/handoff.md`; the API is `docs/kp-studio-api.md`. The rest of this file is the original plan and the design reference (sections 1 and 5 describe the state of 2026-11-26).

---

## 1. Current Verified State (Do Not Redo What Already Works)

### Committed on `emu-level1` (ready for Stage 0 real-KP sync & capture check)
- `mods/assets/kphb/agent.c` & rebuilt `mods/assets/kphb/agent.kphb` (16,620 B) — includes the latest two-pass `fsls_scan(fs, 1u)` + `fsls_scan(fs, 0u)` fix so `KPHB_FS_LS` lists both subdirectories (`DCIM/`, `KPHB/APPS/`) and files. Verified on QEMU (`./kp test agent`), **not yet synced to the real KP** (battery died before sync).
- `mods/assets/kphb/usbconn.c`, `mods/assets/kphb/usbconn.kphb`, `mods/assets/kphb/build.py`.
- `tools/kp_usb.py`, `kp` — full PTP CLI + pure-stdlib PNG screenshot capture (`.venv` has no `PIL` or `numpy`).
- `tests/test_qemu_agent.py` — full QEMU test covering all 10 custom PTP opcodes (`0x9F00..0x9F09`), class 3 PTP at `0x41000adc`, zero-patch `shell` stdout capture, unsafe shell refusal, `FWDC*` delete refusal, dials, and `usbstop` + second `usbstart`.
- `docs/usb-live.md`, `docs/handoff.md`.
- **Early static UI prototype** already created in `studio/web/{index.html,style.css,app.js}` + `studio/preview.py` — treat as a starter scaffold to be visually aligned 1:1 to `docs/mockups/studio-main.jpg` and wired to the Rust backend in Stage 2.

### Already verified live on the real Pentax KP (fw 1.31, `board=0xf`)
- Plugging USB into the **running** KP (Setup menu still on MSC!) auto-enumerates **USB PTP `25fb:017f`** (`ExtComApp` order `0x19`, `+0x93=2`, `mwusb` class `3`, 8 MB PTP send buffer) while `GuiApp` keeps working normally.
- On Linux, `gvfsd-gphoto2` auto-mounts the camera; release it with:
  ```sh
  gio mount -u gphoto2://RICOH_IMAGING_COMPANY__LTD._PENTAX_KP_7354038/
  ```
- Verified over live PTP: `./kp usb info`, `ls`, `logs`, `fwlog`, `sync` (8 files with read-back), `put`/`get`/`rm`, `shell USB_status` (`---- [USBDet] 1`), `key menu` (`mode 1 <-> 74`), `screen` (pixel-accurate 720×480 PNGs in `ext/kp_live_*.png`), Live View AF (`hold sws`), manual focus drive (`shell camctl_drivefocus 200` / `-400`), and live aperture dial (`dial fd 2` / `dial rd 2`: `F2.8 -> F3.5`).

### Critical Hardware & Firmware Gotchas (Read Carefully!)
1. **ZERO `.text` patches at runtime on real silicon**: fw 1.31 has no `ICIALLU` SVC; do NOT patch already-executed instructions in RAM. Everything in `agent.c` uses RAM pointers/tables (`PtpInstanceHolder`, UART ring flag `0x41081f30+0x14`, stock `Log()` ring `*(0x41026540+8)`).
2. **`rlsdrv_rls` (`0x4044834c`) has NO `-h` help flag**: invoking it immediately executes `JigTestRelease(0, 0)` (triggers shutter release). Never probe shell commands with `-h` without checking their disassembly in `unpacked/decomp/` first!
3. **Never use `order = 0x17` or `0x18`**: those bring up MSC (`0x017e`) which risks SD filesystem corruption while the camera runs. Always use `EXTCOM_ORDER_PTP = 0x19` (`0x017f`).
4. **Hot-plug polling**: use lock-free `api->key_is_down(0x1Au)` (`sw_usb`), NOT `FW_USB_DETECT()` (which can contend on a mutex).
5. **Freestanding ARM (`-nostdlib`)**: avoid 64-bit or general modulo/division that emits `__aeabi_uidivmod` in `agent.c` (use helper loops or power-of-two masks).
6. **Git discipline**: commit with **explicit file lists**, never `git commit -a`, one logical feature per commit, never commit `ext/` or `camera-backup/`.

---

## 2. Non-Negotiable Zero-Flash / Anti-Brick Safety Contract

Every layer (`mods/assets/kphb/agent.c`, `tools/kp_usb.py`, and the new Rust backend `studio/server`) MUST enforce all of the following:
- **RAM-only**: zero writes to NAND, flash, EEPROM, or lens CPU. Pulling the battery must always restore 100% stock camera behavior.
- **PTP only while running**: never start MSC on a running camera.
- **Filesystem (owner decision 2026-11-26: full card access)**: write/delete anywhere on `C:\` (DCIM included; the camera's own FS service does the write, so there is one writer). Unconditionally refuse any path with a component starting `FWDC` (also with a trailing separator) and any write/delete outside `C:\`.
- **Settings**: `SettingDataService` has 0x2F8 one-byte settings and the firmware does no range check (`docs/usb-live.md`, "Settings"). Refuse ID >= 0x2F8 and value > 0xFF; read the old value first and journal it (same as `./kp usb setting set`). Settings persist across power cycles, so presets must be undoable.
- **Shell denylist** (both camera-side in `shell_cmd_safe()` and host-side): refuse commands starting with `MED_NF`, `MED_MW`, `MED_MRW`, `MED_MINIT`, `MED_DEL`, `MED_FW`, `MED_FP`, `MED_RM`, `MED_COPY`, `MED_UTEST`, `MED_DMTEST`, `SYS_WRITE`, `SYS_VENDOR`, `SYS_CC`, `SYS_CRASH`, or whose first token contains `FORMAT`, `FWUP`, `NAND`, `EEPROM`, `FLASH`.
- **`KPHB_POKE` bounds**: volatile DRAM (`0x40000000..0x7FFFFFFF`) only (plus opt-in LCD MMIO `0x200C0000..0x200CFFFF`). Never allow pokes to flash/PMU/GPIO/boot registers.

---

## 3. Owner-Approved Visual Design System (UI North Star)

Visual reference mockups are saved in the repo:
- **Primary style reference (APPROVED by owner)**: `docs/mockups/studio-main.jpg`
- **Feature layout references (align their styling to match `studio-main.jpg`)**:
  - `docs/mockups/studio-automation.jpg`
  - `docs/mockups/studio-gallery.jpg`

### Owner's explicit design direction
- **Base the entire application's visual style on `docs/mockups/studio-main.jpg`**.
- **Align all other tabs (`Library`, `Automations`, `Tools`) to look identical to `Capture`**:
  - Matte obsidian canvas `#0c0e12`, elevated slate cards `#14171f`, hairline borders `1px solid #262d3d`, quiet dark-room photography aesthetic (no bright gradients or rainbow buttons).
  - Strictly two functional accent colors:
    - **Amber (`#f59e0b`)**: active tool/selection/aperture/shutter/focus-compare divider.
    - **Pentax Green (`#22c55e`)**: live USB PTP status, `ZERO-FLASH · RAM-ONLY` badge, AF lock, focus rail cursor.
  - **One identical persistent top bar across all 5 tabs**:
    - Left: `KP STUDIO` mark, live USB pill (`USB PTP 25fb:017f · 38.4 FPS · 21 ms`), `ZERO-FLASH · RAM-ONLY` safety shield.
    - Center: 4 tabs — `Capture` | `Library` | `Automations` | `Tools` (KP Body and Developer inside it; before 2026-11-29: `Studio` | `Gallery & Tether` | `Automation` | `KP Body` | `Dev`).
    - Right: Battery %, SD free space, `OBS / v4l2` toggle, Fullscreen.

---
**Own status screen (done)**: with layer HUD and GUI mode 1 (StatusScreen) the camera OSD is replaced by a DOM overlay `#status-screen` (large mode, shutter, aperture, ISO, EV, battery, card free, GUI mode name; "—" when unknown; formatting in `statusScreen()` in `logic.js`). Menus and playback keep the camera OSD. Needs exposure data outside LV: the real server only polls it in LV, so values show "—" until that is extended. Screenshot: `ext/screenshots/studio-status-screen.png`.


## 4. Target Architecture: Fast Feed (25–45 FPS) + Rust + WebGL2

### Why Rust backend + Browser WebGL2 frontend
- **Rust (`studio/server`)**:
  - Uses **`nusb`** (pure Rust async Linux `usbfs` bulk USB, zero Python GIL / `pyusb` overhead).
  - Single USB worker loop with **strict command priority**: key/dial/focus/shutter RPCs preempt the frame-polling loop so UI input latency stays ~1–5 ms even while streaming video.
  - Built-in hot-plug / auto-reconnect for USB `25fb:017f` (and helpful detection if `gvfsd-gphoto2` holds the interface).
  - Serves `studio/web/` over HTTP (`axum`) + pushes raw binary frames over local **WebSocket** (`127.0.0.1` loopback easily exceeds 5 GB/s; 518 KB takes <0.2 ms, zero CPU JPEG/PNG re-encoding).
  - Supports `--demo` mode (serves real sample frames from `ext/kp_live_*.png` with simulated focus/dials) so UI work can be tested without the camera plugged in.
  - Clean core crate (`kp-core`) so Stage 6's `v4l2loopback` virtual webcam (or any future native UI) reuses 100% of the driver.
- **Browser WebGL2 (`studio/web/`)**:
  - Uploads `Y` (`R8`, 720×480) + `UV` (`RG8`, 360×240) + cached `OSD0`/`OSD1` (`RGBA8`) directly to GPU textures. The `LV ½` toggle (key 4) asks for the LV at half size (`Y` 360×240, `UV` 180×120), scaled to the OSD by the GPU.
  - Fragment shader computes BT.601 `NV12 -> RGB`, layer compositing (`LV+OSD` / `Clean LV` / `OSD only`), **Sobel Focus Peaking**, **animated Zebras**, **Atomos-style False Color IRE**, a CPU **luma Waveform** card (`W`, NV12 Y, only without LV JPG like the histogram), **Onion-Skin**, **Split A|B**, **Loupe 2×/4× + Pan**, and **Flip** in <0.5 ms on GPU.
  - Reuses existing interactive KP rear body (`emu/soc/kp_rear.jpg` + 17 hotspot coordinates from `emu/soc/viewer.py`) in the `Tools` tab (KP Body).

### Fast Frame Opcode Specification: `0x9F0A KPHB_FRAME` (Camera-side in `agent.c`)

Currently `./kp usb screen` issues 4 separate PTP transactions totaling ~3.3 MB/frame (`KPHB_INFO` + LV NV12 518 KB + OSD0 1.38 MB + OSD1 1.38 MB). Replace that for streaming with a single dir=2 (`C->H`) PTP opcode **`0x9F0A KPHB_FRAME`**:

- **Request parameters**:
  - `P1 = flags`:
    - `bit 0` (`0x01`): include `LV` main plane (raw NV12 `Y` + `UV`, packed tightly to `w * h` + `w * (h/2)` stripping stride padding `yhga - w` if `yhga != w`).
    - `bit 1` (`0x02`): include `OSD0` if active (`osd0_aren & 1`) AND `osd0_hash != P2`.
    - `bit 2` (`0x04`): include `OSD1` if valid AND `osd1_hash != P3`.
    - `bit 3` (`0x08`): RLE-compress OSD layers (transparent-pixel run-length encoding; shrinks ~90%-transparent LV OSD from 1.38 MB to ~40–100 KB!).
    - `bit 5` (`0x20`, 2026-11-26): LV at half size: every other row (read in bursts) and every other pixel of `Y`, every other `Cb/Cr` pair of `UV`. 720x480 -> 360x240, 129,600 B instead of 518,400 B (a quarter of the bytes, half of the reads). Needs `w % 8 == 0`, `h % 4 == 0` and word-aligned planes, else the LV goes whole. Agents before it ignore the bit and send the LV whole; `lv_wh` always gives the size sent. Point sampling, no averaging (averaging would read every row). The hardware JPEG is not an option in lever LV: see `docs/lv-jpeg.md`.
  - `P2 = client_osd0_hash` (0 forces full send)
  - `P3 = client_osd1_hash` (0 forces full send)
- **Response data layout** (written into `op->tbuf[2] + 12`, max ~8 MB):
  - **Header (`kphb_frame_hdr_t`, 48 bytes, little-endian `uint32_t[12]`)**:
    - `[0] magic` = `0x4D52464B` (`"KFRM"`)
    - `[1] flags_out` (bit0: has_lv, bit1: has_osd0, bit2: has_osd1, bit3: osd0_rle, bit4: osd1_rle, bit5: osd0_active, bit6: osd1_active, bit7: lv_half)
    - `[2] ticks_ms`
    - `[3] gui_mode`
    - `[4] lv_wh` (`(h << 16) | w`, of the LV as sent: 360x240 with `lv_half`)
    - `[5] lv_len` (bytes of tightly packed NV12: `w*h*3/2`, or 0 if LV inactive)
    - `[6] osd0_wh` (`(h << 16) | w`)
    - `[7] osd0_hash` (fast 32-bit word hash of OSD0 framebuffer)
    - `[8] osd0_len` (bytes sent; 0 if hash matched client's `P2`!)
    - `[9] osd1_wh` (`(h << 16) | w`)
    - `[10] osd1_hash` (fast 32-bit word hash of OSD1 framebuffer)
    - `[11] osd1_len` (bytes sent; 0 if hash matched client's `P3`!)
  - **Body**: `[LV NV12 bytes (lv_len)] [OSD0 bytes (osd0_len)] [OSD1 bytes (osd1_len)]`.
- **Simple, fast transparent-run OSD RLE format** (32-bit RGBA pixels):
  - Stream of `uint32_t` packets (fast aligned word reads/writes on Cortex-A9):
    - If `(tag & 0x80000000)`: transparent run (`alpha == 0`) of length `(tag & 0x7FFFFFFF)` pixels (emits 0 extra words).
    - Else: literal run of `N = tag` RGBA words followed immediately by `N` `uint32_t` pixel words.
  - Fallback: if RLE size >= raw size, send raw and clear the `osd*_rle` bit.
- **Expected throughput**: ~518 KB/frame in steady Live View (OSD cache HIT = 0 B) → **~25–45 FPS** over USB 2.0 HS (~20–30 MB/s).

---

## 5. Incremental Roadmap (Stages 0 -> 6)

### Stage 0 — Close Foundation & Base Commit (FIRST, right after battery charges)
1. Plug charged KP into PC while running; unmount gvfs if needed (`gio mount -u gphoto2://RICOH_IMAGING_COMPANY__LTD._PENTAX_KP_7354038/`).
2. Run `./kp usb sync` (deploys updated `agent.kphb` with two-pass `fsls_scan` subdir fix over PTP).
3. Power-cycle KP once so the new `AGENT.KPHB` loads, then verify:
   - `./kp usb ls 'C:\'` and `./kp usb ls 'C:\DCIM'` list subdirectories (`DCIM/`, `KPHB/`, `100PENTX/`).
   - Take a real photo over USB (in Live View with a high-contrast target, or MF, or via `./kp usb remote on` + `./kp usb condition` + `./kp usb shoot --tether`), confirm the new file appears in `C:\DCIM\...`, and download it with `./kp usb get`.
4. Commit the Stage 0 USB foundation cleanly with **explicit file lists** (never `git commit -a`; keep `ext/` and temporary mockups out unless intended).

### Stage 1 — Fast Frame Protocol (`0x9F0A KPHB_FRAME`) + Real FPS Benchmark
1. Implement `OP_KPHB_FRAME` (`0x9F0A`) in `mods/assets/kphb/agent.c` (bump `proto_ver` to `2`, register as 11th custom op in `PtpInstanceHolder`).
2. Add `KphbFrame` support to `tools/kp_usb.py` (including a `bench-feed` subcommand to measure FPS, ms/frame, MB/s, OSD cache hit rate).
3. Rebuild (`build.py`) and extend `tests/test_qemu_agent.py` to test `0x9F0A` (first frame sends OSD, second frame hits OSD hash cache = 0 B, RLE round-trip matches raw pixels byte-for-byte).
4. Deploy over PTP (`./kp usb sync`), power-cycle, and benchmark on the real KP:
   - `KPHB_FRAME` Clean LV (NV12 only)
   - `KPHB_FRAME` LV + OSD (with hash cache & RLE)
   - Compare against stock `GetLiveViewFrameData` (`0x9006` hardware JPEG in Vendor Mode).
5. Record measured numbers in `docs/usb-live.md` and commit.

### Stage 2 — Rust Backend (`studio/server`) + `Capture` (was `Studio`) View MVP (Styled 1:1 to `studio-main.jpg`)
1. Create Cargo project under `studio/server/` (Rust toolchain already installed at `/usr/bin/rustc` & `/usr/bin/cargo`):
   - `src/ptp.rs`: `nusb` USB PTP transport (`25fb:017f`), session open/close, all `0x9F00..0x9F0A` + stock/vendor opcodes, zero-flash safety guards (mirroring `agent.c` & `kp_usb.py`).
   - `src/worker.rs`: dedicated async/thread USB loop with hot-plug auto-reconnect and **high-priority command channel** preempting `KPHB_FRAME` polling.
   - `src/http.rs`: `axum` static server for `studio/web/`, `/body.jpg` (optional `emu/soc/kp_rear.jpg`), REST/WS JSON API for commands & state, and **binary WebSocket `/ws/feed`** streaming raw `KFRM` frames (NV12 + delta OSD) with backpressure (drop stale frames rather than queuing lag!).
   - `--demo` CLI flag for camera-less UI testing.
2. Upgrade `studio/web/` to match `docs/mockups/studio-main.jpg` 1:1 (clean Studio design system across all tabs) and add real **NV12 (`Y` R8 + `UV` RG8) + OSD0/OSD1 RGBA8** WebGL2 shader decoding + client-side OSD RLE decoder.
3. Add `./kp studio` shortcut in `./kp`.
4. Verify with `cargo test`, `--demo` mode, and live on the real KP (measure end-to-end glass-to-glass FPS and input latency).

**Run** (server done 2026-11-26, `studio/server`):
- `./kp studio --demo`: no camera; http://127.0.0.1:8732/ with frames from `ext/kp_live_{fnear,focused,ffar,status}.png` (gray gradients if missing), simulated focus, dials, AF and `live`/`menu` modes.
- `./kp studio`: the real KP on USB (`25fb:017f`, agent running). It reconnects on its own after unplug; if `gvfsd-gphoto2` holds the camera, `State.error` and every 503 carry the `gio mount -u gphoto2://...` line to run. `--port N` changes the port; it listens on 127.0.0.1 only.
- `cargo test --manifest-path studio/server/Cargo.toml`: container framing, guards, setting bounds and journal line, KFRM pack/parse, RLE, OSD splice, demo frames, and an HTTP smoke test against `--demo`.
- Frames: `KPHB_FRAME` when the agent reports `proto_ver >= 2`, else the same KFRM built from `KPHB_INFO` + `KPHB_PEEK` (raw OSD, ~3.3 MB per frame, slow). Every `/ws/feed` client gets an OSD body the first time it sees its hash, so dropping stale frames never loses an OSD.
- Safety, host side (`src/ptp.rs`): only 12 PTP ops (no FormatStore, SetDevicePropValue, Pentax vendor ops, POKE or FS_WRITE); agent lines without control characters, shell denylist, no raw `setting set`; settings ID < 0x2F8, value <= 0xFF, old value appended to `ext/settings-journal.tsv` before the change (`./kp usb setting undo` reads it); delete/mkdir paths pass the `C:\` + `FWDC*` guard. `ptp::Transport` carries the PTP container stream, so a QEMU hostlink socket (`--emu`) can replace USB later.

**Server v2** (2026-11-26, `studio/server`, API v2 of `docs/kp-studio-api.md`):
- `--emu SOCKET` (`UnixTransport` over the QEMU hostlink). `./kp studio --emu` also starts `./kp emu-link`; its log goes to `ext/studio-emu-link.log`.
- Shot after the v2 "Shooting" rule. Why, and what QEMU showed: `docs/kp-shots.md`, "Shutter over PTP".
- Jobs: stack, pull and interval with bulb (`src/jobs.rs`). Library (was Gallery), thumbs (embedded DNG/PEF JPEG), download, rate, tether, sync (`src/files.rs`). Key down/up, with held keys released on the last client disconnect, job end and SIGINT/SIGTERM.
- Exposure answers `null` fields: GetAllCondition answers 0x2017 in QEMU, so none of its fields could be checked against the screen.
- Timeouts: 5 s per transfer, 20 s for commands and reads. A camera stuck in a call gets 503 at once, and calls older than 25 s are dropped, never run late.
- `tests/test_studio_emu.py` (~20 s) runs the server against QEMU: state, feed, keys, ls, shoot, gallery, thumb, download, rate, a job, a hung camera, and QEMU killed and restarted.

### Stage 3 — Pro Live View Assists + Real Exposure & Focus Engine
1. Wire real camera telemetry into the `Capture` right inspector:
   - Decode live exposure fields (shutter, aperture, ISO, EV, mode, battery) from `GetAllCondition` (`0x900F`) and/or `SettingDataService` (`setting get`).
   - Wire Front/Rear/3rd E-Dials (`dial fd/rd/sd`), Mode/SFD dials, and hardware quick keys (`LV`, `MENU`, `INFO`, `GREEN`, `PLAY`, `OK`).
   - Wire Precision Focus: `AF` (`hold sws`), manual stepper (`shell camctl_drivefocus <steps>`), tracked relative position, `Set A`, `Set B`, and smooth `Pull A->B`.
2. Polish GPU tools in `Capture`: Focus Peaking (4 colors + threshold), animated Zebras (IRE threshold), False Color (with IRE legend), Loupe 2×/4× + click-pan, composition grids/aspect masks, Flip, real-time RGB/Luma Histogram + Luma Waveform (`W`) + Center Sharpness Curve.

3. Host aids added 2026-11-28 (host side only, demo-checked, not yet on the KP): vectorscope `V`, RGB parade `R`, focus map `M` + focus peak-hold sparkline, spot meter `U` (IRE / EV vs 18% grey / RGB, two spots = contrast), framing guides and aspect masks (`G` menu), look preview with `.cube` LUT `K`, motion / lightning trap `T` (disarmed at load, cooldown, shot limit), live-average ND preview `N`, astro focus HFR/FWHM `I` (`?demo&stars`), ETTR readout in the histogram card. Modules: `scopes.js`, `framing.js`, `trigger.js`, `astro.js`; maths in `logic.js`.

### Stage 4 — `Library` (was `Gallery & Tether`, Studio-styled)
1. Implement tethered capture detection in Rust:
   - Snapshot `C:\DCIM\` (or newest folder) before/after shutter release, detect newly created `JPG`/`DNG`/`PEF`, download in background via `KPHB_FS_READ` (`0x9F07`) into configurable local session folder without stalling Live View.
2. Wire bottom filmstrip in `Capture` + full `Library` tab (restyled strictly to `studio-main.jpg`):
   - Side-by-side **Split Compare A | B** with draggable amber divider and sharpness score.
   - 1:1 Loupe, EXIF + histogram readout, Pick/Reject/Star persistence (JSON sidecar in session dir), `Send as Onion-Skin` back to `Capture`, and `Open in Darktable / RawTherapee`.

### Stage 5 — `Automations` (was `Automation`) Suite (Studio-styled, Beyond Pentax Native)
Implement clean, cancellable job runner in Rust (`src/jobs.rs`) with live WebSocket progress updates and Studio-matched UI:
1. **Focus Stacking**: N frames × `camctl_drivefocus <step>` + settle delay + shoot + auto-download into dedicated subfolder (`stack_01/`), plus return-to-start option.
2. **Focus Pull A -> B**: smooth stepped `camctl_drivefocus` easing curve over configurable duration (for video).
3. **Intervalometer & Astro Bulb (>30s)**: interval, frame count, optional Bulb hold (`hold swr` for duration), estimated finish time & SD space.
4. **Extended HDR Bracketing**: 5/7/9 frames with configurable EV steps via dial/setting offsets.
5. **RAM Setting Presets**: snapshot & restore curated `SettingDataService` IDs (validated safe IDs only, RAM-only).

### Stage 6 — `Tools` tab (KP Body, Developer; was `KP Body` and `Dev / Logs`), and `OBS / v4l2loopback`
1. **`KP Body` (in `Tools`)**: connect the 17 rear-body hotspots (`emu/soc/kp_rear.jpg`) + embedded live WebGL2 LCD canvas to real `KPHB_CMD` hold/release/dial RPCs.
2. **`Developer` (in `Tools`, was `Dev`)**: live `KPHB_LOG` (`0x9F09`) stream, interactive debug shell with dual safety guard, `C:\`/`A:\`/`E:\` file browser, 1-click KPHB sync & `spawn` (`LVHIST`, `DOOM`, etc.).
3. **Virtual Webcam (`OBS / v4l2`)**: optional Rust output sink converting `NV12` (Clean LV) into Linux `v4l2loopback` (`/dev/videoN`, YUYV or NV12) so OBS / Zoom / Meet can use the Pentax KP directly over USB with no capture card.

---

## 6. Key Verified Firmware 1.31 References (Quick Cheat Sheet)

- `0x41000534`: `ExternalCommunicationApplicationFactory` (`+4` = `ExtComApp*`, `order = 0x19` = PTP)
- `0x4104cfdc`: `PtpOperationFactory` (`+4` = `PtpInstanceHolder*`, `+0x1c` = `txBuf` 8 MB)
- `0x4101fde0`: `GuiApplicationFactory` (`+4` = `GuiApp*`, `*(+0xac)` = `GuiModeManager*`, `0x406ed14c` = `GetActiveModeId`)
- `0x4105c808`: `SettingDataServiceFactory` (`+4` = `SettingDataService*`, sync `0x4072fe70`, get `0x40731f34`, set `0x407305ec`)
- `0x41000adc`: `mwusb` active USB class (`1` = MSC `017e`, `3` = PTP `017f`)
- `0x40a57538`: `FW_KEY_EMULATE(id, val)` (dials: `fd=0x2c`, `rd=0x2d`, `md=0x0e`, `sfd=0x2f`)
- `0x4073e4e4`: `Shell_ExecuteLine` (UART polled flag `0x41081f30+0x14`, ring `0x4107ff20`, `wpos` `+0x04`, buf `+0x10`)
- `0x41026540 + 8`: stock 33 KB `Log()` ring header (`0x413b0000`)
- LCD MMIO: `LCD_MAIN = 0x200C4000` (`+0x100 trg`, `+0x200 idt`, `+0x204 isize`, `+0x210 ysa`, `+0x220 csa`, `+0x240 yhga`), `LCD_OSD0 = 0x200C6000` (`+0x400 isize`, `+0x440 sa`, `+0x4C0 pitch`, `+0x540 aren`), `LCD_OSD1 = 0x200C7000` (`api->osd_get_fb`).
