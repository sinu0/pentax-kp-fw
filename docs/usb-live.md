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
- Request: `P1` flags (`1` LV, `2` OSD0, `4` OSD1, `8` RLE for OSD), `P2`/`P3` the OSD0/OSD1 hashes from the client's last frame (`0` forces a send).
- Data: 48-byte header `uint32_t[12]` LE: `magic "KFRM" (0x4D52464B)`, `flags_out` (`1` LV, `2`/`4` OSD0/OSD1 sent, `8`/`16` OSD0/OSD1 RLE, `32`/`64` OSD0/OSD1 active), `ticks_ms`, `gui_mode`, `lv_wh` (`h<<16|w`), `lv_len`, then `wh`, `hash`, `len` for OSD0 and for OSD1. Body: LV NV12 packed to `w*h` Y + `w*(h/2)` UV (stride removed), OSD0, OSD1. A layer whose hash equals the client's has `len 0`.
- Hash: FNV-1a over the visible 32-bit pixels, never 0. OSD0 counts as active only while `AREN` bit 0 is set.
- RLE: `uint32_t` tags; bit 31 set = that many transparent pixels (decode as `0`), else that many literal pixel words follow. Transparent = `0x00000000` or `0x01000000` (the firmware clears OSD layers to `0x01000000`, alpha 1), so RLE only turns alpha 1 into 0 there. If RLE is not smaller, the layer goes raw and its RLE bit is clear.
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
- QEMU numbers (`tests/test_qemu_hostlink.py`, live view on): KPHB_FRAME with RLE + hash cache ~330 FPS (518 KB/frame, LV only), with raw OSD every frame ~220 FPS (1.9 MB/frame, ~420 MB/s). Host and guest CPU are the limit, not the link.

## Shutter over PTP: GUI stuck on mode 259 after an agent shot (2026-11-26, fixed in QEMU, KP check open)

**What happened on the KP** (agent proto v2, server v2). `POST /api/shoot` (async `KPHB_CMD`: `hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`; frame polling paused) took `C:\DCIM\101_2611\IMGP4426.DNG` (32 MB, complete). Then the GUI stayed on mode 259 (startup mode) for minutes: LCD black, the camera's own buttons did nothing, `live` and half press from the agent did nothing, `/api/key` timed out for a while. Agent, USB PTP and `ping` kept working, uptime kept growing (no reboot). Firmware log (ms): `[11356] PH ON->OFF.` (idle, PowerHoldService), then `[2565783] PH OFF->ON.` `[2566106] SKIP ExcuteWaveDetectExposure` `[2566108] New Mode Id 259` `[2566469] ## RAW ENCODE OK ( 29 MB) 058 percent ##` `[2567398] CANCEL ExcuteWaveDetectExposure` `[2568665] [DRAM] 0: 649863168(596787200)` and nothing after. The same keys through `./kp usb shoot` had not fired (AF did not lock) and had not hung.

**Root cause: the agent drove the CC's key emulation backwards and never ended it.**
- `FW_KEY_EMULATE` 0x40a57538 → `FUN_40374b78` (DC) only formats `"sw_swr %d"` and sends it to the CC's shell (`FUN_4073ec20` → ring write `FUN_40490008`); the CC's `SW_swr` (0x400d4b58) / `SW_sws` (0x400d4a5c) call `FUN_400d41c0` → `FUN_400d1f34`, which adds one record per switch to the CC's `KeyEmulate` list (constructor `FUN_400d19c4`). Values: 0, 1, 2 (click), 0xFF (`FUN_400d1f10`); a new record replaces the old one of the same switch (`FUN_400d1d50`).
- Every CC scan `FUN_400d2220` reads the 16-byte switch block, applies each record and writes it back: 0 clears the switch bit, 1 sets it; 0xFF calls `FUN_400d1714(id, 0xFF)` and deletes the record. Records with 0 or 1 are never deleted. A single-bit switch is pressed while its bit is 0 (`emu/soc/keys.py`; QEMU: MENU held clears 0x40 of byte 5 at 0x41300020, sws clears 0x10). So **0 = down, 1 = up, 0xFF = end, the hardware owns the key again**.
- For swr, `FUN_400d1714` also drives the pin itself: 0 makes P0.5 an output (0xD0002100 bit 5) and drives it low (0xD0002000 bit 5), which is an electrical full press (kp-keys: swr = P0.5 low); 1 drives it high; 0xFF makes it an input again. afstart and door are driven as pins the same way (their own port objects at +0x28 and +0x30).
- The agent sent `hold` = 1 and `release` = 0, so `hold sws`/`hold swr` were "up", and `release swr` drove P0.5 low for ever: the shot fired on the *release*, and the shutter then stayed fully pressed, with sws "pressed" in the block too. Every `press KEY` likewise left KEY emulated as down, masking the physical key. gdb on QEMU (`break *0x400d1714` on the CC) after the old sequence: `APPLY swr val=0`, PDR0 0x8f (bit 5 low), DDR0 0x24 (bit 5 output), every scan, for good.
- That also explains the KP's `./kp usb shoot`: the shot depends on AF locking with sws really down, which it never was; whether it fired was luck of focus priority.

**Fix (agent, `mods/assets/kphb/agent.c`):** `hold` = 0, `release` = 1 then 0xFF, `press` = 0, wait, 1, 0xFF. The CC applies each value for 3 scans before it takes the next (`FUN_400d1f34` waits for state 0), so the GUI always sees the release edge before the hardware gets the key back. Dials are unchanged (their records delete themselves); `dial md` (type 4) still stays in force until 0xFF and masks the physical mode dial (not fixed).

**Proof in QEMU** (`tests/test_qemu_shutter.py`, launcher card + emulator link, `lens=kaf`, status screen): a shot by QEMU's keys and then one by the agent's async `KPHB_CMD` both go 259 -> 4 -> 1 (QEMU keys 1.9 s, agent 2.3 s of guest time to mode 1), both files on the card, power hold goes ON->OFF ~2 s later as with QEMU keys, QEMU's MENU opens mode 74 afterwards, and also after an agent `press menu`. With the old agent the same test fails: `modes [259]`, stuck; `tests/test_studio_emu.py` with the old agent ends with `gui_mode 259`, agent up, uptime growing, as on the KP.

**Until the KP check:** the server refuses `/api/shoot`, stack and interval jobs and `/api/key swr` on a real USB camera unless started with `--allow-shoot` (QEMU `--emu` and `--demo` shoot); `./kp usb shoot` exits on USB unless `--force`. The camera still has the old agent until `AGENT.KPHB` is deployed. With it every agent key press stays down (the physical key stays masked until power-off), and every `release swr` is a full press held for ever: the server sends one when it stops (SIGINT/SIGTERM), when a job ends (pull too) and when the last client leaves holding keys. So deploy the new agent before running the server on the KP again.

## Shutter over PTP: the reboot on the KP (2026-11-26, open)

**What happened on the KP.** The KP Studio server of `7825f62` shot with one synchronous `KPHB_CMD` (`hold sws`, `sleep 400`, `hold swr`, `sleep 150`, `release swr`, `release sws`) and polled `KPHB_FRAME` between commands. The camera rebooted: USB "Fault", agent uptime reset, no file. The same keys through `./kp usb shoot` (no polling) did not crash, but the shutter did not fire either (AF did not lock). So no shot over PTP has been seen on the KP yet, and the cause is not known.

**QEMU over the emulator link** (the agent, the stock PTP holder and the key path are the same as on the KP; status screen, `lens=kaf`; every shot waits until the camera is back on mode 1):
| Shot | Polling | File | Reboot |
|---|---|---|---|
| sync `KPHB_CMD` | none | yes | no |
| sync `KPHB_CMD` | `KPHB_FRAME` right after the command returns (~1000 frames in 4 s, modes 4, 0, 1, 259) | yes | no |
| async `KPHB_CMD` (P1 bit 0) | `KPHB_FRAME` during the whole capture (~430 frames, modes 1, 0, 259; `lv_len` 0 in modes 0/259) | yes | no |
- Agent uptime only grew, and there was no exception, abort or new assert. The only asserts were `LastCommand_StandbyExposure==false` and `0` on DspCore. They also come in a stock QEMU capture by QEMU keys with no agent, with the agent and no PTP, and with the PTP session up. All three give the same modes, 259 -> 4 -> 1, and the same file.
- In live view (mode 3) QEMU writes no file in any of the three cases: the review mode comes and goes, but you get `LiveviewApertureControl Error 2` and `dwBufferAddress` asserts on DspCore. LV capture is not modelled well enough, so the Studio's usual case (a shot from live view) cannot be checked in QEMU.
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

## Rules kept
- Never MSC while the camera runs: `agent.c` exclusively uses `order = 0x19` (PTP).
- Never write or delete `FWDC*` files from USB tools (enforced in both `agent.c` and `tools/kp_usb.py`).
- Power cycle undoes everything in RAM; zero NAND writes.
