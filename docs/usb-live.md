# USB full control on the running Pentax KP (2026-11-26)

Goal: full, fast control of the running camera over USB (files anywhere on `C:\`, live commands, keys, dials, debug shell, settings, RAM peek/poke, live LCD screenshots, firmware logs, and stock Pentax Vendor Mode) while the camera keeps working normally (live view, shots, menus). Everything is RAM-only (zero-flash), undone on power-off.

## Root cause of the earlier MSC-instead-of-PTP bug (solved)

Earlier trials in `agent.c` passed order `0x17` or `0x18` to `ExtComApp` (`FUN_40559e68`) assuming `0x19` (`BuildSubOrderPrinter`) was only PictBridge and `0x17` was PTP. Disassembling `FUN_40559e68`, `BuildSubOrderExternal` (`0x404e116c`), `FUN_404e1138`, `ExternalOperationService` (`0x409df07c`), `UsbDeviceService` (`0x40a25438` / `0x40a254ac`), and `UsbDeviceDriver` (`0x40a5cad4` / `0x409e40a8`) showed the actual mapping:

- Setup menu setting `0x2c3`: `0` = MSC (`FUN_404e1138` false -> `BuildSubOrderUsb` -> order `0x17` HS MSC or `0x18` FS MSC), `1` = PTP (`FUN_404e1138` true -> `BuildSubOrderPrinter` -> **order `0x19`**).
- In `FUN_40559e68`:
  - `*(extcom + 0x93)` starts as `1` (MSC) and is ONLY switched to **`2` (PTP)** (and creates the 16 MB `PtpExtendBuffer` in Pool 0 via `PtpExtendBufferCreate`) when **`*(extcom + 0x0c) == 0x19`**.
  - `ExternalOperationService->vt[8](+0x93)` selects class `1` (MSC) or `2` (PTP) and calls back `0x4055a148(extcom, class)`, overwriting `+0x92`.
  - `UsbDeviceService->vt[0x20](+0x92, speed)` stores `UsbDeviceService+0x44 = class` and configures `UsbOrganizer` (`(2, 2)` for HS PTP).
  - `UsbDeviceService->vt[0x18](speed)` raises flag `0x40000000`, calling `UsbDeviceDriver->vt[6](+0x44)` (`0x40a5cad4`: `strb r1, [r0, #0x30]`), then `FUN_409e40a8`, which passes `1` (MSC) if `byte +0x30 == 1` else **`3` (PTP, PID `0x017f`)** to `FUN_40a126ec`, setting `*(0x41000aac + 0x30) = 3` (`0x41000adc`) before `mwusb_initialize` loads the USB descriptors (`FUN_40a12c08`).
  - Calling `0x4055a148(extcom, 2)` *after* start only switched `ExternalOperationService`, leaving `UsbDeviceService`/`UsbDeviceDriver`/`mwusb` stuck on MSC (`0x017e`) because `FUN_40a126ec` ignores updates once `*0x41000a50 != -1`.
- **Result**: starting `ExtComApp` with **`order = 0x19`** brings up **PTP (`0x017f`, `mwusb` class `3`, `92=2`, `93=2`, 8 MB send buffer)** cleanly on the first try — even when the Setup menu is left on MSC! The Setup menu can stay on MSC for safe cold-boot MSC recovery/initial deploy while live camera USB is ALWAYS PTP and NEVER MSC.

## Implemented architecture (`mods/assets/kphb/agent.c` + `tools/kp_usb.py`)

### 1. Live USB PTP lifecycle & hot-plug auto-connect
- `AGENT.KPHB` runs `ExtComApp` (`0x40559fb4`) on its own task with `order = 0x19` while `GuiApp` keeps running.
- Clean teardown via `FUN_40559ba4` (stop request) + `FUN_40559dac(extcom, 0)` (stops services and frees the 16 MB `PtpExtendBuffer`), deleting the dormant task so reconnects/restarts reuse the slot cleanly.
- **Hot-plug monitor** polls `USB_Detect` (`0x409c2b4c`, CC switch `sw_usb` 0x1a): plugging the cable into the running camera auto-starts PTP after ~300 ms; unplugging cleanly stops PTP after ~1 s (can be toggled with `usbauto 0|1`, or manually started via Apps -> `USB connect`).

### 2. Custom KPHB PTP opcodes registered directly in RAM (`0x9F00..0x9F0A`)
Instead of being limited to stock PTP's `DCIM/`-only filter and slow `AGENT.IN`/`AGENT.OUT` SD polling, `AGENT.KPHB` registers 11 custom PTP operations into the stock `PtpInstanceHolder` (`*(0x4104cfdc + 4)`) via `FUN_40a07ee0` (stock uses 47 of 100 slots). They coexist with all stock PTP and Pentax Vendor Mode (`0x9001..0x9019`) operations:

| Opcode | Name | Dir | Description |
|---|---|---|---|
| `0x9F00` | `KPHB_INFO` | C→H | Binary status (magic `"KPHB"`, uptime, GUI mode ID, USB state, log seq, LCD OSD1/OSD0/LV layer regs, board ver, send buffer size) |
| `0x9F01` | `KPHB_PEEK` | C→H | Read RAM / SoC MMIO (P1=addr, P2=len; single-shot up to 8 MB) |
| `0x9F02` | `KPHB_POKE` | H→C | Write RAM via MMU L1 RW window `0xB0000000` + L1 D-cache (`svc #13`) + PL310 L2 clean+inv |
| `0x9F03` | `KPHB_CMD` | H→C | Execute agent commands (`press`/`hold`/`release`, `dial fd|rd|md|sfd`, `setting get|set`, `shell <cmd>`, `run`/`spawn`, `pause`, `usbstart`/`usbstop`) on agent's 32 KB stack |
| `0x9F04` | `KPHB_CMD_RES` | C→H | Read command output (including captured `printf()` stdout of `shell <cmd>`) |
| `0x9F05` | `KPHB_FS_LS` | C→H | List ANY directory (`C:\`, `C:\KPHB`, `A:\`, `E:\`) via `FileSystemService` `FindFirst`/`FindNext` (`0x40703598`/`0x40703640`/`0x407036b8`) |
| `0x9F06` | `KPHB_FS_PATH` | H→C | Set active path (`P1=0`), delete (`1`), mkdir (`2`), stat (`3`); refuses `FWDC*` and non-`C:\` writes |
| `0x9F07` | `KPHB_FS_READ` | C→H | Read file chunk (`P1=offset`, `P2=len`; returns `total_size` in resp P1) |
| `0x9F08` | `KPHB_FS_WRITE` | H→C | Create/append file chunks on `C:\` (refuses `FWDC*`) |
| `0x9F09` | `KPHB_LOG` | C→H | Stream live firmware `Log()` entries parsed from the stock 33 KB log ring `*(0x41026540 + 8)` (`0x413b0000`) — zero code patches |
| `0x9F0A` | `KPHB_FRAME` | C→H | One live frame: LV NV12 + OSD0 + OSD1 with OSD hash cache and RLE (format below; proto v2) |

### KPHB_FRAME (`0x9F0A`, agent proto v2)
- Request: `P1` flags (`1` LV, `2` OSD0, `4` OSD1, `8` RLE for OSD, `0x20` LV at half size, `0x40` LV hardware JPEG), `P2`/`P3` the OSD0/OSD1 hashes from the client's last frame (`0` forces a send).
- Data: 48-byte header `uint32_t[12]` LE: `magic "KFRM" (0x4D52464B)`, `flags_out` (`1` LV, `2`/`4` OSD0/OSD1 sent, `8`/`16` OSD0/OSD1 RLE, `32`/`64` OSD0/OSD1 active, `0x80` LV at half size, `0x100` LV body is hardware-encoded baseline JPEG), `ticks_ms`, `gui_mode`, `lv_wh` (`h<<16|w`), `lv_len`, then `wh`, `hash`, `len` for OSD0 and for OSD1. Body: LV (packed NV12 `w*h` Y + `w*(h/2)` UV, or baseline JPEG bytes when `flags_out & 0x100`), OSD0, OSD1. A layer whose hash equals the client's has `len 0`.
- Hardware JPEG LV (`P1` `0x40`, `flags_out` `0x100`, 2026-11-26): encodes the live `LCD_MAIN` NV12 plane (`M_YSA0`/`M_CSA0`, `720×480`) directly on the M-7M hardware JPEG codec via the stock `JpegCodecPipeService` singleton (`GetBackendPipeline()` `0x403F1800` `+0x18`, Mailbox send `0x4072FDCC`, message opcode `0x00C00001` — the exact same single-frame encode path used by stock `FUN_409b7144`), into a 64-byte-aligned 128 KB Pool-0 buffer (`target=30 KB`, `max=120 KB`, `sampling=4:2:0`, `eCacheFlush=2` matching stock Remote LV `FUN_409c8b98` to skip `svc #10`, range-only PL310 `0x770` + L1 `svc #13` invalidation, and `EventFlag` instant wakeup). Works in **normal lever Live View (GUI Mode 3)** with zero firmware `.text` patches: camera LCD stays ON (`trg=3`), `MENU`/physical keys keep working, and it shares `JpegPipeSrv`'s REALOS Mailbox cleanly with still captures. OSD changes now use single-pass hash+RLE (halving uncached OSD reads) and are capped at ~5 Hz (200 ms) during compressed/half LV so live metering/level updates while panning don't stall the feed. `studio/server` decodes `flags_out 0x100` directly to `720×480` NV12 via `zune-jpeg` (`ColorSpace::YCbCr`) and reports real USB wire bandwidth (`State.usb_mbps`, `State.lv_usb_kb`). Controls: Studio `LV JPG` button (key `5`), `./kp usb screen --jpeg`, `./kp usb bench-feed --jpeg`, `./kp usb cmd jpegbench`. **[QEMU]** (`tests/test_qemu_lvjpeg_hw.py`): `28,560 B` vs `518,400 B` raw (`18.2×` smaller), `720×480`, RGB MAE `1.54`, `jpegbench` `6–7 ms`, `MENU` + still capture (`C:\DCIM\100_0101\IMGP0001.JPG`) coexistence verified with zero aborts. **[Real KP]** owner observed >40 FPS in static-OSD Mode 12 (confirming HW JPEG codec speed); the OSD double-read + cache-flush + panning HUD throttle fixes address the Mode 3 panning drop.
- Hash (changed 2026-11-26, same wire format): FNV-1a over 8 phase hashes, never 0; phase k is FNV-1a over the 32-bit pixel words of rows k, k+8, k+16, ... Each frame the agent re-reads one phase (1/8 of the layer). It reads the whole layer only when that phase differs, when the layer's address, size or pitch changed, or when the layer was inactive. A change 8 or more rows tall shows in every phase, so it is seen on the next frame; a shorter one (a 1-pixel line) within 8 frames. Clients only compare hashes for equality, so nothing else changes for them. OSD0 counts as active only while `AREN` bit 0 is set.
- Reads: the LCD layers and the LV planes are read in 32-byte `ldm`/`stm` bursts (8 words), not word by word, and the LV planes are copied as one block when the stride equals the width. OSD rows go through a 4 KB cached row buffer for hashing and RLE.
- Half size LV (`P1` `0x20`, 2026-11-26): the agent reads every other row of Y and of UV in bursts and keeps every other Y pixel and every other Cb/Cr pair, so `lv_wh` is 360x240 and the body 129,600 B (518,400 B whole): half the reads, a quarter of the bytes. Point sampling, no averaging. It needs `w % 8 == 0`, `h % 4 == 0` and word-aligned planes, else the LV goes whole without `0x80`. Agents before it ignore the bit. `./kp usb screen --half`, `./kp usb bench-feed --half`, Studio's `LV ½` (key 4). **[QEMU]** the half frame equals the whole frame subsampled (`tests/test_qemu_lvjpeg.py`); QEMU rates do not show the KP's (TCG has no uncached memory). Real KP: not measured yet.
- RLE: `uint32_t` tags; bit 31 set = that many transparent pixels (decode as `0`), else that many literal pixel words follow. Transparent = `0x00000000` or `0x01000000` (the firmware clears OSD layers to `0x01000000`, alpha 1), so RLE only turns alpha 1 into 0 there. If RLE is not smaller, the layer goes raw and its RLE bit is clear.
- **Panning drop (KP, 2026-11-26):** LV JPEG held ~57 FPS still but ~35 FPS while the camera moved, with 80-150 ms stalls ~6 times a second. The agent's own work stayed 1-3 ms (`[F]` lines: VSYNC wait + encode); the host saw the delay before the first data byte. Raising the op task `ExtOprationSvc` (tid 119, 18) to 15 or 8 changed nothing; the bulk-IN send runs in `ExtTransferSvc` (tid 117, priority 22, below GUI 16 and the LV tasks), which those tasks starve while the scene changes. With it at 15: 60.0 FPS while panning, no frame over 40 ms. The agent finds it by name in the REALOS TCB table (`find_task`: TCB 0x44 B, +0x40 Task object, +0x18 name) and boosts both on the first KPHB_FRAME. `pri [N [TID]]` (agent command) shows or changes a task's priority live; `KP_FRAME_TIMING=1 kp-studio` prints USB vs decode time of slow frames.
- **Real KP (proto v2 agent, before the change):** status screen 19 FPS (~50 ms/frame; hashing 2 x 1.38 MB of OSD each frame is most of it); live view 15 FPS with LV only (67 ms/frame, ~506 KB), 7.5 FPS with LV + OSD. USB was not the limit (4-8 MB/s). The KP is ~5-10x slower per byte than QEMU. That fits reads at one bus access per word (~70 ns): 691 K words is ~50 ms, and LV's 130 K words plus the stores are ~45 ms. The layers are written by the GUI and read by the display DMA, so they are probably not cached (inference).
- **After the change (estimate for the KP, to check):** an unchanged status screen reads 2 x 1/8 layer = 86 K words in ~11 K bursts (~2 ms instead of ~50 ms), so a frame costs mostly the PTP round trip. LV is ~16 K bursts in and out instead of 130 K words (~5 ms instead of ~45 ms), then ~506 KB over USB (~20 ms at 25 MB/s): 30-40 FPS with LV only is possible. `./kp usb do framebench` measures the reads on the camera: 8 reads of OSD1 and of the LV Y plane, word by word (the old loop) vs bursts, in ms. QEMU numbers do not show the KP's cost (TCG has no uncached memory). `bench-feed` over the emulator link, before -> after: status screen with the hash cache 314 -> 447 FPS (3.19 -> 2.24 ms/frame), raw OSD every frame 198 -> 294 FPS, LV only 452 -> 454 FPS (the link's floor, ~2.2 ms), LV + OSD with the cache 302 -> 433 FPS. QEMU `framebench` (status screen): OSD1 17 ms by words, 8 ms by bursts.
- **After a shot on the KP** the status screen began to resend ~500 KB of OSD every frame (9.6 MB/s at 19 FPS; ~1 KB/s before). QEMU does not show it: after a shot by QEMU's keys both hashes stay the same frame after frame, OSD0 goes inactive and OSD1 keeps its address. So some layer changes by itself on the KP: a blinking or animated element, or the GUI drawing all the time. The phase hash makes the unchanged case cheap but still sends real changes. To find the cause on the KP: `./kp usb do osdstat` prints each layer's address, size and pitch and the 16-row bands (0 = top) that changed over 100 ms, and the new address if the layer flipped buffers meanwhile.
- QEMU (Menu screen, LV on): raw frame 3.3 MB (LV 518,400 B + 2 x 1,382,400 B OSD); with RLE OSD0 4 B and OSD1 433,256 B; with the hashes 48 B + LV. `./kp usb screen` uses it on proto v2 agents; `./kp usb bench-feed [--seconds N] [--flags F]` prints FPS, ms/frame, MB/s and the OSD cache hit rate.

### 3. Zero-patch debug shell stdout capture & live firmware logs
- `shell <cmd>` temporarily flips `*(uint8_t *)(0x41081f30 + 0x14)` from polled UART mode (`1`) to ring mode (`0`), executes `Shell_ExecuteLine` (`0x4073e4e4`), reads all written bytes from `0x4107ff20 + 0x10` (`wpos` at `+0x04`), and restores UART state — zero firmware `.text` patches and zero I-cache risk.
- `KPHB_LOG` continuously mirrors the firmware's built-in `Log()` ring buffer at `*(0x41026540 + 8)` into a 32 KB ASCII ring.

## Emulator link (QEMU)

QEMU has no USB device controller, so the PTP tools reach the agent in QEMU through a mailbox device instead, with the same container bytes as USB bulk.

- Start: `./kp emu-link [./kp view options]` boots QEMU in the browser viewer with the launcher card (`ext/kp-app/emu-link/sd`, plus `C:\KPHB\HOSTLINK.ON`) and prints the socket. Then any command works with `--emu` before it: `./kp usb --emu ext/kp-app/emu-link/hostlink.sock info` (or `ls`, `screen`, `bench-feed`, `key menu`, ...).
- QEMU side (`qemu/hw/misc/kp-hostlink.c`, mapped by `qemu/hw/arm/kp.c`): `-chardev socket,id=hostlink,path=SOCK,server=on,wait=off`. The host sends PTP containers (the first u32 is the total length) and gets back what USB bulk-in would carry. 32-bit registers at `0x3BFF0000` (in the `0x3A000000` device section the firmware maps; the SoC has nothing there): `+0` magic `0x4C48504B` "KPHL", `+4` status (bit 0 a whole host message is pending, bit 1 a host is connected), `+8` pending message length, `+0xC` guest address, `+0x10` length, `+0x14` offset, `+0x18` command (`1` copy LEN bytes of the pending message from OFF to the address, `2` drop it, `3` send LEN bytes from the address). One command moves a whole 2-3 MB frame (`address_space_read`/`write`).
- QEMU marker: the kp machine puts the 16 bytes `"KPHB QEMU LINK1\0"` at `0x48FFFFF0` (the top of the KPHB app slots, above the loader at `0x48F00000`; the firmware never touches `0x44CC0000..0x5F400000`).
- Agent (`hostlink_enabled()` in `agent.c`, once at start): compares the marker in RAM, then checks `C:\KPHB\HOSTLINK.ON`, and only then reads the device magic. **On the real KP the marker never matches, so the 16-byte RAM read is all that runs**: no file check, no MMIO access, no task. When on: a link task (16 KB stack, priority 16) polls the status every 1 ms, and the agent loop starts the PTP session once the GUI reaches mode 1, as `usbstart` does (order `0x19`, 8 MB send buffer).
- Dispatch: every op goes through the stock `PtpInstanceHolder` as on USB: data ops step by step as `ptptest` does (check, length, send, or the receive chunks of the op's buffer size), no-data ops (stock and Pentax vendor) through their own Execute with the session check passing. OpenSession/CloseSession are answered by the agent (no USB session behind them). All agent guards (FWDC*, shell denylist, peek/poke ranges, settings) apply unchanged.
- QEMU numbers (`tests/test_qemu_hostlink.py`, live view on): KPHB_FRAME with RLE + hash cache ~330 FPS (518 KB/frame, LV only), with raw OSD every frame ~220 FPS (1.9 MB/frame, ~420 MB/s). With burst reads and the phase hash (2026-11-26): ~370 FPS and ~314 FPS (~600 MB/s). Host and guest CPU are the limit, not the link.

## Keys, levers and dials (`KPHB_CMD`, 2026-11-26)

- **Keys:** `press KEY [MS]` (down 0, wait, up 1, end 0xFF), `hold KEY` (0, stays down and masks the physical key), `release KEY` (1, then 0xFF: the hardware owns the key again). See "Shutter over PTP" for the CC's `KeyEmulate` list.
- **`live` (id 6) and `movie` (id 13) are positions of the still / live view / movie lever, not buttons** (owner, 2026-11-26). The CC (`FUN_400d2600`) copies matrix row 2 bit 5 (live) and bit 6 (movie) straight into switch-block byte 0 bit 7 and byte 1 bit 7 as levels, with no latch. The GUI keeps live view while the bit says `live`. So remote live view = `hold live` for as long as LV should stay on, and `release live` hands the lever back: LV ends if the physical lever is at "still". While held, the agent masks the physical lever. `press live` is a lever flick: mode 2 and back to mode 1 on release (QEMU and the KP with the new agent). The same holds for `movie`.
- **Composition adjustment** (setting `0x98` = 1, per user mode; read by `GuiApplication::GetNextCompositionAdjustSettingState` 0x4049f6dc through `FUN_407156dc`; setting 500 = 0x1F4 is its state 0..4): the lever first opens mode 12 (`FramingAdjustMode`). The owner confirms with OK (or moves the frame with the arrows, then OK), and only then does live view (mode 3) run. MENU cancels the adjustment and also goes on to LV. The owner's KP has it on. QEMU opens mode 12, but then reports active mode 0 and OK does nothing: the sensor shift is not modelled.
- **QEMU** (`tests/test_qemu_agent_ctl.py`, status screen, `lens=kaf`): `hold live` -> 2 -> 3, still 3 after 16 s; `release live` -> 1. Held longer, live view stays until the camera's auto power-off, 60 s after mode 3 (`New Mode Id 0`, `Power Hold Force Off`). Neither KPHB_FRAME polling nor a held lever resets that timer. A key then wakes the camera to mode 1, not to LV, although `live` is still held: the GUI needs a new lever edge (`release live`, then `hold live`). For long remote LV sessions, set auto power-off longer or off (on the KP not checked). `hold movie` -> 2 -> 3 (movie standby, no file written); `release movie` -> 1. With `0x98` = 1, `hold live` -> 12.
- **Auto power-off time** is setting `0x2c6` (`FUN_404e615c`): 0 = 1 min (default), 1 = 3 min, 2 = 5 min, 3 = 10 min, 4 = 30 min; there is no "off" value. `FUN_404e61d4` hands it to `AutoPowerOffTimerService::SetAutoPowerOffTime`; a running timer does not take a new value, the next boot does (QEMU, 2026-11-27: `POST /api/setting {"id":710,"val":4}`, then wake: still on after 85 s). For long Studio sessions on the emulator set 4 once.
- **Dials:** `dial fd|rd N` takes a click count (-3..3, `SW_fd`/`SW_rd`); the record deletes itself. `dial md N` and `dial sfd N` take the firmware's own index, not the 4-bit dial code. `SW_md` help: `0:Green, 1:P, 2:Sv, 3:Tv, 4:Av, 5:TAv, 6:M, 7:BULB, 9:USER1, 10:USER2, 11:USER3, 12:USER4, 13:USER5, 0xff:Reset`. In QEMU these give block codes 0->9, 1->1, 2->5, 3->7, 4->6, 5->14, 6->15, 7->12, 9->2, 10->10, 11->11, 12->9 (sic), 13->8. `SW_sfd` takes a function: `0:Nop, 1:Wifi, 2:Crop, 3:SR, 4:Grid, 5:HDR, 6:Bracket, 7:Continuous, 8:ISO, 9:Xv, 0xff:Reset` (QEMU: 5 -> position 2). **Studio's `body.js` `MODES` sends the 4-bit codes** (`P` 1, `Av` 6, `M` 15, ...), so `Av` there selects M; it needs the indexes above (open, studio/).
- **md and sfd are held only until the physical dial moves.** Their CC records (types 4 and 5 in `FUN_400d2220`) stay in force until 0xFF and mask the physical dial; after 0xFF the DC follows the physical position at once. That makes a timed release useless, so the agent watches the physical dial instead. The CC's `MatrixSwitchService` (`FUN_400d3958`, vtable 0x4011c954 / 0x4011c990) keeps the raw matrix rows at +9..+0xc (row 3 bits 4..7 = mode dial, row 2 bits 0..2 = smart function dial). The records change only the switch block, not these rows. The agent finds the object once, on the first `dial md`/`sfd`: it scans 0x7F000000..0x80000000, only in 1 MB sections the firmware's L1 table maps (QEMU: 0x7ffdc164, the CC's heap). Every 50 ms it checks whether the raw row changed. If so, it sends 0xFF and logs `[AGENT] dial 0x0e: physical dial moved, emulation ended`. If the object is not found, `dial md`/`sfd` end the record after 300 ms (the reply says `ended: no CC matrix rows`). `dial md 255` ends it at once.

## Agent guards and fixes (2026-11-26)

- `KPHB_POKE` checks the whole payload range in the first chunk and writes nothing of a refused range; later chunks of that op write nothing either (before, a refused middle chunk was skipped and the next one wrote at the wrong offset). QEMU: 128 KB across 0x80000000 -> 0x200F, memory unchanged.
- `KPHB_FS_WRITE`: a handle left open by a write whose data never came (cable pulled during `put`) is closed at the next FS_WRITE and at the end of the PTP session (`[AGENT] closed a leftover FS_WRITE handle`).
- `usbstop` / `usbstart` sent in a PTP `KPHB_CMD` answer `ok deferred` at once. They run from the agent loop 500 ms later, in that order, so `usbstop` + `usbstart` restarts the session after the reply (before, the session could not end while its own op waited).
- `KPHB_CMD_RES` reads the PTP command's own copy of the result. An `AGENT.IN` script that runs later no longer overwrites it.
- The firmware `Log()` ring is drained by the agent loop only (every 50 ms); `KPHB_INFO`/`KPHB_LOG` no longer drain it from the PTP task.
- Open: `shell` capture still zeroes and restores the UART ring counters (`0x4107ff20`). Lines other tasks print during a `shell` command go into the capture and never reach the serial port. No clean way without a printf hook (no `.text` patches) was found. Keeping the counters and reading `[wpos0, wpos1)` would leave the bytes for the ring's TX drain, which is not traced.

## Shutter over PTP: GUI stuck on mode 259 after an agent shot (2026-11-26, fixed in QEMU, KP check open)

**What happened on the KP** (agent proto v2, server v2). `POST /api/shoot` (async `KPHB_CMD`: `hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`; frame polling paused) took `C:\DCIM\101_2611\IMGP4426.DNG` (32 MB, complete). Then the GUI stayed on mode 259 (startup mode) for minutes: LCD black, the camera's own buttons did nothing, `live` and half press from the agent did nothing, `/api/key` timed out for a while. Agent, USB PTP and `ping` kept working, uptime kept growing (no reboot). Firmware log (ms): `[11356] PH ON->OFF.` (idle, PowerHoldService), then `[2565783] PH OFF->ON.` `[2566106] SKIP ExcuteWaveDetectExposure` `[2566108] New Mode Id 259` `[2566469] ## RAW ENCODE OK ( 29 MB) 058 percent ##` `[2567398] CANCEL ExcuteWaveDetectExposure` `[2568665] [DRAM] 0: 649863168(596787200)` and nothing after. The same keys through `./kp usb shoot` had not fired (AF did not lock) and had not hung.

**Root cause: the agent drove the CC's key emulation backwards and never ended it.**
- `FW_KEY_EMULATE` 0x40a57538 → `FUN_40374b78` (DC) only formats `"sw_swr %d"` and sends it to the CC's shell (`FUN_4073ec20` → ring write `FUN_40490008`); the CC's `SW_swr` (0x400d4b58) / `SW_sws` (0x400d4a5c) call `FUN_400d41c0` → `FUN_400d1f34`, which adds one record per switch to the CC's `KeyEmulate` list (constructor `FUN_400d19c4`). Values: 0, 1, 2 (click), 0xFF (`FUN_400d1f10`); a new record replaces the old one of the same switch (`FUN_400d1d50`).
- Every CC scan `FUN_400d2220` reads the 16-byte switch block, applies each record and writes it back: 0 clears the switch bit, 1 sets it; 0xFF calls `FUN_400d1714(id, 0xFF)` and deletes the record. Records with 0 or 1 are never deleted. A single-bit switch is pressed while its bit is 0 (`emu/soc/keys.py`; QEMU: MENU held clears 0x40 of byte 5 at 0x41300020, sws clears 0x10). So **0 = down, 1 = up, 0xFF = end, the hardware owns the key again**.
- For swr, `FUN_400d1714` also drives the pin itself: 0 makes P0.5 an output (0xD0002100 bit 5) and drives it low (0xD0002000 bit 5), which is an electrical full press (kp-keys: swr = P0.5 low); 1 drives it high; 0xFF makes it an input again. afstart and door are driven as pins the same way (their own port objects at +0x28 and +0x30).
- The agent sent `hold` = 1 and `release` = 0, so `hold sws`/`hold swr` were "up", and `release swr` drove P0.5 low for ever: the shot fired on the *release*, and the shutter then stayed fully pressed, with sws "pressed" in the block too. Every `press KEY` likewise left KEY emulated as down, masking the physical key. gdb on QEMU (`break *0x400d1714` on the CC) after the old sequence: `APPLY swr val=0`, PDR0 0x8f (bit 5 low), DDR0 0x24 (bit 5 output), every scan, for good.
- That also explains the KP's `./kp usb shoot`: the shot depends on AF locking with sws really down, which it never was; whether it fired was luck of focus priority.

**Fix (agent, `mods/assets/kphb/agent.c`):** `hold` = 0, `release` = 1 then 0xFF, `press` = 0, wait, 1, 0xFF. The CC applies each value for 3 scans before it takes the next (`FUN_400d1f34` waits for state 0), so the GUI always sees the release edge before the hardware gets the key back. The fd/rd dials are unchanged (their records delete themselves). `dial md` and `dial sfd` are positions; see "Keys, levers and dials".

**Proof in QEMU** (`tests/test_qemu_shutter.py`, launcher card + emulator link, `lens=kaf`, status screen): a shot by QEMU's keys and then one by the agent's async `KPHB_CMD` both go 259 -> 4 -> 1 (QEMU keys 1.9 s, agent 2.3 s of guest time to mode 1), both files on the card, power hold goes ON->OFF ~2 s later as with QEMU keys, QEMU's MENU opens mode 74 afterwards, and also after an agent `press menu`. With the old agent the same test fails: `modes [259]`, stuck; `tests/test_studio_emu.py` with the old agent ends with `gui_mode 259`, agent up, uptime growing, as on the KP.

**Checked on the KP (2026-11-26):** the new agent shot twice from the status screen with KP Studio (`IMGP4427.DNG`, `IMGP4428.DNG`): GUI 259 -> 4 -> 1 in about 2.3 s, and MENU by the agent and the physical MENU worked afterwards. A shot from live view is not tested on the KP yet.

**Until the KP check (kept for the history):** the server refuses `/api/shoot`, stack and interval jobs and `/api/key swr` on a real USB camera unless started with `--allow-shoot` (QEMU `--emu` and `--demo` shoot); `./kp usb shoot` exits on USB unless `--force`. The camera still has the old agent until `AGENT.KPHB` is deployed. With it every agent key press stays down (the physical key stays masked until power-off), and every `release swr` is a full press held for ever: the server sends one when it stops (SIGINT/SIGTERM), when a job ends (pull too) and when the last client leaves holding keys. So deploy the new agent before running the server on the KP again.

## Shutter over PTP: the reboot on the KP (2026-11-26, open)

**What happened on the KP.** The KP Studio server of `7825f62` shot with one synchronous `KPHB_CMD` (`hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`) and polled `KPHB_FRAME` between commands. The camera rebooted: USB "Fault", agent uptime reset, no file. The same keys through `./kp usb shoot` (no polling) did not crash, but the shutter did not fire either (AF did not lock). So no shot over PTP has been seen on the KP yet, and the cause is not known.

**QEMU over the emulator link** (the agent, the stock PTP holder and the key path are the same as on the KP; status screen, `lens=kaf`; every shot waits until the camera is back on mode 1):
| Shot | Polling | File | Reboot |
|---|---|---|---|
| sync `KPHB_CMD` | none | yes | no |
| sync `KPHB_CMD` | `KPHB_FRAME` right after the command returns (~1000 frames in 4 s, modes 4, 0, 1, 259) | yes | no |
| async `KPHB_CMD` (P1 bit 0) | `KPHB_FRAME` during the whole capture (~430 frames, modes 1, 0, 259; `lv_len` 0 in modes 0/259) | yes | no |
- Agent uptime only grew, and there was no exception, abort or new assert. The only asserts were `LastCommand_StandbyExposure==false` and `0` on DspCore. They also come in a stock QEMU capture by QEMU keys with no agent, with the agent and no PTP, and with the PTP session up. All three give the same modes, 259 -> 4 -> 1, and the same file.
- A shot from live view (mode 3) now writes the file in QEMU (`tests/test_qemu_lv_capture.py`, `lens=kaf`: 259 -> 4 -> 3, `IMGP0001.JPG` 6016x4000, live view runs again). The cause was contrast AF, not the capture path. With an AF lens, the half press runs the DC's contrast-AF search (`ContrastAfService`, frame wait `FUN_405ce3d4`), and focus priority drops the full press unless it ends in focus (`FUN_405c7c60`: `+0xbf90` set -> result `+0x154` = 1, else 2). QEMU now models the AF detect unit (per-area Y, H, V at 0x20042400 + 0x80i from the live-view frame, blurred by the distance of the lens from QOM `/machine/kp-af` `target`) and the DC's own body-motor drive (`FocusService`, UDC ch 3), so the search really finds focus (`docs/af-loop-model.md` 4.1, `tests/test_qemu_lv_af.py`); the earlier forced in-focus shortcut is gone. In the test the search takes 1.5 to 6 guest s, so a full press within about 1.5 s of the half press is still ignored, as focus priority does: the Studio's `sleep 400` is too short in QEMU too. On a flat picture the search ends out of focus and no shot is taken. `dwBufferAddress` (`AhipService::FdStart`, face detection has no buffer) comes on every entry into live view, with or without a shot. `LiveviewApertureControl Error 2` (`FUN_40358cb0`: the 100 ms wait `FUN_40358bc8` timed out) is logged after the return to mode 3. Neither one stops the shot.
- After a shot by agent keys, QEMU's GUI goes 4 -> 1 -> 259 and stays on 259 for about 30 s. With QEMU's own keys it goes 259 -> 4 -> 1. Explained above: the old agent's `release swr` held P0.5 low (fixed).
- QEMU cannot test (b). The hostlink answers OpenSession itself and moves containers without mwusb or the USB device stack, so there is no interrupt endpoint and no real USB session.

**Firmware reading** (`unpacked/decomp/`):
- The stock PTP stack registers only four events, in `FUN_40a096d4`: 0x4003 ObjectRemoved, 0x4004 StoreAdded, 0x4005 StoreRemoved and 0xC101 (live-view frame created). `CreatePtpEvents` 0x40a09794 builds just those. Nothing sends ObjectAdded (0x4002) or CaptureComplete (0x400D).
- `FUN_409e7214` sets 0x4009 RequestObjectTransfer. `FUN_409e7250` looks the code up in that table, finds nothing and returns. Event sending (`FUN_40a2a90c`) runs on the PTP side; the capture side only sets a code and a flag. Nothing found waits on the PTP task or on a transaction.
- `assert` (`_global/assert_40742290.c`) only logs. A reboot needs a CPU exception (data abort, undefined instruction) or a watchdog; their handlers are not traced yet.
- `ReleaseCheckService` (`Create` 0x4045c208, `vfunc_3` 0x4045c4d4) reads no ExtCom or USB state. A tether path exists (`TetherFileService::GetCandidateFileInfoCapture` 0x40927278, `TetherFileSequencer`); what turns it on is not known.
- During capture `ScreenLcdController::ChangeDisplaySettingVram` (0x406c3890) switches the VRAM layer off. `UpdateDriverDataAddress` (0x406c3c18) can write layer address 0. `KPHB_FRAME` skips 0 addresses and inactive layers, but not a stale non-zero address read while the registers are rewritten. `KPHB_INFO` and `KPHB_FRAME` also read the LCD MMIO registers themselves. On silicon, a read from a gated block can fault; QEMU always answers.
- `PtpExtendBuffer` (16 MB) comes from Pool 0, the same pool capture uses. A capture peaks at +47 MB, with about 423 MB of Pool 0 untouched (`docs/stage4-stage6.md`), so it should not starve capture (inference).

**What the server does now (all three causes covered).** `POST /api/shoot` and every job shot:
1. List the newest DCIM folders, while the camera rests.
2. Stop frame polling and the status tick, so there are no LCD reads and no storage ops.
3. Send the keys as an async `KPHB_CMD`, so the PTP op returns at once and no op stays open during the capture.
4. Poll only `KPHB_CMD_RES` (agent memory) until the keys are done.
5. Read the GUI mode with the agent's `ping`, not `KPHB_INFO` (no LCD registers), until it is on a resting mode (1, 2, 3, 74, 190, 191) twice 200 ms apart, or for at most 5 s.
6. Resume polling, list again, and wait until the new file's size stops changing.
`tests/test_studio_emu.py` checks that the feed pauses and that the file is on the card.

**Still needs the real camera:**
- A shot from live view and one from the status screen with `./kp studio` (async keys, no polling). Note whether the file appears, whether the camera stays up, and the GUI modes it passes through (`/ws/events` state).
- If it still reboots, read `PATCHER.LOG` and the firmware log for an exception before the reset, and try the same keys with `./kp usb do` and the cable pulled during the shot. That separates the PTP session from the agent's keys.
- If it does not reboot, poll `KPHB_FRAME` during a capture on purpose, once, to test (a).
- Whether AF locks with `hold sws` in live view (`sleep 400` may be too short for contrast AF; a longer half press, or MF, for the first test).

## Shutter keys on a PowerHold transition (QEMU, 2026-11-28: hang not reproduced)

**The KP case** (`ext/studio-session/2026-11-27/camera.log`, lines ~2112-2136): shots at 721.7 s and 737.2 s fine (PH OFF 10-12 s before each), then 88 s with no keys and no frames (`[F] gap 197126`: Studio polled frames again just before), `[830251] PH OFF->ON.`, no mode 259, `[839355] PH ON->OFF.`, then the next boot. No `TriggerShutDown(1)` in any KP log with USB (auto power-off does not fire while connected). The first Studio hang (old agent) was also a shot after a long idle (2554 s).

**PowerHold** is the CC main loop `FUN_40023e50` (1 ms): `FUN_400cdf64` OFF->ON (AF sensor pull-up check `FUN_4005e118`, lens/AF power, ~6 ms of waits) and `FUN_400cdff4` ON->OFF (~62 ms of waits, inline: a key in that window is only seen later). Off ~10.3 s after a half press ends (icount; 8.9-10.3 s under MTTCG), ~2 s after a shot is back on mode 1.

**Tried** (Studio `SHOT` through the agent, emulator link, launcher card, `lens=kaf`, status screen; `d` = shot's `hold sws` minus the wake half press's `PH ON->OFF`, from agent `ping` ticks and the CC log stamps):
| Run | Offsets | Result |
|---|---|---|
| icount, one sync script (wake, sleep, SHOT) | d -700, -665 (shot keeps PH on), +109, +450 | 4/4 shots 259 -> 4 -> 1 |
| MTTCG, async SHOT sent when `PH ON->OFF` shows, `sleep X` first | X 0, 100, 450, 450, 900, 2000, 4000 (d +69 .. +4058) | 7/7 shots |
| MTTCG, one sync script | 6 x d < -500 (PH still on); then d +449, +835, +927 (run 1), +693, +552 (run 2) | 6/6 shots, then 5/5 **no shot**, `PH ON->OFF` ~9 s after |
| same, QEMU with the PPU pool fix of 13:14 (run 3) | 5 x, all before the off (PH on ~10 s that run) | 5/5 shots, no M100 line |
| icount, auto power-off 30 min, 90 s idle, 20 `KPHB_FRAME`, SHOT | twice | 2/2 shots |
After every trial: agent `ping` mode=1, QEMU MENU (74) and a QEMU-key shot worked. No hang, no fault in any run.

**The lost shots are an emulator gap**: every one has `AFSENSOR_SP_PULL_UP_CHECK_ERROR M100 No Connect` at its `PH OFF->ON` (the check reads the AF sensor's SP line with the pull-up on). `kp-stub-afsensor.c` keeps SP at the last SIO register 0xFD value and only clears it at machine reset, while the real sensor loses power at PH OFF; under MTTCG an ON->OFF lands with SP high, and from then on AF cannot run and the full press is dropped (focus priority, inference). Same log shape as the KP (OFF->ON, no 259, ON->OFF ~9 s later), but the KP log has no M100 line and the QEMU camera stays up. So QEMU shows no key timing at a PH transition that hangs or loses a shot; the agent and server keys are unchanged. Not modelled: USB/mwusb (the hostlink bypasses it), the real AF sensor and lens power, the KP's state after a long idle with USB connected.

## The `[DRAM] 0: A(B)` line: Pool 0 free and largest free block, no leak (2026-11-28, static + KP logs)

- Printer: `DRAM::fn_4073b1bc` (0x4073b1bc), format `[DRAM] 0: %d(%d)`, called once at the end of a capture's post-processing by `FUN_4063c9b8` (0x4063c9b8, CaptureProcessService, after `OnStoreDustAlertCalibrationData`).
- Path: `FUN_4073b194` -> `FUN_4073d92c(mgr, 0, &A, &B)` (pool index 0 of the 11-entry table that `FUN_4073d4e0` builds with `acre_mpl`) -> `ref_mpl` (0x4043e9e4). `ref_mpl` walks the pool's free list: **A = sum of all free blocks (fmplsz), B = largest free block (fblksz)**, both in bytes. Pool 0 is `IMAGE`, the pool `MemoryPool::Alloc_2` (0x4073d680) / `FUN_4073d7d0` (free) and our `api->alloc` use.
- KP logs (`ext/studio-session/2026-11-27`, `-28/camera.log`): after the first PTP session A drops once 699573248 -> 649863168 (47.4 MB taken for good, ~150 s after boot, before any shot; owner not traced; the 16 MB `PtpExtendBuffer` may be part of it). From then on **A is the same after every shot** (649863168 in the evening session through 531 -> 414 -> 211 -> 168 MB of B; 649731072 in the afternoon, 649407488 -> 649275392 on 11-28, a 132 KB step once). A real leak would lower A; it does not.
- B goes both ways: 218 -> 328 -> 428 -> 488 -> 428 -> 428 MB (afternoon), 168 MB at 741 s and back to 569 MB at 1675 s. So it is **fragmentation**: a block that survives a capture (same size each time, new address, e.g. a last-image or review buffer) splits the free range; the next capture can merge it again.
- Not near starving: the smallest B seen, 168 MB, is far above the biggest single capture block (57 MB, `docs/stage4-stage6.md`; RAW ~29 MB). The first Studio LV hang printed `[DRAM] 0: 649863168(596787200)` (B = 569 MB) right before it stopped, and the mono A/B hang (2026-11-27) never reached a capture. Pool 0 does not explain either hang.
- Our side allocates nothing per shot: the agent takes its 128 KB JPEG buffer (`jpg_buf_init`), the hostlink task stack and the USB task stack once; the server's list/GetObject path leaves no Pool 0 block (A unchanged at the next shot).
- Not covered: the other 10 pools (`SYS_mplt` 0x40469c10 prints all of them on the debug shell); a leak there would not show in this line.

## Verification (QEMU, 2026-11-26)
- `tests/test_qemu_agent.py` verifies:
  - All 11 custom KPHB PTP opcodes registered (`0x9F00..0x9F0A`, total 58 ops in `PtpInstanceHolder`).
  - `usbstart` (via `USBCONN.KPHB`) starts `ExtComApp` with `order=0x19` -> `92=2 93=2` -> `*(0x41000adc) == 3` (PTP, PID `0x017f`) even with setting `0x2c3 == 0` (MSC).
  - `ptptest` executes all 11 custom PTP opcodes end-to-end through `PtpInstanceHolder`, `TranslateBuffer`, `PtpResponse`, and the real FAT SD card (including `FWDC232B.BIN` delete refusal `0x200F`, and KPHB_FRAME: hash cache sends 0 OSD bytes, the RLE frame decodes to the raw frame on the host).
  - `shell USB_status` captures `---- [USBDet] 0`, `dial rd 1` succeeds, `usbstop` cleanly tears down and a second `usbstart` sets class `3` again while `GuiApp` keeps responding to keys (`MENU` -> mode 74 -> mode 1).
- `./kp usb selftest` verifies host framing, path normalization, `FWDC*` write refusal, and `KPHB_INFO` unpacking.

## Verification on the real Pentax KP (2026-11-26)
- Plugging the USB cable into the running KP (Setup menu left on MSC!) automatically brought up **USB `25fb:017f` (PTP)** without touching MSC, while the camera kept working normally.
- Verified live over PTP (`gio mount -u gphoto2://...` once if gvfsd grabs it):
  - `./kp usb info`: `KPHB agent: proto v1, api v2, mode 1 (StatusScreen), usb_state=1, auto=1, board=0xf, send_buf=8192 KB`
  - `./kp usb ls C:\KPHB`: full listing of `KPHB/` (12 files including `LOADER.BIN`, `AGENT.KPHB`, `MODS.INI`, `*.LOG`)
  - `./kp usb shell USB_status`: `shell rc 0` / `---- [USBDet] 1`
  - `./kp usb key menu`: live transition `mode 1 (StatusScreen)` -> `mode 74 (Menu)` -> `mode 1 (StatusScreen)`
  - `./kp usb screen ext/kp_live_status.png`: pixel-accurate 720×480 live LCD screenshot (zero external dependencies, stdlib PNG)
  - `./kp usb put` / `get` / `rm` + `./kp usb sync`: full read/write/delete and 8-file sync directly over PTP with read-back verification
  - `./kp usb logs` & `./kp usb fwlog`: `PATCHER.LOG` (`TOTAL ok=25 err=0`), `SOUND.LOG`, and live `Log()` ring stream

## First deploy & test on the real KP

1. **One-time deploy** of the updated binaries (`AGENT.KPHB`, `USBCONN.KPHB`) over cold-boot MSC (cable in at power-on with Setup menu = MSC):
   ```sh
   ./kp usb msc-sync
   # then unmount + power-off the disk cleanly before unplugging
   ```
2. **Normal live USB use (every time after that)**:
   - Unplug cable, power on camera normally (Wait ~2 s for status screen).
   - Plug USB cable into the running camera (if gvfs grabs it: `gio mount -u gphoto2://...`).
   - `AGENT.KPHB` auto-starts USB PTP (`25fb:017f`) while the camera keeps working!
   - Try:
     ```sh
     ./kp usb info
     ./kp usb ls C:\KPHB
     ./kp usb screen lcd.png
     ./kp usb shell USB_status
     ./kp usb key menu
     ./kp usb dial rd 1
     ./kp usb fwlog --follow
     ./kp usb sync          # future deploys directly over PTP — no more MSC needed!
     ```

## Settings (`./kp usb setting`)

- `SettingDataService` has 0x2F8 one-byte settings: IDs 0..0x1AD are per user mode (the active one unless a mode index is given), 0x1AE..0x2F7 are common. `FUN_40732860` loops over exactly these; the save routine `FUN_407095e4` copies the common block (`+0x2D0`, 0x14A bytes) and the user-mode blocks (0x70E bytes each).
- `FUN_407305ec` (set) and `FUN_40731f34` (get) do no range check: the ID is an offset, so an ID past 0x2F7 writes another block or any RAM. The agent and `kp_usb` refuse ID >= 0x2F8 and values > 0xFF.
- Factory calibration is not in these blocks (it is in the `.ADJ` data, backed up in `camera-backup/`).
- Settings are saved by the camera and survive a power cycle. `setting set` reads the old value first, writes it to `ext/settings-journal.tsv`, reads the new one back; `setting undo` restores the last one (for IDs < 0x1AE, with the same user mode active). `setting dump` saves all 0x2F8 bytes.

## Exposure and battery (`/api/exposure`, `State.battery`, `./kp usb exposure`, 2026-11-26)

Read-only: `KPHB_PEEK` of RAM plus at most one `setting get 0x69` per read. No vendor mode (`GetAllCondition` stays unused), no new agent op. Addresses are fw 1.31. Code: `studio/server/src/exposure.rs` (the server reads it in the 1 s status tick and caches it; `/api/exposure` answers from the cache), `read_exposure` in `tools/kp_usb.py` (the same decode).

**Source.** The camera-control side publishes its state in "information services". The GUI (status screen, live view) and the Wi-Fi API (`HttpRequestCameraStatus`, `FUN_4061bc90` fills its JSON from them) copy the services out; the API reads the same copies.
- Registry: `CameraInformationServiceFactory`, a static object at `0x41049D84` (vtable `0x40E2AF58`; `FUN_4073c05c` returns it). Pointers: +0x10 ModeInformationService (vtable `0x40E1CBD0`), +0x14 AeInformationService (`0x40E167B4`), +0x1C BatteryCheckInformationService (`0x40E2A464`). In QEMU: `0x4305B528`, `0x4305B460`, `0x4305A344`.
- Each service has two data buffers and an index word after their pointers (Mode and AE: buffers at +0x0C/+0x10, index at +0x14; Battery: +0x04/+0x08, index at +0x0C). Index bit 15 means a write is on: read the other buffer (`FUN_4071ccac`). The data starts at buffer+4: AE 0x40 bytes, Mode 0x28, Battery 0x14.
- The reader checks each vtable and that every pointer is in DRAM. A mismatch (another firmware) gives `null`, not garbage.

| Value | Where (data byte, service id) | Encoding |
|---|---|---|
| shutter | AE 0x10 (id 2) | Tv code, 8 per EV, 68 = 1 s, 124 = 1/125; B shows `Bulb` |
| aperture | AE 0x11 (id 3) | Av code, 68 = F1.0, 116 = F8.0; `null` for programs 10/11/12 (no A-position lens, the LCD shows `F--`) |
| ISO | AE 0x12 (id 4) | Sv code, 32 = ISO 100, 56 = 800; `AUTO 400` when ISO AUTO is on (the value the camera picked) |
| EV | AE 0x13 + 0x14 (ids 5 + 6, summed as the Wi-Fi API does) | 64 = 0.0, 8 per EV, lower is plus: 59 = +0.7, 67 = -0.3 |
| program | Mode 0x00 (id 0) | 1 AUTO, 2 P, 4 Tv, 5 Av, 6 Tv (P shifted with the front dial, "HYPER"), 8 M, 9 B, 13 TAv, 15 Sv; 10/11/12 Av/M/B without an A lens; 7, 11, 12, 14 per `GetCaptureMode` (0x406199a8) |
| mode dial | Mode 0x12 (id 0x36) | 1 P, 5 Sv, 7 Tv, 6 Av, 14 TAv, 15 M, 12 B, 3 AUTO, 2/10/11/9/8 = U1..U5 (the API says `U1`.. for the user modes) |
| ISO AUTO | program + setting 0x69 | TAv always, Sv/M/B never, P/Tv/Av/AUTO when setting 0x69 is not 0 (`FUN_4070adac`, `FUN_4070d674`, `FUN_4070d728`) |
| battery source | Battery 0x00 low nibble (id 0) | 2 body battery, 3 grip, 4 AC adapter (LCD `DC IN`, icon 610); the API says `"DC"` |
| battery level | Battery 0x01: high nibble (id 3) body, low nibble (id 2) grip | icon table `0x40A79564`: 5 full (icon 611), 4 and 6 two thirds (612), 3 one third (832), 2 empty red (831), 0/1 crossed out (255). The API gives percent as Pentax's Wi-Fi API does (`FUN_4061babc`): 5 = 100, 4 = 66, 6 = 50, 3 = 33, 2 = 0, else `null` |

Strings come from the `HttpRequestSpec` tables: `GetShutterSpeedString` 0x4043B308, `GetFNumberString` 0x4043AC50, ISO 0x4043AF74, EV 0x4043B11C. The 1/2-step and 1/3-step tables are merged, and their codes never clash. A code between entries takes the nearest one within 2/8 EV (the program line moves in 1/8 steps); further off it is `null`. The tables write shutter speeds as `num.den`; the API writes them as the LCD does: `1/125`, `2"`, `1.5"`.

**Checked in QEMU** (`lens=kaf`, `tests/test_studio_exposure.py`; the screen PNG compared by eye at each step):
- M: 1/125 F8.0 ISO 100.
- Front dial: 1/160, then 1/180 (124 -> 127 -> 128).
- Rear dial: F7.1, F6.3, F5.6 (113, 111, 108).
- Av F8.0 (116); Tv 1/180 (128); TAv 1/180 F5.6; B shows `Bulb F5.6`.
- ISO screen header `P 1/125 F2.8 0.0` (124, 92, 64).
- ISO set to 800: the status screen shows 800 (56) and setting 0x69 goes 1 -> 0.
- xvavset + rear dial 2 clicks: the EV scale moves to +0.7 (59).
- P live view `1/100 F8.0 ISO 800` (121, 116, 56); with ISO AUTO the live view shows `ISO AUTO` (Sv 48 = the 400 the camera picked).
- Mode dial positions P/Sv/Tv/TAv/B/AUTO/U1 give programs 2/15/4/13/9/1/2, and dial codes as the table.
- `lens=none`: Av gives program 10 and the LCD `F --`; M gives program 11 with Av 0.
- QEMU runs on the AC adapter: battery bytes `F4 11` and the LCD shows `DC IN`.

**Not checked.**
- Battery levels: QEMU's CC always reports the AC adapter. Poking the buffer is undone at the next battery check (any GUI mode change), so the level mapping rests on the firmware's icon and Wi-Fi tables only, including the odd 6 = 50 %.
- On the real KP: the pointer chain (same fw, static registry, so it should hold), ISO AUTO in the AUTO and U modes, and program 3 (shown as P after the Wi-Fi API).
- In P/Sv/AUTO the status screen hides shutter and aperture until metering, but the API still gives the program's current values (the ISO and live-view screens show the same ones).

**Real KP check** (read-only, the agent as deployed):
```sh
./kp usb exposure                      # compare with the status screen; then turn the dials, change ISO/EV and repeat
./kp usb peek 0x41049D84 0x20          # registry: vtable 58 af e2 40, then the service pointers
```
In Studio (`./kp studio`) the top bar shows the battery (percent, or `DC` on the adapter), and the Studio read-out shows the same values.

## Live view JPEG (hardware encoder) (2026-11-26)

The camera has a "remote live view": the live-view pipeline encodes each frame to JPEG with the hardware codec and hands it to Wi-Fi (Image Sync) or USB PTP (Image Transmitter, `GetLiveViewFrameData` 0x9006). Raw NV12 is 518 KB per frame; a remote-LV JPEG targets 10, 30 or 70 KB. Marks: **[QEMU]** seen in `tests/test_qemu_lvjpeg.py`, **[code]** read in the pseudo-C or disassembly, **[inferred]** not checked.

**Producer** [code]
- It runs only in remote live view: `LiveViewService::StartLiveView` 0x4067c164 with kind 2 (remote still) or 3 (remote movie) sets `LiveViewService`+0x94ba (kind 0 is lever LV, 1 is movie). `CaptureProcessService::OnNotifyCommand` 0x40632454 maps LV-start command 0x1110010 param 1 to request bit 0x80000 (kind 2) and param 4 to 0x100000 (kind 3). `OnLiveViewOperation` 0x4063b514 starts LV with that kind. **[QEMU]** Lever LV (`hold live`, mode 3) runs no JPEG encode.
- Per frame, `FUN_4067a7a8` sets +0x94ba again every 1st, 2nd or 4th frame. The divisor comes from `FUN_4067a770`, a remote-LV fps setting [inferred], and the drive mode `FUN_4070b5c8`. `FUN_40677408` then sets up the encode with `FUN_409c8b98`, a `LiveViewProcessRecipe` step.
  - Input: the 4:2:0 YCbCr LV frame at recipe+0x60 + +0x45c (Y), with C after Y.
  - Size: `(recipe+0x8c)`+0x114 x +0x116. **[QEMU]** 720x480.
  - Output: the buffer at recipe+0x64. The result is a struct at recipe+0x3cc: buffer, target size, max size, and the actual size at +0x3d8.
  - Target size: `JpegCodeSizeTranslator::GetTargetRemoteLiveViewSize` 0x408e294c and `GetMaxRemoteLiveViewSize` 0x408e29b8. They use the LV mode byte `(LiveViewService+0xa78)+6`. That byte is set by `FUN_4093703c` / `FUN_40937000` from setting `FUN_4071c2fc`; that setting is probably the remote-LV size [inferred].

    | LV mode byte | Target size | Max size |
    |---|---|---|
    | 0x15 | 0x11800 (70 KB) | about 1.69x target, rounded up to 16 bytes |
    | 0x16 | 0x7800 (30 KB) | about 1.69x target, rounded up to 16 bytes |
    | 0x17 | 0x2800 (10 KB) | about 1.95x target, rounded up to 16 bytes |
    | 0x18..0x1a, 0x1c | 30 KB | about 1.69x target, rounded up to 16 bytes |
    | 0x1b | 70 KB | about 1.69x target, rounded up to 16 bytes |

- Hand-off: `FUN_40671b58` calls `FUN_409c8ed0(recipe, .., &LiveViewService+0x94bc, LiveViewService+0x24)`. When the request flag +0x94bc is set, the buffer and size are not zero, and recipe+8 is not 5, it clears the flag and calls `FUN_409387fc(dispatcher, holder, buf, size)`.
- The dispatcher is a singleton, `FUN_40938770` (pointer literal at 0x409388a8). Its byte +8 is the sink:

  | Sink | Set by | Frame goes to |
  |---|---|---|
  | 0 | the vendor LV stop; `FUN_40559dac`, the ExtComApp stop | nowhere: the frame is released at once |
  | 1 | `WlanService::JobStart` 0x4040f874 | Wi-Fi, `FUN_4037be90` vt+0x34 |
  | 2 | `FUN_40559e68`, the ExtComApp start (which the agent's PTP start runs); the vendor LV start `FUN_406ad7f4` | `ExternalOperationService` |

- `ExternalOperationService` stores (holder, buf, size) at +0x74..+0x7c and raises event 0x2000 (`0x409defe0`, listener slot +0x38). Its task `FUN_409df124` passes them to `PtpRequesterTransaction` slot 7 (`0x409e7314`). That calls `FUN_409ec174(PtpFileService, ...)`, which stores the frame at `PtpFileService`+0x310/+0x314/+0x318 only while +0x324 is set. `PtpFileService` is 0x4104d1a8 (`FUN_409e7ce8`).
- Release: `FUN_409ec1b4` sends 0x7000000 to the dispatcher (`FUN_409387b8`). The dispatcher sends 0x90010000 to `LiveViewService`, and `LV::fn_406708ec` sets +0x94bc = 1, the request for the next frame. So only one frame is ever in flight. A frame the sink drops is never released (sink 2 with +0x324 clear), so the stream stalls until LV restarts.

**USB PTP path, stock (Image Transmitter)** [code + QEMU]
- `SetPentaxVendorMode` 0x9001, `PtpSetPentaxVendorMode::Execute` 0x40a231c4, check `FUN_40a23390`. The parameters must be:
  - P1 = 0xD.
  - P2 = 78380 (`*0x412fff14`, the KP's model id, compared /10).
  - P3 = on (0/1).
  - P4 < 3. P4 2 sets +0x1c, a session bypass flag.
  - P5 < 2. P5 0 also sends vendor command (0,9) = 2.

  Anything else gives 0x201D. **`./kp usb remote on` sends (0,0,on,0,0) and gets 0x201D [QEMU]**: it never worked.
- Vendor on sets `PtpCameraModeControl`+0x18 (0x4104d4d4, `FUN_406ad388`) and `PtpFileService`+0x2fc. It also sends vendor commands (0,0)=on and (0x10,10)=on through `ExternalCameraOperation`.
- Live-view on/off is **`SetDevicePropValue` 0x1016, property 0xD035, one byte**: 1 or 3 is on, 0 or 2 is off (`FUN_40a20e68`, case 0x12 of the vendor property switch `FUN_40a21c04`).
  - Answers: 0x2017 without vendor mode, 0xA007 when busy (`FUN_406adecc`), 0x2019 when LV did not come up within 3 s.
  - On runs `FUN_406ad7f4(1)`: CameraControl command 0xc (SetCameraMode) param 6, then a wait of up to 3 s for DSP state 2 / 0x2e or 0x2f. Then frame store on (`FUN_409ec1fc(pfs, 1)`) and dispatcher sink 2.
  - Off sends SetCameraMode 0, frame store off and sink 0.
- `GetLiveViewFrameData` 0x9006 (`FUN_40a2386c` / `FUN_40a2375c` / `FUN_40a237e8`) needs vendor on (else 0x2017) and P1..P5 = 0. It answers 0xA008 while no frame is stored. Its data phase is the **bare JPEG**: no header, length = +0x318. **[QEMU]** A baseline JPEG, SOI `ffd8ffdb`, 720x480, 28,560 B (ImageMagick's encode in the stub, not the KP's).
- **What vendor mode does to the camera [QEMU]**:
  - Vendor on: GUI mode 0 (no screen). MENU and INFO do nothing.
  - 0xD035 = 1: `camctl : SetCameraMode`, mode 259, then **14 (`WLanLiveViewMode`)**. MENU does nothing.
  - 0xD035 = 0: mode 1.
  - Vendor off: **mode 0, and it stays there**. Five seconds, MENU, the live lever and `usbstop` did not bring the GUI back. `shell camctl_setcammode 0` does (mode 1, MENU works).

  `GuiApplication::SetupVendorMode` 0x4049f950 is the GUI side [not traced]. Whether a real USB unplug restores the GUI is not checked.

**Lever live view cannot run the encode** [code + QEMU] (checked 2026-11-26 for "JPEG while the camera stays usable")
- The encode is a recipe step. `LiveViewProcessRecipe::CreateRecipeSequence` 0x409c5844 builds each frame's step list from a recipe type, and `FUN_406748d0` picks the type from the LV kind (`FUN_406703a0`: `+0x7db` is 2 or 3): type 1 (remote still) or 4 in remote LV, type 0, 2, 3 or 5 otherwise.
- Step words are flags. `0x800` allocates buffer 5 (the JPEG output, recipe+0x64), `0x8` runs the encode (`FUN_4067ab78` tests bit 3, then calls `FUN_40677408`), `0x1000` frees buffer 5 unless the frame is posted (+0x443). `FUN_409c5fdc` steps through them.
  - **[QEMU]** Remote LV runs type 1: `3 20000000 20 200 20000000 24004 940 20000000 18 1400 20000000 40000000` (`0x940` has `0x800`, `0x18` has `0x8`).
  - Type 0 (lever LV, mode 3): `2001/2011 100/140 20000000 30/20 20000000 24000 20000000 40000000`. No `0x800`, no `0x8`, so there is no JPEG buffer and no encode step.
- `+0x94ba` is only the "this frame" gate inside `FUN_40677408`. **[QEMU]** Setting `LiveViewService`+0x94ba = 1 in mode 3 gives no encode (`tests/test_qemu_lvjpeg.py`). `LiveViewService` is the object with vtable 0x40e0a640, 0x42fe1cb4 in QEMU. In lever LV, `FUN_4067a884` returns at once, so nothing clears the flag either.
- The hand-off `FUN_409c8ed0(recipe, display, post, &+0x94bc, +0x24)` gets `display = !remote` and `post = remote`. So remote LV never updates the LCD's LV plane (`FUN_4072de94`), and lever LV never posts a frame.
- Making lever LV encode would need the LV kind set to 2 (which turns the LCD off and changes the sensor drive and recipe types) or step words rewritten in each new recipe, in a race with the LV task. Neither is a data write the pipeline keeps, so it was not built.
- **Solved (2026-11-26) — direct `JpegCodecPipeService` (`0x00C00001`) in lever LV (Mode 3):** Instead of patching `LiveViewProcessRecipe` or switching to Mode 14, `agent.c` (`hw_jpeg_encode_lv`, `KPHB_FRAME` flag `0x40` / `flags_out 0x100`) submits single-frame rate-controlled JPEG jobs directly to the stock `JpegCodecPipeService` singleton (`*(GetBackendPipeline() + 0x18)`, `FUN_4072fdcc(pipe + 8, &msg, 2)`, opcode `0x00C00001`, same layout as stock `FUN_409b7144`) using our own reply listener vtable (`vtable[2]`) and a static 64-byte-aligned 128 KB Pool-0 buffer (`L1+PL310` cache synced before/after DMA). Because `JpegPipeSrv` serializes every encode/decode/still job through one REALOS Mailbox, this works in normal lever Live View (Mode 3) with LCD ON, physical keys/MENU working, and safe coexistence with still capture (`tests/test_qemu_lvjpeg_hw.py`: `28,560 B` vs `518,400 B` raw = `18.2×` compression, RGB MAE `1.54`, full still capture + resume verified in QEMU).

**Remote LV mode 14 is not a usable camera** [QEMU] (no vendor mode, `camctl_setcammode 6`): LCD main layer off (`trg` 2, was 3 in lever LV) with its address frozen; MENU and INFO do nothing; `camctl_setcammode 0` brings mode 1 back. So the agent does not use it for Studio. The half size raw LV is the fast path instead, with zero firmware interaction.

**Without vendor mode (agent)** [QEMU]
- The firmware's debug shell has the remote-control commands `camctl_*` (0x40a35de0..). They are allowed by the agent's denylist.
  - `camctl_setcammode N` sends SetCameraMode N (`FUN_40a36fdc(0xc, N)`). It is the same call the vendor LV start makes.
  - `camctl_rlvresoS` / `camctl_rlvfpsS` / `camctl_rlvresoM` / `camctl_rlvfpsM` set the remote-LV size and fps for still and movie (CameraControl commands 0 and 1). Their values are decoded in the section "Remote live view size and fps" below.
- **[QEMU]** The sequence works from mode 1 with Wi-Fi off and no vendor mode:
  1. Set dispatcher sink 2. ExtComApp already does this, but a vendor LV stop sets 0.
  2. `PtpFileService`+0x324 = 1, before the first post.
  3. `shell camctl_setcammode 6`: mode 14, and JPEG frames arrive at `PtpFileService`.
  4. `shell camctl_setcammode 0`: mode 1, and MENU works.
- Emulator-link artifact [QEMU + code]: over the link the agent dispatches PTP ops itself, so `ExternalOperationService`'s loop never handles a transaction. Every frame post (event 0x2000) ends an event batch with result 0, and the loop calls vt+0x10 `FUN_409deccc`. That resets the responders (`FUN_409e73e0` -> `FUN_409e73ac` -> `FUN_406ad3d0`) and clears the vendor flag, so 0x9006 answers 0x2017 after the first post. The gdb breakpoint on 0x409e73ac showed the caller 0x409ded08 <- 0x409df3c4. The test sets +0x18 again before each 0x9006. On real USB every transaction goes through that loop [inferred: no reset there].

**Rate and size** [inferred unless marked]
- The encode runs at the LV frame rate divided by 1, 2 or 4. The host can read at most that rate: one frame in flight, released by the read.
- A frame is 10-70 KB (default byte 0x16: 30 KB), so USB carries under 2 MB/s even at 30 FPS. The agent would read 7.5-17.5 K words, about 1 ms even uncached, against ~16 ms per NV12 plane now.
- **[QEMU]** 7-9 FPS over the link with a RAM poke before every read. QEMU does not show the KP's rate.

**Plan**
- (a) Host only, stock ops:
  1. 0x9001 (0xD, 78380, 1, 0, 0). This is what QEMU ran; P5 1 would skip vendor command (0,9) [not tested].
  2. 0x1016 P1=0xD035, data `01`.
  3. Loop 0x9006; on 0xA008 retry.
  4. Stop: 0x1016 0xD035 `00`, then 0x9001 (0xD, 78380, 0, 0, 0).
  5. Then `shell camctl_setcammode 0` (agent) to get the GUI back.

  Costs:
  - The camera GUI is blank and the keys are dead for the whole session.
  - The host guard (`kp_usb.ALLOWED`, `studio/server/src/ptp.rs`) must allow 0x1016 for 0xD035 only.
  - If the host dies mid-session, the camera stays in mode 0 or 14.
- (b) Agent (not built: mode 14 blanks the LCD and ignores the keys, see above):
  1. Enable: set sink 2 and `FUN_409ec1fc(pfs, 1)`, then run `camctl_setcammode 6`.
  2. Per frame, a new agent op (or a KPHB_FRAME flag): `buf = FUN_409ec18c(pfs)` (0 = no frame yet), `len = FUN_409ec1a0(pfs)`, copy, `FUN_409ec1b4(pfs)`.
  3. Disable: `camctl_setcammode 0`, `FUN_409ec1fc(pfs, 0)`.

  No vendor flag, no GUI mode 0, and stock 0x9006 stays untouched. Risks:
  - Release every frame, or the stream stalls.
  - Enable the store before mode 14.
  - The JPEG buffer is written by DMA: invalidate the cache over it before reading (or read it uncached) [inferred].
  - What the LCD shows in mode 14 on the KP, whether the shutter works there, and auto power-off in mode 14 are not checked.
  - With the host connected, `ExternalOperationService` may reset responders after a frame post if a batch ends with result 0 [code]. Harmless for (b): it does not touch +0x324.

**Real KP check** (after QEMU, owner present; read-only apart from the camera mode):
```sh
./kp usb shell camctl_setcammode 6     # expect GUI mode 14 (./kp usb info), LCD content: note it
./kp usb peek 0x4104D4CC 0x10          # PtpFileService +0x324: frame store byte (0 now)
./kp usb shell camctl_setcammode 0     # expect mode 1, keys work
```
The full frame test needs the agent op from (b), or a poke of +0x324 = 1 before mode 6 plus `tests/test_qemu_lvjpeg.py`'s steps over USB. That second route needs a host-side allowance for 0x1016/0x9006 and the vendor flag poke, so it is not for the KP.

## Exception catcher (2026-11-27)

The stock fault path hangs the whole camera: the undefined-instruction, prefetch-abort and data-abort vectors (VBAR
`0x01004000`, copied there at boot) push a 24-word frame on the abort stack and call `*(0x41011B80)(frame)` in ABT mode
with IRQ/FIQ off (stub at `0x4043DF78`, which spins if the call returns). The pointer is set by `FUN_4043DFA0`; its
stock value `FUN_404757A8` prints the "Exception detected ... System Dump" text and loops. After a battery pull nothing
of it is left.

`AGENT.KPHB` replaces the pointer in RAM at start (only when it still holds the fw 1.31 handler; log line
`[AGENT] exception catcher on`). Its `exc_hook`:

- frame words: `[0]` usr sp, `[1]` usr lr, `[2]` DFSR, `[3]` IFSR, `[4]` DFAR, `[5]` IFAR, `[6]` SPSR, `[7]` CPSR,
  `[8]` cause (4 undef, 12 prefetch, 16 data), `[9]` CPSR, `[10..20]` r2..r12, `[21]` lr_abt, `[22]` r0, `[23]` r1;
- a fault in a task (SPSR mode USR or SYS, sane sp) is written to a text record (`[CRASH]` lines: kind, PC and whether
  it is in a KPHB module or firmware, task id and name, fault address and status, r0..r12, sp, lr, cpsr, 16 stack
  words), and that task alone is parked: an exception return (abort sp back to frame + 0x60, SPSR Thumb, IT bits
  cleared) into `exc_park`, which sleeps forever. The rest of the camera, USB and the agent run on;
- anything else (IRQ or SVC context, a fault while one is handled) goes to the stock handler as before.

`app_main` then puts the record in the log ring (so Studio's `ext/studio-session/<date>/camera.log` has it), prints it
on the UART and writes `C:\KPHB\CRASH.TXT` (the last record). It also bumps a sequence in the loader's shared words (`api->shared`, `KPHB_SH_CRASH_*`: magic `KCRS`,
sequence, pointer to the record; the agent command `kphb` prints their address); the resident `MENU.KPHB` sees it within 50 ms and shows a blue screen with the record
(MENU back to the camera, INFO to the menu). The menu's Crash tab shows `CRASH.TXT` later; OK there deletes it.

A parked firmware task can leave the camera half working (live view stuck, say); power-cycle it after reading the
screen. RAM only: nothing is written to NAND, and the pointer is back to stock after a restart without the agent.
`crashtest` (agent command) starts a task that faults in agent code, `crashtest fw` one that faults inside a firmware
function; `tests/test_qemu_exc_catch.py` runs both. In QEMU the LV -> movie -> LV run that used to hang (the emulator's
pool over the KPHB slots, `docs/stage4-stage6.md`) now parks MENU and the camera goes on to live view and movie.

## Rules kept
- Never MSC while the camera runs: `agent.c` exclusively uses `order = 0x19` (PTP).
- Never write or delete `FWDC*` files from USB tools (enforced in both `agent.c` and `tools/kp_usb.py`).
- Power cycle undoes everything in RAM; zero NAND writes.

## Remote live view size and fps

Checked 2026-11-27 in the pseudo-C and the disassembly. Nothing was run. Marks: **[F]** read in code. **[G]** guess.

**Short answer**
- The "reso" value is not a width x height. It picks one of three JPEG **size classes** (70, 30 or 10 KB per frame). The pixel size stays the LV frame size, 720x480 in remote LV. [F]
- The "fps" value is a **frame divisor** switch: 0 = encode every LV frame, 1 = every 2nd frame (every 4th for some movie settings). It cannot raise the rate above the LV frame rate. [F]
- The values are bytes in a settings object. No code range-checks them, but only 0 and 1 (fps) and 0, 1 and "2 or more" (reso) mean anything. [F]

**Path of a value** [F]
1. Shell: `camctl_rlvresoS <n>` (0x40a36214) reads `<n>` with a base-10 string-to-int (`FUN_40a35dc4`, `strtol(s, 0, 10)`; 0 if the argument is missing). A first argument starting with `h` prints the usage instead. It sends a CameraControl command with one parameter and waits for event bit 4 (reso) or 8 (fps) of its EventFlag.
2. Command code (set by `FUN_40703d08`, read by `FUN_40703d10`): 0 = reso still, 1 = fps still, 2 = reso movie, 3 = fps movie. (4 is `SetRemoteLvZoom`, 5 `StartRemoteLvAf`, 6 `SetRemoteLvAfArea`.) Codes 0..0x14 go to `CameraActionController::OnCameraControl` 0x40429168, which passes them on (vtable +8 of its +0x10 object).
3. The handler is `FUN_404d2344` (GuiCameraControlListener). Cases 0..3 take parameter 0 as a byte and store it in the settings singleton (`FUN_4070a264()`) by the setters below. It then replies with one parameter = 1.

| Command | Shell | Byte in settings object | Setter | Getter | Default |
|---|---|---|---|---|---|
| 0 | `camctl_rlvresoS` | +0x3bd | 0x4071c304 | 0x4071c2fc | **1** |
| 1 | `camctl_rlvfpsS` | +0x3bf | 0x4071c33c | 0x4071c334 | **0** |
| 2 | `camctl_rlvresoM` | +0x3c0 | 0x4071c34c | 0x4071c344 | **0** |
| 3 | `camctl_rlvfpsM` | +0x3c1 | 0x4071c35c | 0x4071c354 | **0** |

Defaults are set at 0x4070990c (+0x3bd = 1) and 0x40709908..0x4070991c (the rest 0), inside `FUN_407097f0`, which has one caller [not traced; probably settings reset at boot]. The bytes are not saved by the code read here. [G]

**Resolution value (still)** [F]
- Reader: `FUN_40937000` (0x40937000) maps the byte to an LV mode byte: 0 -> 0x15, 1 -> 0x16, anything else -> 0x17. `FUN_4093703c` stores it in `(LiveViewService+0xa78)+6` when the LV output is 720x480 (0x2d0 x 0x1e0), remote LV is on, and `FUN_4072ba14` is 0. `FUN_4067a884` re-reads it every frame and calls `FUN_4093703c` again if it changed. So the size can be changed while the stream runs. [F]
- `FUN_409c8b98` (the encode step) maps the mode byte to a size index, and `JpegCodeSizeTranslator::GetTargetRemoteLiveViewSize` 0x408e294c / `GetMaxRemoteLiveViewSize` 0x408e29b8 turn it into bytes:

| Shell value | Mode byte | Size index | Target (rate control) | Max (buffer) |
|---|---|---|---|---|
| 0 | 0x15 | 0 | 0x11800 = 70 KB | 0x1d940 = 121,152 B |
| 1 (default) | 0x16 | 1 | 0x7800 = 30 KB | 0xcad0 = 51,920 B |
| 2 or more | 0x17 | 2 | 0x2800 = 10 KB | 0x4e00 = 19,968 B |

  The "max" column follows the code (`target*13/10`, then `*13/10` or `*3>>1`, then `+0xf & ~0xf`). [F]
- Other LV output sizes do not use the setting. Mode byte 0x14 (1920x1080), 8 (1280x720), 6 (720x576) and 4 (`FUN_4072ba14` set) land on the 30 KB class, and 1 is the non-remote value. In remote LV the frame is 720x480 [QEMU]. [F, QEMU]
- Movie: `FUN_40937000` takes its argument `param_2` but **ignores it**, and always reads the still byte (+0x3bd). The movie reso getter 0x4071c344 has **no caller** in a scan of every direct branch in the image. So `camctl_rlvresoM` stores a value that nothing reads. Indirect or Thumb callers were not excluded. [F for the scan, G that it is dead]
- Pixel size: not changed by any of these values. [F] (`FUN_409c8b98` takes the size from `(recipe+0x8c)+0x114/0x116`, the LV frame.)

**FPS value** [F]
- Reader `FUN_4067a770` (0x4067a770): returns 1 only if the byte is exactly 1 (still: +0x3bf, movie: +0x3c1 via `FUN_4071c354`); any other value, 0 included, gives 0.
- `FUN_4067a7a8` (per LV frame, called from `FUN_4067a884`) keeps a 16-bit frame counter at `[DAT_4067a924]+0x1a`. It sets the "encode this frame" flag `LiveViewService+0x94ba` when `counter % divisor == 0`:

| LV kind | fps byte 0 | fps byte 1 |
|---|---|---|
| remote still | divisor 1 (every frame) | divisor 2 |
| remote movie, movie setting `FUN_4070b5c8` (id 0x1b1 or 0x1b2) value 0, 1 or 2 | 1 | 2 |
| remote movie, same setting value 3 or 4 | 2 | 4 |

- The output rate is therefore LV frame rate / divisor. The LV frame rate is set by the sensor drive and is not changed here. One frame in flight at a time (see "Release" above) can lower it further. [F]
- The movie setting values 3 and 4 are probably the high-rate movie modes (50p or 60p), so the divisor of 2 keeps the encoder near 30 fps [G].

**Who reads the values**
- Remote-LV JPEG path only: `FUN_4067a884` (per frame) -> `FUN_4093703c` / `FUN_40937000` (size) and `FUN_4067a7a8` / `FUN_4067a770` (rate) -> `FUN_409c8b98` (encode step, sets target and max). The frame then goes to Wi-Fi or USB PTP (`GetLiveViewFrameData` 0x9006, PTP event 0xC101 when a frame is ready [G: event code not re-checked here]). [F for the chain up to the frame hand-off]
- Lever LV (no remote kind) returns at the top of `FUN_4067a884`, so it does not read them. [F]
- `camctl_rlvzoom` is command 4 (`SetRemoteLvZoom`), a separate setting; not decoded here.

**Larger size or higher fps than stock?**
- Size: the largest class is value 0 (70 KB target, 121,152 B buffer). Nothing larger exists in `GetTarget...`: its switch asserts on an index above 7. Values above 2 just act as 2 (10 KB), so a big number gives the **smallest** frame. The 30 KB default is the stock tether value only if the stock sender never sends 0; which value the stock senders (Image Transmitter, Image Sync) send was **not found** (no literal `FUN_40703d08(.., 0..3)` call outside the shell). [F, G for stock]
- fps: 0 is already the maximum (every LV frame). Nothing accepts a higher rate. The default is already 0, so no gain over default. [F]
- To get more image data per frame without a firmware patch: `camctl_rlvresoS 0` (70 KB class, better quality at 720x480). More pixels are not possible through this setting. [G, not run]
- No bandwidth limit was found in these code paths. The agent's static buffer (128 KB) holds the 70 KB class (max 121,152 B). [F]

**Not checked**
- Whether the values survive power off, and what `FUN_407097f0` is exactly.
- The stock senders of commands 0..3 and their values.
- Whether the PTP property or vendor operation exists that sets these values (no 0xD0xx handler in `FUN_40a21c04` was matched to them).
