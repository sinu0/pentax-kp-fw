# Pentax vendor PTP operations (fw 1.31)

Read-only reverse engineering from `unpacked/decomp/`. Nothing here was run on a camera or in QEMU.
Tags: [F] read in code, [G] guess. Addresses are fw 1.31.

## How the stock stack is built

- `PtpPackageBuilder::CreatePtpOperations` (0x40a088ac) allocates one op object per op. `FUN_40a08058` (called by `BuildPtpOperationPackage` 0x40a09658) registers each with `FUN_40a07ee0(holder, opcode, obj, kind)`.
- `kind` is the third value in the table: 0 = no data phase, 1 = host sends data, 2 = camera sends data (data-in).
- Op object layout [F]: +0x04 transaction, +0x18 opcode, +0x1c..+0x2c = P1..P5 (copied by `FUN_4069f564`), +0x30.. = values the check step stores. Vtable: vt[2] Execute, vt[3] check (parameters and vendor-mode test), vt[4] end.
- Data-in ops share one Execute `FUN_40a2aa38` (vt[2]); the op-specific part is vt[5] (builds the data).
- Common start of every Execute: `FUN_4069f478` (response 0x2001), `FUN_4069f4c8` (session test: 0x2003 no session, 0x2004 bad transaction id, 0x2013), `FUN_4069f564` (read P1..P5), then vt[3] check.
- Vendor mode state is the object `PtpCameraModeControl` at 0x4104d4d4 (`FUN_406ad388()`): +0x04 = P4 of 0x9001 (1 if 2), +0x18 = vendor on, +0x1c = bypass flag (P4 == 2), +0x0e/+0x0f/+0x10 = "capture button held" flags, +0x1a = capture counter. Almost every vendor check returns 0x2017 when +0x18 is 0.
- Vendor commands: the DC talks to the camera services through `ExternalCameraOperation` with pairs (group, cmd), helper `FUN_406ad3e8(obj, group, cmd, nIn, inPtr, nOut, outPtr, 0)`. Groups come from `VendorCommandFactory::BuildPackage` (0x4053ac7c): 0/1 System, 4/5 Storage, 9 Play, 0x10/0x11 CpuSystem, 0x13 Sequence, 0x14/0x15 AF, 0x16/0x17 AE, 0x18/0x19 UI, 0x1a/0x1b Accessory, 0x1d ShakeReduction, 0x20/0x21 User, 0x23 Adjust, 0x25 CpuAdjust. The same pairs can be sent from the shell with `SYS_vendor` (0x40a51fb8).
- PTP response codes below use the standard meaning: 0x2001 OK, 0x2006 Parameter Not Supported, 0x2017 Unknown Vendor Code (used for "vendor mode is off"), 0x2019 Device Busy, 0x201D Invalid Parameter, 0x200C Store Full, 0x200E Store Read-Only. 0xA0xx are Pentax codes.

## Op table (all registered ops)

Standard ops are in `FUN_40a08058` too (0x1001..0x101d, 0x9801..0x9805). The vendor ones:

| Op | Name (assert string) | Object ctor | Vtable | Kind | Execute / check | Meaning |
|---|---|---|---|---|---|---|
| 0x9001 | SetPentaxVendorMode | 0x40a23184 | 0x40e1d208 | 0 | 0x40a231c4 / 0x40a23390 | vendor mode on/off [F] |
| 0x9002 | PentaxShutdown | 0x40a23c20 | 0x40e0faa0 | 0 | 0x40a23c48 / 0x40a23d00 | vendor command (0x11,3) with four zeros: power off request [G] |
| 0x9003 | ReceivedPentaxCreatedObject | 0x40a22f1c | 0x40e2a88c | 0 | 0x40a22f44 / 0x40a22fa4 | host tells the camera it got a new object [G]; check only needs vendor on |
| 0x9004 | SetPentaxVendorModeProperties | 0x40a234ac | 0x40e2bd54 | 0 | 0x40a234d4 / 0x40a235dc | P1 0..3, P2 0 or 1 (else 0x201D); calls the file-transfer helper `FUN_40a043b0` [G: transfer-candidate mode] |
| 0x9006 | GetLiveViewFrameData | 0x40a23724 | 0x40e1fb6c | 2 | 0x40a2aa38 / 0x40a2386c | bare JPEG (see usb-live.md) |
| 0x9007 | GetPentaxSubImage | 0x40a238fc | 0x40e18618 | 2 | 0x40a2aa38 / 0x40a23a54 | sub image (thumbnail) of the last shot [G] |
| 0x9008 | GetPentaxMainImage | 0x40a23a8c | 0x40e1affc | 2 | 0x40a2aa38 / 0x40a23be8 | main image of the last shot [G] |
| 0x9009 | SetWarningMessageFlag | 0x40a23e1c | 0x40e219fc | 0 | 0x40a23e4c / 0x40a23ea0 | P1 0 or 1 (else 0x201D) [F] |
| 0x900a | InvokeCameraTask | 0x40a23efc | 0x40e15b98 | 0 | 0x40a23f24 / 0x40a24030 | P1 0..4; for P1 >= 1 P2 must be 0 or 1 (else 0x201D) [F]; what the tasks are is not traced |
| 0x900b | GetTransferCandidateFileInfo | 0x40a24088 | 0x40e2b47c | 2 | 0x40a2aa38 / 0x40a2424c | info of the file offered for transfer (Image Transmitter push) [G] |
| 0x900c | GetCamFileOperationCommand | 0x40a2428c | 0x40e29e78 | 2 | 0x40a2aa38 / 0x40a2436c | command from the camera about a file (transfer, delete) [G] |
| 0x900d | GetTransferFileDataBlock | 0x40a243a4 | 0x40e283f4 | 2 | 0x40a2aa38 / 0x40a244e4 | next data block of the offered file [G] |
| 0x900e | DeleteTransferCandidate | 0x40a24554 | 0x40e26c00 | 0 | 0x40a2457c / 0x40a245d8 | drops the offered file; check is vendor on only [F] |
| 0x900f | GetAllCondition | 0x40a2240c | 0x40e13558 | 2 | 0x40a2aa38 / 0x40a229bc (vt[5] 0x40a22760) | camera state block, see below |
| 0x9011 | InitiatePentaxCapture | 0x40a22a0c | 0x40e219e0 | 0 | 0x40a22e90 / 0x40a22ecc | start capture, see below |
| 0x9012 | TerminatePentaxCapture | 0x40a2362c | 0x40e23f18 | 0 | 0x40a23654 / 0x40a236d8 | release what 0x9011 pressed |
| 0x9013 | ResetPentaxAESetting | 0x40a23d54 | 0x40e1fc10 | 0 | 0x40a23d7c / 0x40a23dc8 | all params must be 0 (else 0x2006) [F]; effect not traced [G: AE reset] |
| 0x9014 | SetLightMeteringMode | 0x40a22fe0 | 0x40e1fc68 | 0 | 0x40a23010 / 0x40a230fc | P1 0 or 1: reads vendor cmd (0x10,0xb), writes (0x10,0xa) if different; 0x2019 on failure [F] |
| 0x9016 | FocusControl | 0x40a24614 | 0x40e0ab94 | 0 | 0x40a24648 / 0x40a24814 | focus drive, see below |
| 0x9017 | FocusControlNew | 0x40a24878 | 0x40e1353c | 0 | 0x40a248ac / 0x40a24910 | focus drive by CC command 0x13, see below |
| 0x9018 | SetCompositionAdjustmentOperation | 0x40a2497c | 0x40e2c740 | 0 | 0x40a249d4 / 0x40a24ba8 | P1 0..6; for P1 0..5 P2 must be non-zero, P1 6 free (else 0x201D) [F]; effect not traced (composition adjustment = sensor-shift, [G]) |
| 0x9019 | SetFlagToKeepAperturePosition | 0x40a24c58 | 0x40e2bd38 | 0 | 0x40a24c8c / 0x40a24d20 | P1 = keep flag (1 = keep), P2/10 = aperture value; see below |
| 0x97ff | PtpGeneralCommand | 0x40a24d74 | 0x40e0fa5c | 0 | 0x40a24d9c / 0x40a24e40 | check is vendor on only; Execute not traced |

Not registered by this table: 0x9005, 0x9010, 0x9015, 0x901a and up, and any 0x92xx. The device-info op list (0x1001 reply) is built from the same table, so no 0x92xx op exists in fw 1.31 [F: the table has no 0x92xx entry]. The `SetDevicePropValue` vendor properties (for example 0xD035 live view on/off) are a switch inside `FUN_40a21c04`, not separate ops.

## 0x9001 SetPentaxVendorMode (handler 0x40a231c4, check 0x40a23390)

| Param | Meaning |
|---|---|
| P1 | must be 0xD [F] |
| P2 | must be the model id 78380 (compared /10 against `*0x412fff14`) [F] |
| P3 | 0 = off, 1 = on [F] (< 2) |
| P4 | < 3 [F]. Stored in `PtpCameraModeControl`+4 (2 is stored as 1 and sets the bypass flag +0x1c). **P4 = 0 selects the simple 0x9011 path; P4 >= 1 selects the full 0x9011 path** [F] |
| P5 | < 2 [F]. P5 = 0 on "on" also sends vendor cmd (0,9) = 2 (`FUN_406ada9c`); P5 = 1 skips it |

- Responses: 0x201D (any check failed), 0x2019 (vendor command failed, or (0,9) failed on "on").
- `kp_usb remote on` already sends (0xD, 78380, on, 0, 0), so it is correct. It leads to the simple 0x9011 path.

## 0x900F GetAllCondition (handler 0x40a22760 via the data-in Execute 0x40a2aa38)

- Check `FUN_40a229bc`: vendor on, else 0x2017. All five parameters must be 0, else 0x2006 [F].
- Services: vendor command (0,8) with 0x8b output words (`FUN_406ad3e8(obj,0,8,0,0,0x8b,buf,0)`), answered by `FUN_40569c94` case 8 -> `FUN_40569b44`. If the command fails: response 0x2019, no data.
- Data phase [F]: after the 12-byte container header comes one u32 = 0x8b (139), then 139 u32 words. Payload 560 bytes (container 572). `./kp usb condition` should print 560 bytes if it strips the header. All values little-endian.
- Raw array from vendor cmd (0,8) is 114 words. The DC then deletes raw word 0x33 (it is moved to final word 126) and so shifts every later word down by one, and writes words 113..138 itself (`FUN_40a22478`). So **final index = raw index for raw <= 0x32, raw - 1 for raw >= 0x34**.

Sections of the final array (sources in `FUN_40569b44`):

| Words | Source | Content |
|---|---|---|
| 0..6 | `FUN_40569838` (System) | [0] DSP state info(2) = camera state code (the 2/3/4 tested by 0x9011) [F]; [1] debug flag bits; [2] packed state bytes; [3] StateInformation 0x28; [4] 0; [5] DSP info 1; [6] DSP info 0x28 |
| 7, 8 | DC (`FUN_40a22760`) | [7] = 1 when `PtpFileService`+0x300 is non-zero, else 0; [8] = that value (pending file transfer) [F] |
| 9..66 | `FUN_4056be04` (UI, 0x3b words, raw 9..67, one removed; UI[k] = final 9+k for k <= 0x29, 8+k after) | shooting settings, see next table |
| 67..88 | `FUN_405637b0` (AE, 0x16 words) | metered/current values, see next table; DC overwrites AE[0] (word 67) and AE[1] (word 68) with (value, 1) in two special camera modes (`FUN_40a22760` +0x10c/+0x110) |
| 89, 90 | `FUN_405641e0` (AF) | returns a count of 2 but writes nothing: reserved [F] |
| 91..99 | `FUN_40565a7c` | 9 words from object 0x28 (`FUN_404e6e0c` ids 0,3,2 packed in word 91 as nibbles, then ids 4,5,8,9,6,10,7,11) [G: drive/AF-point status] |
| 100..107 | `FUN_40562340` (lens) | [100] lens info 0, [101] info 6, [102] info 7, [103] info 0xf, [104] value, [105] = 100 (scale), [106], [107] values from the lens focal-length helpers [G: lens id, focal length range, aperture range] |
| 108..112 | `FUN_405622ac` (strobe) | strobe info 0, 0x11, 0x12, 0x13, 6 [G: flash state, compensation, mode] |
| 113..138 | DC (`FUN_40a22478`, `FUN_40a22444`) | camera-status bytes and flags, see below |

The numeric helpers (`FUN_40735238` and others) turn an index into the tables in the image, so the values are real units:

- Shutter speed is a pair (numerator, denominator) in seconds: index 27 = 30/1, 48 = 6/1, 72 = 7/10, 96 = 1/10, 120 = 1/90, 144 = 1/750 [F, table at 0x40d9eac4 region].
- ISO is a plain number from a table (6, 12, 25, ..., 100, 200, ..., 819200) [F, `FUN_407357b8`].
- Aperture, EV compensation and similar are (value, 10): the value is in tenths and the next word holds the constant 10 [F].

UI section (final word = given index; "G" = meaning guessed from the helper used):

| Word | Source | Likely content |
|---|---|---|
| 9 | `GetUserModeNumber` | user mode number (U1.. slot) [G] |
| 10 | `FUN_4073719c(mode info 3, exp mode)` | a mode-dependent index [G] |
| 11 | table via `FUN_40736f70` | [G] |
| 12 | constant 0x100 | [F] |
| 13, 14 | `FUN_40735238` | **shutter speed (num, den)**; (1, 200) when exposure mode is 0x10 or 0x11 [F pair, G role] |
| 15 | `FUN_40734da0` | **aperture** in tenths [G]; word 16 = 10 |
| 17, 18 | `FUN_40735a20` (info 0x35), 10 | **EV compensation** (value, 10) [G] |
| 19 | info 0x37 | [G] |
| 20, 21 | `FUN_40735cf8` (info 0x5b), 10 | second compensation (value, 10) [G: flash comp] |
| 22 | info 0x5c | [G] |
| 23 | `FUN_4056bb18` | [G] |
| 25 | bit field | bit0 (some DSP flag 0x1b), bit1 (flag 0xc; DC rewrites it from `FUN_4070b7a8`), bit2 (flag 0xf), bit3 (any of these), bits 8, 9, 10, ... up to 30 = assorted state flags [F: bit positions in `FUN_4056be04`, meanings not traced] |
| 26 | ISO table value (info 0x2f, ...) | **ISO** [G] |
| 27, 28 | ISO via props 0x6b / 0x6c | auto-ISO upper/lower limits [G] |
| 29 | prop 0x32 | raw exposure index [G] |
| 30, 31 | table by word 29 | [G] |
| 32 | prop 0xd2 | DC adds prop 0xd4 << 16 [F] |
| 36 | `FUN_40730a34(0xff)` item | DC overwrites with 0xc in one mode (`+0x90`) [F] |
| 40 | prop 0xe5 | [G] |
| 41, 42 | mode info 0x53, 0x4c | [G] |
| 45 | exposure-mode byte (info 0) | **shooting mode id** (0x10, 0x11 are special modes; 0xd, 0xe, 0xf, 8, 9, 0xb, 0xc also tested). DC overwrites it with 0x13, 0x14 or 0x15 depending on the mode (`+0xb4`) [F that it is info 0; names G] |
| 43, 44 | mode info 0x55, prop 0x2e2 | [G] |
| 46..50 | mode info 1, 2, 4, 5, 10 | [G] |
| 51 | `FUN_4071cfa8` (0x18) | [G] |
| 52 | strobe info 0x11 via table | [G] |
| 53, 54 | `FUN_4056bb18(local_28)`, mode info 0x52 | [G] |
| 55 | auto-horizon state 0..3 | [F mapping of 1..4 to 0..3] |
| 56, 57 | info 0x51/0x69, 0x31 | [G] |
| 59.. | props 0x172, 0x18f, 0x184, WB temperature table, ... | white balance / colour settings [G] |

The words that were not listed in a row are filled by `FUN_4056be04` too (see its `param_2[k] = ...` list); the table above only names the ones with a clear role. **Not found in this block: battery level, focus position, free shots left.** The only candidates are the DC words 113..138 and the lens/strobe sections, and none of them reads the battery service [F: no battery call in `FUN_40a22478`, `FUN_40a22444`, `FUN_40569b44` and its sub-functions listed above].

AE section (final words 67..88, AE[j] = word 67 + j):

| AE | Source | Likely content |
|---|---|---|
| 0, 1 | `FUN_40735238` | **current shutter speed (num, den)** [F pair] |
| 2, 3 | `FUN_40734da0`, 10 | **current aperture** (tenths, 10) [G] |
| 4, 5 | `FUN_40735a20`, 10 | EV compensation (tenths, 10) [G] |
| 6, 7 | `FUN_40735a60`, 10 | second compensation [G] |
| 8, 9 | `FUN_40735238` (info 0x1d) | second shutter pair (limit or auto-ISO speed) [G] |
| 10 | `FUN_407357b8` | **ISO** [G] |
| 11 | info 0x19 | [G] |
| 12 | bit field (bits 1, 2, 3, 4, 7, 8, 9) | AE state flags [F bits] |
| 13 | info 0x1f | [G] |
| 14, 15 | `FUN_40734cb0`, 10 | aperture limit (tenths, 10) [G] |
| 16, 17 | `FUN_40734f5c`, 10 | [G] |
| 18, 19 | info 0x18, 0 | [G] |
| 20, 21 | `FUN_40735a20` (info 8), 10 | [G] |

DC words 113..138 (all written by `FUN_40a22478`, `FUN_40a22444`; byte offsets in brackets):

| Word | Content |
|---|---|
| 113 [0x1c4], 114 [0x1c8] | two 32-bit values from the camera-status object (`FUN_40a15080`) |
| 115..122 [0x1cc..0x1e8] | one byte each from the status object (eight values) |
| 123 [0x1ec] | bits: 0..1 = state flags, bit2 = flag, bit3 = lens/AF related `FUN_406ae394` |
| 124 [0x1f0] | `FUN_409ec140` when a file is pending, else 0 |
| 125 [0x1f4] | bit field of eight status flags (bit5 = `FUN_406ae2f0` DSP info 3, bit6 = mode check, bit7 = `FUN_4071be0c`) |
| 126 [0x1f8] | the old raw word 0x33 |
| 127 [0x1fc] | 0 |
| 128..130 | `FUN_407128ec`, `FUN_4070b300`, prop 0xd2 |
| 131..138 | pairs of (value, mask) for lens corrections: `FUN_4071c018`, `FUN_407156dc`/`FUN_40715698`, `FUN_407157d0`, `FUN_4071583c`, `FUN_40715890`; mask words 0x10, 0x8 or 0 |

Rows with a loose role above are the honest limit of this pass. To pin the roles down, capture one real `condition` dump per setting (change one dial, diff the words). This is a safe read-only op.

## 0x9011 InitiatePentaxCapture (Execute 0x40a22e90, check 0x40a22ecc)

Check [F]: P1 < 4, P2 < 4, P3 < 2, P4 < 4, else 0x201D. (P5 unused.) Execute picks the path from `PtpCameraModeControl`+4 (= P4 of 0x9001).

**Simple path (+4 == 0, `FUN_40a22d20`) [F].** Only P2 is used.
1. Read vendor cmd (0,1) (three words). Let `s` = top byte of word 0.
2. If bit 16 of word 1 is set, answer 0x2019. If `s` is 2 or 4: send (0x10,0x14) with two words from a table at 0x40a22f18. Otherwise, if the busy test `FUN_406f0974` is non-zero answer 0x2019, else send (0,9) = 2.
3. Send vendor cmd (0x10,5) with one word = P2. Failure answers 0xA001. Success increments the capture counter (+0x1a).

So in the simple path (0x10,5) is the shutter-release command and P2 is its argument [G: the argument is probably the AF/no-AF or the release mode]. P1, P3, P4 are checked but not used.

**Full path (+4 != 0, `FUN_40a22aac`) [F].** Needs vendor on (0x2017). `FUN_40a22a34` maps the store state to 0x200C (full) or 0x200E (read-only) before anything else.
- P4 is two flag bits: bit0 -> flag `a`, bit1 -> flag `b`.
- P2 = 2: "button emulation". P1 picks the action:

| P1 | Call | Effect |
|---|---|---|
| 0 | `FUN_406ad4fc(b)` | clears +0x0e, +0x0f; ReleaseService request 0x10 (event 0x8006f) |
| 1 | `FUN_406ad510(b)` | sets +0x0e; ReleaseService request 0x11 (event 0x80073) |
| 2 | `FUN_406ad53c` | sets +0x0f, clears +0x0e; request 0x10 |
| 3 | `FUN_406ad570(b)` | sets +0x10; CameraControl command 9 (no params) |

  Failure answers 0xA001. [G] 0 and 1 are the two stages of the release (half press / full press), 2 is a variant that sets the +0x0f flag, 3 is a separate action (CC command 9).
- P2 = 0, 1 or 3: the older flow: `FUN_406ada20` (state byte +8), `FUN_406adebc`, then `FUN_406ad5d8` or `FUN_406ad5ac` (CC command 5 with params 0x30, 0x30, +0xa, +0xc: the AF/shutter pair stored by the earlier call). Answers 0xA004 when it cannot start.
- P3 is checked (< 2) but not read in either path.
- Other answers: 0x2019 when the state word says busy, 0x2001 otherwise (the capture itself runs on after the response, the host then waits for an event or polls).

## 0x9012 TerminatePentaxCapture (Execute 0x40a23654, check 0x40a236d8)

- Check: vendor on (0x2017), P1 < 4 (0x201D). P2..P5 unused [F].
- P1 = 0: nothing. P1 = 1: clears +0x0e, ReleaseService request 0xe (`FUN_406ad520`). P1 = 2: clears +0x0f, request 0xf (`FUN_406ad554`, then 100 ms). P1 = 3: clears +0x10, CC command 10 (`FUN_406ad580`) [F].
- It always answers 0x2001 (no return code from the helpers).
- Pairing [G]: Initiate P1 0/1 are released by Terminate P1 1, Initiate P1 2 by Terminate P1 2, Initiate P1 3 by Terminate P1 3.

## 0x9016 FocusControl (Execute 0x40a24648, check 0x40a24814)

| Param | Meaning |
|---|---|
| P1 | step count, must be non-zero (0 -> 0x201D) [F]. Stored at +0x30 |
| P2 | direction: 0 = negative (the Execute negates the count), any other value = positive [F]. Not range checked. Stored at +0x34 |
| P3..P5 | unused [F] |

- Responses: 0x2017 when vendor mode is off, 0x201D when P1 = 0. Otherwise always 0x2001: the Execute does not report whether the drive moved [F].
- Execute: the lens-info bit (`FUN_406c8594`: `LensInformationService` info 3, bit 0) picks the route [F]:
  - Bit set (the lens takes drive commands itself) [G]: lens command 0x8900 via `FUN_4090a4b0`, with the 16-bit big-endian value `steps` (bit 0x8000 set for the negative direction). Only sent when a lens is attached (lens info 1 == 8).
  - Bit clear: vendor commands. First read (0x11,0x27) (one word `m`). If `m` == 0: send (0x11,0x26) = 1, then (0x15,2) with the signed step count, then (0x11,0x26) = 0. If `m` != 0: send (0x14,2) with the signed step count. Result words are discarded.
  - (0x14/0x15, 2) is handled by `FUN_40564398` case 2 (AF vendor handler). If the camera is in live view (DSP info 0x2c) it calls the contrast-AF service `FUN_405cf6a4(steps)`. Otherwise it calls the test-instruction service `FUN_405fd3ec(steps)`, which sends AF-motor command 0x8502 with `steps << 16` [F]. The AF handler first needs the DSP state to be 2 or 3 (else vendor error 0x84).
- Units: raw drive steps of the lens/AF motor, signed [F]. No limit is checked in the PTP layer; the lens end stops are the limit [G].

## 0x9017 FocusControlNew (Execute 0x40a248ac, check 0x40a24910)

- P1 must be non-zero (0x201D), vendor on (0x2017). P2..P5 unused [F].
- Execute: CameraControl command 0x13 with one parameter = P1 (`FUN_40a0c158`), waits up to 10 s, returns the first output byte. If that byte is 1 the response is 0xA00C, else 0x2001 [F].
- So P1 is not a signed step count like 0x9016. It is a target or mode value for CC command 0x13 [G: probably a focus position or an AF-drive request]. The CC command 0x13 handler was not traced.

## 0x9019 SetFlagToKeepAperturePosition (Execute 0x40a24c8c, check 0x40a24d20)

- P1 -> flag at +0x30, P2 -> P2/10 at +0x34, vendor on required [F].
- Execute: clears the keep flag (`SomeService`+0xb2), waits 100 ms, if P2/10 != 0 sets the aperture through CC command 7 (`FUN_406ada38`, value looked up by `FUN_40a15370`), waits 500 ms, then sets the flag to (P1 == 1) [F].

## Dead ends and not checked

- The group/command handlers for (0x11,0x26), (0x11,0x27), (0x10,5), (0x10,0x14), (0x11,3) were not found. `FUN_40565b8c` is a CpuSystem dispatcher but has no case 5, 0x26 or 0x27, so they are in the sibling dispatcher of the other vtable. So the real effect of the 0x9011 simple path is inferred from the call order only.
- The ReleaseService event codes (0x8006b..0x80073, 0x80023, DAT_40354da0) were not named.
- The meaning of 0x9007/0x9008/0x900b..0x900d data layouts and 0x97ff Execute were not read.
- No 0x92xx ops exist in the registration table; I did not search for ops that other modules register later through `FUN_40a07ee0` (the agent's 0x9F00.. ops are one such case).

## kp_usb changes suggested

1. `remote on`: keep (0xD, 78380, 1, 0, 0). For tethered shooting use P4 = 1 instead (`(0xD, 78380, 1, 1, 0)`) so that 0x9011 takes the full path with P1..P4 meaning something. With P4 = 0 only P2 is used.
2. `shoot --tether`, simple path (works with the current `remote on`): `InitiatePentaxCapture (0, 0, 0, 0)`; P1 is ignored there, so the current `(1, 0)` is fine, but the real argument is P2 (try 0, then 1 if AF is wanted). The first call can answer 0x2019 (busy) or 0xA001. Do not send 0x9012 afterwards on this path.
3. `shoot --tether`, full path: with 0x9001 P4 = 1: `Initiate (P1=0, P2=2, P3=0, P4=0)` = press, then `Terminate (P1=1)`; if the camera needs a two-stage release use `Initiate (1, 2, 0, 0)` then `Terminate (1)`. Always send `Terminate` in a `finally` so the +0x0e flag is cleared. Catch 0xA001 and 0xA004 and 0x200C/0x200E and print them by name. [G on which P1 is full press; test with the camera in vendor mode.]
4. `focus STEPS`: keep `FocusControl(abs(steps), 1 if steps >= 0 else 0)`. This matches the code (P1 count, P2 direction, 0 = negative). Add: refuse STEPS == 0 (the camera answers 0x201D), print 0x2017 as "remote on first". Units are raw lens-motor steps with no limit check, so start with small values (for example 10) and read the position through `condition` afterwards.
5. Do not use `focus` with `FocusControlNew` for relative steps: 0x9017 takes one parameter handled by CC command 0x13 and answers 0xA00C when that fails. Keep it out of `kp_usb` until command 0x13 is traced.
6. `condition`: strip the 12-byte container header, then parse `u32 count (0x8b)` followed by 139 words; print words by index. Names to add first (the clear ones): word 0 camera state, word 13/14 shutter (num, den), word 45 shooting mode id, word 26 ISO, words 67..68 shutter (num, den), word 69 aperture in tenths (word 70 = 10). Mark the rest "unknown" until a diff of dumps confirms them. Battery is not in this block.
7. Add 0x9014 (SetLightMeteringMode, P1 0/1) and 0x9019 (aperture keep, P1 flag, P2 = aperture x10) to `OP` only if wanted; they are simple and checked. All of the ops above need vendor mode on first (else 0x2017).

## QEMU evaluation of 0x9001 / 0x9011 / 0x9012 / 0x9008 (2026-11-29)

Tested in QEMU over the emulator hostlink (`tests/test_qemu_ptp_capture.py`, `mode=icount`, `lens=kaf`; note the hostlink responder-reset artifact from `docs/lv-jpeg.md` where `VMODE+0x18` is poked back to 1 before vendor ops):

- **Vendor mode (`0x9001`) side effects on LCD and physical keys `[QEMU]`:**
  - `0x9001(0xD, 78380, 1, P4, P5)` (tested for `P4=0`/`P4=1`, `P5=0`/`P5=1`) immediately switches the camera to **GUI mode 0**, `DspState[0] = 1` (non-shooting), `ReleaseService +0x39 = 0` (`CaptureProcessService` stopped). The rear LCD goes blank and physical `MENU` / `INFO` keys do nothing.
  - Turning vendor mode off (`0x9001(0xD, 78380, 0, ...)`) **leaves the camera stuck in GUI mode 0** with `MENU`/`INFO` dead until `shell camctl_setcammode 0` explicitly restores GUI mode 1 (after which `MENU` opens mode 74 again).
- **Simple path (`0x9001` `P4=0`, `0x9011` -> `FUN_40a22d20` -> vendor cmd `(0x10, 5)` -> `CaptureCommandListener::OnRelease` `0x409a7494`) `[QEMU]` `[code]`:**
  - From stock vendor mode (`gui=0`, `DspState[0]=1`): `0x9011(0, 0, 0, 0)` and `0x9011(0, 1, 0, 0)` answer `0x2001` but **do not shoot** (`FUN_40565b8c` case 5 requires `DspState[0] == 2`).
  - From Remote LV (`0xD035=1`, `gui=14`): `0x9011(0, 0, 0, 0)` answers `0x2001`, drops back to `gui=0`, and **does not shoot**.
  - From PowerHold OFF (`PH ON->OFF.` in `gui=0`): answers `0x2001`, does not wake PowerHold (`State[0] & 0x80` stays 0), and **does not shoot**.
- **Full path (`0x9001` `P4=1`, `0x9011` -> `FUN_40a22aac` -> `CaptureCommandListener::OnNotifyWlanCommand` `0x409a9df8` -> `ReleaseService` `0x10`/`0x11` -> `ReleaseCheckService` EventFlag `0x200`) `[QEMU]` `[code]`:**
  - From stock vendor mode (`gui=0`): `0x9011(0, 2, 0, 0)` + `0x9012(1)` calls `OnNotifyWlanCommand` (`0x2001`) but **does not shoot** because `ReleaseService +0x39 == 0` in mode 0.
  - From PowerHold OFF (`PH ON->OFF.` in `gui=0`): `0x9011(0, 2, 0, 0)` **does wake PowerHold** (`PH OFF->ON.` via `ReleaseCheckService::FUN_40460698(1)`), clearing `cc_inhibit`, but still **does not shoot** while stuck in `gui=0` (`+0x39 == 0`).
  - From forced status screen (`shell camctl_setcammode 0` -> `gui=1`, `DspState[0]=2`, `Rel+0x39=1` while vendor mode stays on): `0x9011(0, 2, 0, 0)` + `0x9012(1)` **shoots** and creates `IMGP*.JPG`.
  - From Remote LV (`0xD035=1`, `gui=14`): `0x9011(0, 2, 0, 0)` + `0x9012(1)` **shoots** (`New Mode Id 259 -> 7 -> 14`, creates `IMGP*.JPG`), though QEMU logs `Assertion failed : ' LastCommand_StandbyExposure==false ' at AeSensorControl.cpp:188` and `LiveviewApertureControl Error 2`, and LCD/physical keys remain dead.
- **Image retrieval (`0x9008 GetPentaxMainImage` / `0x9007 GetPentaxSubImage`) `[QEMU]` `[code]`:**
  - `FUN_40a23bc8` takes `P1` = PTP object handle (from `0x1007 GetObjectHandles`), resolved via `FUN_409ec40c` (`PtpFileService::GetImageContentsReadInformation`, stream index 2 = main image).
  - For folder handles (e.g. `0x4004000`, `0x4190000`), `0x9008` returns `0x2009` (Invalid Object Handle).
  - For captured image handles (`0x8190001`, `0x8194002`, `0x8198003`), **`0x9008` returns `0x2001` with the full EXIF JPEG** (`828,642 B`, header `ff d8 ff e1`) and **`0x9007` returns `0x2001` with the sub-image preview** (`47,839 B`).
- **Decision for Prism Studio:** Keep key emulation (`KPHB_CMD`) + `KPHB_PEEK` readiness polling (`docs/kp-shots.md`) instead of switching to `0x9011`. `0x9011` requires `0x9001` vendor mode, which blanks the LCD, disables physical keys/MENU/INFO, leaves the camera stuck in mode 0 on exit, breaks lever Live View (mode 3), and does not even shoot in mode 0 without either Remote LV (mode 14) or an injected `camctl_setcammode 0`.
