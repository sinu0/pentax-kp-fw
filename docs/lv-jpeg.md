# Live view JPEG (hardware encoder)

Moved out of `docs/usb-live.md` on 2026-11-28.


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
  - Because of that reset, the test waits before the 0x1016 LV stop until a frame is held (+0x318 not 0): one frame is in flight, so no post (and no reset) can come between its flag poke and the op. Without the wait the stop answered 0x2017 about 1 in 19 times [QEMU].
  - On a heavily loaded host the CC's `AfSensor::WaitAfCpControl` (0x4009966c, waits at most 1000 ms) timed out: `AF_PWM_OFF_ERROR` and an assertion on CpuCore, and the mode change stopped. Then mode 14 sent no frame and the test failed "no frame without vendor mode" [QEMU, load average 30+]. Not the LV path: a firmware send-then-flag order that a delayed CC vCPU loses; fixed in `kp-stub-afsensor.c` (qemu-plan.md, "CC AF control answer").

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
