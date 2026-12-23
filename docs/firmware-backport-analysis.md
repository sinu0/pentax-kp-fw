# Newer Pentax Firmware Analysis & Backport Feasibility for Pentax KP (fw 1.31)

Date: 2026-11-26  
Worktree / branch: `.worktrees/fw-backport` (`fw-backport`)

## 1. Executive Summary

We downloaded, unpacked, and binary-analyzed the latest official Ricoh Imaging firmwares across the modern Pentax DSLR lineup and compared them against **Pentax KP v1.31 (`KB581`)**:

1. **PENTAX K-3 Mark III v2.20** (`fwdc233b.bin`, `KB582` / `KB622` Monochrome, Oct 2024) — newest flagship APS-C DSLR.
2. **PENTAX K-1 Mark II v2.51** (`fwdc240b.bin`, `KB597`, Dec 2025) — full-frame DSLR still actively receiving K-3 Mark III software backports from Ricoh.
3. **PENTAX KF v1.33** (`fwdc245b.bin`, `KB619`, Dec 2025) — newest APS-C DSLR built on the exact same M-7M platform as the KP.

### The Core Discovery

- **K-3 Mark III (`KB582`)** moved to a new SoC (**Socionext Milbeaut SC2000A / M10V**: quad Cortex-A7 + Cortex-M0 supervisor + DSP) and a rewritten AMP dual-OS firmware (**T-Kernel 1.00.01 + embedded Linux `rom1fs`**). Direct binary code reuse from K-3 Mark III into KP is **not possible** (~20% C++ source-file name overlap, 0.21% raw binary overlap).
- **HOWEVER**, **K-3 Mark III's update file (`fwdc233b.bin`) uses the exact same unencrypted RELC LZ compression as KP (`tools/pfw.py`)**, so we unpacked all **75.04 MB** (`0x4b09ef4` B) cleanly into its 15 sections (`RTOS`, `LINUX`, `INITFS`, `DSP`, `M0`, `CPU`, `SRIC`, `SHELLCMD`, etc.) and audited its full feature set.
- **AND MOST IMPORTANTLY — the "Rosetta Stone" discovery**: **K-1 Mark II v2.51** and **KF v1.33** run the **exact same Milbeaut M-7M SoC (dual Cortex-A9), REALOS/ARM RTOS, Renesas RX113 sub-CPU, Marvell 88W8801 Wi-Fi driver, and 91%–95% identical C++ codebase as Pentax KP!** And through late 2025, **Ricoh already backported almost every major K-3 Mark III software feature onto M-7M REALOS** inside K-1 Mark II v2.51 and KF v1.33:
  - **6 new Custom Image profiles** (`SATOBI`, `KATEN`, `KYUSHU`, `FUYUNO`, `HARUBENI`, `Gold`) — with **100% identical M-7M ISP tuning struct strides** to KP (`ImageTuningService`).
  - **Astrotracer Type 2 & Type 3** (GPS-less optical star tracking using a pre-capture exposure + existing 5-axis SR).
  - **Grad ND Shooting** (two-shot Bayer-level composite).
  - **Astrophoto Assist** (`Star AF` via software FWHM calculation, `Remote Fine Focus`, and `AstroPhoto` post-processing) — already compiled for M-7M REALOS inside K-1 Mark II v2.51!
  - **Focus Limiter** (software pulse-range clamping) and **2021–2025 lens database updates**.

Because the KP already has a working **zero-flash RAM loader (`C:\script\startup.ttl` + `.kphb` apps + live MMU RW patcher + USB PTP agent + KP Studio)**, a large fraction of these features can be brought to the KP **without ever flashing NAND**.

---

## 2. Firmware Format & Architectural Comparison

| Property | **PENTAX KP v1.31** | **PENTAX KF v1.33** | **PENTAX K-1 Mark II v2.51** | **PENTAX K-3 Mark III v2.20** |
|---|---|---|---|---|
| File / Project ID | `fwdc232b.bin` / `KB581` (`0x245`) | `fwdc245b.bin` / `KB619` (`0x26b`) | `fwdc240b.bin` / `KB597` (`0x255`) | `fwdc233b.bin` / `KB582` (`0x246`, Mono `0x26e`) |
| Release Date | 2021-06 | 2025-12-05 | 2025-12-05 | 2024-10-30 |
| Update File Size | `0x1201610` (18.88 MB) | `0x1201610` (18.88 MB) | `0x1201610` (18.88 MB) | `0x217af9c` (35.11 MB) |
| Compression | RELC LZ (`pfw.py`) | RELC LZ (`pfw.py`) | RELC LZ (`pfw.py`) | RELC LZ (`pfw.py` at `0x80`, 100% compatible) |
| Main SoC | Milbeaut **M-7M** (Dual Cortex-A9) | Milbeaut **M-7M** (Dual Cortex-A9) | Milbeaut **M-7M** (Dual Cortex-A9) | Milbeaut **SC2000A / M10V** (Quad Cortex-A7 + M0 + DSP) |
| Main OS | **REALOS/ARM** (iTRON) | **REALOS/ARM** (iTRON) | **REALOS/ARM** (iTRON) | **AMP: T-Kernel 1.00.01 + Linux (`rom1fs`)** |
| Sub-CPU (Power/IO) | Renesas **RX113** (`0x20000` B) | Integrated / shared | Renesas **RX113** (`0x20000` B) | Renesas **RX113** (`KB582CPU`, `0x20000` B) |
| SR MCU Firmware | `A:\KB581s.bin` (`0xc000` B) | `A:\kb619s.bin` (`0xc000` B) | `A:\KB597s.bin` (`0xc000` B) | `SRIC` (`0x1e000` B, ARM Cortex-M) |
| Wi-Fi / BT Stack | Marvell 88W8801 (`iTRON AP v0101`) | Marvell 88W8801 (`iTRON AP v0101`) | Marvell 88W8801 (`iTRON AP v0101`) | Linux-hosted Wi-Fi + BLE |
| C++ Source Files | 1,080 | 1,024 | 1,103 | 1,363 (`RTOS.bin`) |
| **Source Overlap w/ KP** | 100% (baseline) | **91.3%** (986 / 1,080) | **94.8%** (1,024 / 1,080) | **24.6%** (266 / 1,080) |
| Debug Shell Commands | 337 DC + 80 CC | 306 DC + 104 CC (286 DC shared) | 346 DC + 79 CC (296 DC shared) | 958 `SHELLCMD` (93 shared names) |

### K-3 Mark III Container Layout (`fwdc233b.bin`)

Verified by `tools/fw_compare.py unpack-k3iii`:
- `0x0000..0x007f`: 128-byte header (`PENTAX\0K-3 Mark III\0RICOH IMAGING COMPANY, LTD.\0`, project `0x246`, EXIF ID `0x13254`, build timestamp `2024/10/08 15:31:16 JST`, magic `0x02460246 0xa55a5aa5`).
- `0x0080..0x217ae83`: Single RELC LZ stream (`0x0217ae04` B packed → `0x04b09ef4` B = 75.04 MB unpacked).
- Unpacked payload is a sequence of 16-byte TLV headers (`char tag[8]; u16 f1, f2; u32 len;`):
  - `BOOTPARA` (72 B, Cortex-M0 vector `0x3FFE0300`), `DRAMPARA` (556 B), `PARTPARA` (516 B)
  - `M0` (92 KiB, Cortex-M0 supervisor Thumb code), `BOOT` (21 KiB, ARM bootloader)
  - `RTOS` (25.48 MB, T-Kernel 1.00.01 + C++ camera app)
  - `DSP` (4.00 MB, Milbeaut ISP/AI DSP firmware)
  - `LINUX` (3.06 MB, ARM Linux kernel) + `INITFS` (14.45 MB, `rom1fs` root filesystem)
  - `SRIC` (120 KiB, Cortex-M SR controller), `CPU` (128 KiB, RX113 sub-CPU)
  - `SHELLCMD` (61 KiB, 958 shell command name→address mappings)
  - `ICONBIN` (26.22 MB), `FDRVPARA` (36 B), `RES` (36 B) + `LELR` language/resource payload.
- `0x217ae84..EOF`: Compatibility table listing both `K-3 Mark III` (`0x246`) and `K-3 Mark III Monochrome` (`0x26e`) + footer (`0x02460246 0xa55a5aa5`, count `2`, packed size, unpacked size, checksum).

---

## 3. Binary-Proven Structural Similarities (KP vs KF / K-1 II)

### 3.1 `ImageTuningService` (Custom Image ISP Tables) — 100% Struct-Compatible

Comparing the 33 table-pointer literals in `ImageTuningService::Initialize` across all three M-7M cameras (`KP @ 0x4032485c`, `KF @ 0x40323c54`, `K-1 II @ 0x4022a0c4`) proves **byte-for-byte identical table struct sizes**:

| ISP Block Table | KP v1.31 (13 modes) | KF v1.33 (18 modes) | K-1 II v2.51 (18 modes) | Stride / Match |
|---|---|---|---|---|
| `ColorLpf` (`[18]-[0]`) | `0x08` | `0x08` | `0x08` | Identical |
| **`ColorMatrix` (`[16]-[1]`)** | **`0x2c0`** (11 × `0x40`) | **`0x440`** (17 × `0x40`) | **`0x440`** (17 × `0x40`) | **Exact `0x40` B/mode; +6 new modes!** |
| `ColorMatrix` Set3-Set2 (`[19]-[16]`) | `0x40` | `0x40` | `0x40` | Identical |
| `MultiAxial` Set3-Set2 (`[22]-[17]`) | `0x84` | `0x84` | `0x84` | Identical |
| `MultiAxial` Table (`[17]-[4]`) | `0x318` | `0x318` | `0x318` | Identical |
| `LumaNr` (`[20]-[2]`) | `0x70` | `0x70` | `0x70` | Identical |
| `ToneControl` / `Gamma` / `YCbCrOp` | `0x08` each | `0x08` each | `0x08` each | Identical |
| `SuppreLite` (`[32]-[14]`) | `0x18` | `0x18` | `0x18` | Identical |

**Why this matters:** Pentax KF has the same **Milbeaut M-7M ISP** and **24 MP APS-C Sony sensor family** as Pentax KP. The six new Custom Image looks (`SATOBI`, `HARUBENI`, `KATEN`, `KYUSHU`, `FUYUNO`, `Gold`) are stored in the exact same `0x40`-byte `ColorMatrix` / `ToneControl` / `Gamma` / `MultiAxial` parameter layout that KP's `ImageTuningService` already reads.

### 3.2 AstroTracer Engine Already Present in KP

In KP v1.31:
- `FUN_400cf5b0` (CC image) runs a 1 Hz timer loop (`Call AstroTracer->Orbit_calc() Time %4d`) calling `FUN_400d04fc` (`Orbit_calc`), which calculates three `int16` SR sensor-shift targets `(x, y, roll)` and transmits them to the SR MCU (`KB581s.bin`, same `0xc000`-byte family as `KB597s.bin` and `kb619s.bin`).
- KP therefore **already has full 5-axis SR continuous star-tracking hardware & firmware plumbing** — it only lacks the Type 2 (half-speed) scale factor and Type 3 (optical pre-capture star-vector estimation) software front-end present in K-1 II v2.51 (`CAP_AstroType3`, `SetupAstroTracerType3PreCaptureExposure`, `AstroTracerDataHelper.cpp`).

### 3.3 Bayer Multi-Exposure & Hardware Overlay Primitives Already Present in KP

- **Grad ND Shooting**: KP already has `BayerOperationPipeService::MultiExpBlend` (`0x403a99c0`) and full RAW Bayer buffer management (`CaptureProcessService`), matching K-1 II's `BPS_GradNdBayer` / `GradNdCommonProcess`.
- **Fx Button Customization**: KP already has `GuiSwitchState::SwitchFunctionFx1/2/3` (`0x40652498`, `0x4065229c`, `0x406520d0`) and `GetLongPushState`, which can be extended to support K-3 III's `"While Pressed"` momentary overrides.
- **Crop & Orientation**: KP already has `ImageResolutionTranslator::GetResolution` (`0x405074b4`), `CaptureAssociatedDataHelper::TransCropModeToAspectRatio` (`0x40712ad8`), and `AutoHorizontalInformationService` (`*(FUN_4073c05c() + 0x20)`, byte `+4 & 7` = orientation `1/2/3/4`) needed for `AF Point for H/V Comp` and extra crop ratios.

### 3.4 2021–2025 Lens AF & Wobbling Table Binary Diff (KP v1.31 vs KF v1.33 vs K-1 II v2.51)

Binary comparison of the three `ContrastAfLensInfo` / `Wobbling` tables across all three M-7M firmwares:
- **`caf_tbl1`** (KP `0x40aaa6f4`, 9 rows; KF `0x409e2fa0`, 9 rows; K-1 II `0x40a56614`, 10 rows): **KP v1.31 and KF v1.33 (Dec 2025) are 100% byte-identical**. K-1 II v2.51 added 1 row: `(8, 226, 65534, 65535)` (`HD PENTAX-DA* 11-18mm F2.8`).
- **`caf_tbl2`** (KP `0x40aaa73c`, 5 rows; KF `0x409e2fe8`, 5 rows): **100% byte-identical** between KP v1.31 and KF v1.33.
- **`wobble`** (KP `0x40aaa90c`, 8 rows; KF `0x409e31b8`, 8 rows; K-1 II `0x40a56864`, 8 rows): **100% byte-identical** across all three cameras (KP, KF v1.33, K-1 II v2.51).
- Consequently, post-2017 PLM/SDM/DC lenses use KP's generic pulse-lens ROM path and default CAF pulse period (`1250 us` at `0x406ca02c`/`0x406ca0d4`), which is already user-tunable via our existing `movie_af_speed` and `lv_af_speed` runtime mods — no table replacement is needed for KF v1.33 parity!

---

## 4. Backport Feasibility Matrix for Pentax KP

Effort scale (for zero-flash `.kphb` app / RAM patcher unless noted):  
**S** = hours / small patch or tiny `.kphb` app; **M** = days / self-contained `.kphb` module or RAM hook; **L** = weeks / significant algorithm port or UI integration; **N/A** = hardware-blocked.

### Tier 1 — Best Value / Highest Feasibility (Start Here!)

| # | Feature | Origin | Effort | Risk | Delivery Path on KP | Technical Notes |
|---|---|---|---|---|---|---|
| **1** | **6 New Custom Images (`SATOBI`, `KATEN`, `KYUSHU`, `FUYUNO`, `HARUBENI`, `Gold`) — unlocked for ALL lenses** | K-3 III → KF v1.33 / K-1 II v2.51 | **S–M** | Low | `.kphb` RAM patcher (swap tables on `ImageTuningService` or override an unused slot like `Radiant`/`Muted`) | Struct layouts in KF v1.33 match KP 1:1 (`0x40` B `ColorMatrix` + `ToneControl`/`Gamma`/`MultiAxial`). Zero Ricoh Limited-lens restriction! |
| **2** | **Remote Fine Focus (micro-step lens motor over USB / IR)** | K-3 III v2.20 / K-1 II v2.51 (`VIEW_FineFocus`) | **S** | Low | KP USB Agent (`agent.c`) + KP Studio button (`-10 / -1 / +1 / +10` pulses) | K-1 II implements this as `[IPSC] lFineFocusDirection:%d lFineFocusTimes:%d`. KP already exposes Contrast AF lens drive commands (`CAF_FocusMoveTest` / `AfMotor`). |
| **3** | **USER Mode BOX (unlimited named presets on SD card)** | K-3 III v2.00 | **S** | Low | `.kphb` launcher app + KP Studio | KP's entire setting table (`0x000..0x2F7`) is already read/written safely with bounds checks and journaling in `kp_usb.py` & `agent.c`. Save/load named `.INI` banks to `C:\KPHB\USERBOX\`. |
| **4** | **Focus Limiter for ALL AF Lenses** | K-3 III v1.70 / K-1 II v2.10 / KF v1.20 | **M** | Low | `.kphb` RAM hook on `ContrastAfService` & `AfMotor` | Ricoh artificially restricts Focus Limiter to 2 macro lenses (DFA 100 AW, DA 35 Ltd). Clamping target pulse range `[min_pulse, max_pulse]` in software works on **any** AF lens. |
| **5** | **Live View Star FWHM Readout + Star AF (Astrophoto Assist)** | K-3 III v2.20 / K-1 II v2.51 (`AstroCalcFwhm`, `SAF_*`, `VIEW_Fwhm`) | **M** | Low | `.kphb` app (OSD overlay + auto-step loop) & KP Studio | Pure software: grab LV Y-plane (`KPHB_FRAME` or internal LV buffer), detect brightest star in ROI, compute 2D Gaussian/half-max FWHM, sweep lens motor via `CAF` to minimum FWHM! No paid activation key needed. |
| **6** | **Fx Button "While Pressed" Momentary Overrides** | K-3 III v2.10 | **M** | Low | `.kphb` RAM hook on `GuiSwitchState::SwitchFunctionFx1/2/3` (`0x40652498..`) | Detect press vs release in `SwitchFunctionFxN`: save setting on press (e.g., Preset Tv/Av/Sv, AA Filter Sim, AE Metering, RAW+, Crop, SR), restore on release. |
| **7** | **Custom Image Tone Curve Live Display** | K-3 III v1.31 (`ToneCurveView`) | **S–M** | Low | `.kphb` OSD overlay or KP Studio panel | Read active `ToneControlService` (`0x4032c578`) and `GammaService` (`0x4032db58`) LUTs directly from RAM and render the curve live. |

### Tier 2 — High Value, Deeper Engineering (All Possible on KP Hardware!)

| # | Feature | Origin | Effort | Risk | Delivery Path on KP | Technical Notes |
|---|---|---|---|---|---|---|
| **8** | **Astrotracer Type 2 (Half-Speed Starscapes)** | K-3 III / K-1 II v2.40 / KF v1.33 | **S–M** | Low | `.kphb` RAM patch on `Orbit_calc` (`0x400d04fc`) | Scales the `(x, y, roll)` star-tracking rate by 0.5× (still uses O-GPS1). Minimal patch inside `FUN_400d04fc`. |
| **9** | **Astrotracer Type 3 (GPS-less Optical Star Tracking!)** | K-3 III v1.41 / K-1 II v2.40 (`CAP_AstroType3`) | **L** | Medium | `.kphb` app + RAM hook into `AstroTracer` / `Orbit_calc` | Zero GPS hardware needed! Take 1 short pre-exposure (or two quick frames), centroid stars in software to measure `(dx, dy, dtheta)/dt`, and feed the synthetic velocity vector into KP's existing `FUN_400d04fc` → `KB581s.bin` SR trajectory loop. K-1 II v2.51 provides a complete M-7M reference implementation. |
| **10** | **Grad ND Shooting (2-Shot Software Bayer Composite)** | K-3 III v2.00 / K-1 II v2.00 (`GradNd*`) | **L** | Medium | `.kphb` app (2 captures + Bayer gradient blend → DNG/JPEG) | Hardware-independent! Captures bright & dark exposures (e.g. -2 EV / +0 EV), blends raw 14-bit Bayer frames across a configurable angle/horizon ramp (Normal/Soft/Hard/Reverse) using KP's existing Bayer pipeline (`MultiExpBlend` `0x403a99c0` or CPU NEON/ARM loop). K-1 II v2.51 gives the exact M-7M reference. |
| **11** | **Astrophoto Image Processing (`AstroClarity`, `Background`, `ColorCast`, `Fringe`, `Shading`, `StarBrightness`)** | K-3 III v2.20 / K-1 II v2.51 (`DigitalFilterAstroEffect.cpp`) | **L** | Low | `.kphb` playback app or KP Studio host-side RAW tool | Pure image-processing algorithm (already compiled for M-7M ARMv7 in K-1 II v2.51 `IQ_acalc`). Even faster/easier to expose in KP Studio on the host PC, or as an in-camera `.kphb` DNG/JPEG processor. |
| **12** | **AF Point Memory for H/V Orientation (`AF Point for H/V Comp`)** | K-3 III v1.70 | **M** | Low | `.kphb` background daemon / RAM hook | Poll KP's existing orientation/roll sensor (`CPU_levelupdate`), save/restore the active AF point setting whenever camera orientation crosses ±45° portrait/landscape. |
| **13** | **2021–2025 Lens Table & AF Tuning Updates (DA\* 16-50 PLM, DFA 100 Macro AW, HD FA 31/43/77, FA 50/1.4 Classic, etc.)** | K-1 II v2.51 / KF v1.33 | **M** | Low–Med | `.kphb` RAM patch / `mods/` | Diff `ContrastAfLensInfo`, `LensVignettingCorrection`, and `LensColorFringeCorrection` tables between KP v1.31 and KF v1.33 / K-1 II v2.51. |
| **14** | **1.7x Crop Mode (on top of KP's existing 1.3x/1:1)** | K-3 III v1.70 | **M** | Medium | `.kphb` RAM patch on crop table + DNG crop metadata (`0x404bd160`) | Needs matching viewfinder/LV framing mask + JPEG resize window (`m_dwCropWindowSizeH/V`) + DNG `DefaultCropSize`. |

### Tier 3 — Hardware-Blocked (Cannot Be Backported from K-3 Mark III to KP)

- **4K Video (3840×2160)**: M-7M hardware H.264 encoder is physically limited to 1080p (KP can raise 1080p bitrate via `mods/bitrate_x1_5.py` and lift the 25-min cap via `mods/no_25min_limit.py`, but not 4K).
- **SAFOX 13 (101-pt OVF AF, Select XS, AF.C Tracking Type 3 / 307k-px RGB+IR, Deep-Learning Subject/Bird/Eye OVF Tracking)**: Requires K-3 III's SAFOX 13 sensor + 307k metering sensor + SC2000A 4 MB `DSP` block. (Note: KP already has Live View **Eye AF** in stock firmware — see `docs/features.md` item 6!)
- **Bluetooth Low Energy (BLE) & Linux Wi-Fi/USB Stack**: KP has no BLE radio and runs Marvell 88W8801 (`14.68.36.p45`) directly on REALOS.
- **Touchscreen UI, Dual SD Card Slots, 12 fps Mechanical Shutter, Monochrome Sensor Hardware**: Physical body hardware differences.
- **Note on Ricoh's Paid Activation Locks (`FunctionReleaseCodeMode`, `B:\SpFFlg01..16.bin`, `Sha2.cpp`)**: Both K-3 III and K-1 II gate Grad ND and Astrophoto Assist behind signed activation keys stored in `B:\SpFFlg*.bin`, and gate seasonal Custom Images (`KATEN`/`KYUSHU`/`FUYUNO`/`HARUBENI`) behind specific Limited lens IDs (`ActivationKaten`, `ActivationFuyuno`, etc.). Any clean-room or data-driven backport running as a `.kphb` mod on KP naturally avoids artificial lens/paywall gates.

---

## 5. Implemented Independent Backport Mods & Apps (ALL Tier 1, Tier 2 & Tier 2.5 Complete, Verified on Unicorn & QEMU)

All mods and apps below live in `.worktrees/fw-backport` (`fw-backport` branch), do **not** touch `studio/` or `agent.c`, and appear independently on the Launcher **Mods** tab (`menu.c` with scrolling viewport + `patcher.c`), the Launcher **Apps** tab (`APPS.INI` / `zeroflash_sd.py`), and/or `tools/kpmod.py list`:

### Independent Runtime Mods (Launcher Mods Tab + `patcher.c` + `mods/*.py`)

| # | Mod | Where on List | Origin | Verification |
|---|---|---|---|---|
| 1 | **Astrotracer Type 2** (`astrotracer_speed_pct=25\|50\|75\|100`, `mods/astrotracer_type2.py`) | Mods tab (`AstroTracer %`) + `kpmod.py list` | K-3 III / K-1 II v2.40 / KF v1.33 | Unicorn `Orbit_calc` (`Type2@120s == Type1@60s`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 2 | **6 KF v1.33 Custom Images** (`custom_image_radiant=satobi\|harubeni\|katen\|kyushu\|fuyuno\|gold`, `mods/custom_image_satobi.py`) | Mods tab (`Radiant -> KF`) + `kpmod.py list` | K-3 III → KF v1.33 (all lenses unlocked!) | Unicorn `ColorMatrixService` (`0x40323d84`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 3 | **AF.C Focus Sensitivity (5-level)** (`afc_sensitivity=1..5`, `mods/afc_sensitivity.py`) | Mods tab (`AF.C Sensitivity`) + `kpmod.py list` | K-3 III v2.00 (`AfCFocusSensitivity`) | Unicorn `SetHoldTime`/`SetObjectWindows` + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 4 | **Still LV AF Speed Cap** (`lv_af_speed=5000..12000`, `mods/lv_af_speed.py`) | Mods tab (`LV AF speed`) + `kpmod.py list` | KP `docs/af.md` Proposal 3 | Unicorn `ContrastAfService` + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 5 | **Universal Contrast-AF Focus Limiter** (`focus_limit_pulses=500..20000`, `mods/focus_limiter.py`) | Mods tab (`Focus Limit pls`) + `kpmod.py list` | K-3 III v1.70 / K-1 II / KF (all K-mount AF lenses!) | Unicorn `FUN_405c7ec0` (`SDM/DC=3000, screw=3000`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 6 | **1.3x / 1.7x Crop Mode** (`crop_43_mode=1.3x\|1.7x`, `mods/crop_mode.py`) | Mods tab (`Crop 4:3 ->`) + `kpmod.py list` | K-3 III v1.70 (`3520x2352` / `4608x3072` on 4:3 L) | Unicorn `ImageResolutionTranslator::GetResolution` (`0x405074b4`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 7 | **K-3 III Monochrome Profiles & Filters** (`custom_image_mono=std\|hard\|soft\|red\|orange\|yellow`, `mods/k3iii_mono.py`) | Mods tab (`Muted -> Mono`) + `kpmod.py list` | Tier 2.5 — K-3 III Monochrome B&W ISP matrix on Muted (`0x40B766A0`) | Unicorn `ColorMatrixService` (`0x40323d84`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |
| 8 | **[retired 2026-11-29: hangs 1080 recording, `docs/movie-progressive.md`]** **1080p50/60 Progressive Video Unlock** (`movie_progressive=1`; `mods/video_1080p60.py` deleted 2026-11-30) | Mods tab (`Movie 1080p60`) + `kpmod.py list` | Tier 2.5 — disables forced `1080i` in `MovieService::IsInterlace` (`0x408E71D0`) | Unicorn `IsInterlace` (`(1,1)->(0,0)`) + QEMU QMP RAM (`test_qemu_backport_mods.py`) |

### Independent KPHB Homebrew Apps & Background Overlays (Launcher Apps Tab)

| # | App | Slot & Mode | Origin | Verification |
|---|---|---|---|---|
| 9 | **USER Mode BOX** (`userbox.kphb`) | `0x49000000` (interactive) | K-3 III v2.00 (8 FNV-1a checksummed banks on SD) | QEMU save/load/verify (`test_qemu_userbox.py`) |
| 10 | **Star FWHM Focus Assist** (`starfwhm.kphb`) | `0x49100000` (`bg=1` LV overlay) | K-3 III v2.20 / K-1 II (`AstroCalcFwhm`) | QEMU synthetic Gaussian star LV + OSD0 (`test_qemu_starfwhm.py`) |
| 11 | **Live Tone Curve Overlay** (`tonecurve.kphb`) | `0x49200000` (`bg=1` LV overlay) | K-3 III v1.31 (`ToneCurveView`) | QEMU LV + OSD0 (`test_qemu_tonecurve.py`) |
| 12 | **Fine Focus / Astro Stepper** | - | K-3 III v2.20 / K-1 II (`VIEW_FineFocus`) | Part of the stacking app since 2026-12-23 (row 20) |
| 13 | **Fx Button "While Pressed"** (`fxhold.kphb`) | `0x49400000` (`bg=1` daemon) | K-3 III v2.10 (`FXHOLD.INI` momentary override) | QEMU hold RAW `0xDA->2`, release restore (`test_qemu_fxhold.py`) |
| 14 | **Star AF Auto-Sweep** (`staraf.kphb`) | `0x49500000` (`bg=1` LV app) | K-3 III v2.20 / K-1 II (`SAF_*` V-curve AF) | QEMU synthetic V-curve star video + `FUN_405cf6f0` (`test_qemu_staraf.py`) |
| 15 | **AF Point Memory H/V** (`afhv.kphb`) | `0x49600000` (`bg=1` daemon) | K-3 III v1.70 (3 orientation banks `0xA4`/`0xA1` + `AFHV.BIN`) | QEMU `AutoHorizontalInformationService` 0->1->2->0 (`test_qemu_afhv.py`) |
| 16 | **Astrotracer Type 3 (No-GPS)** (`astro3.kphb`) | `0x49700000` (`bg=1` LV app) | K-3 III v1.41 / K-1 II v2.40 (`AstroTracerType3`) | QEMU drifting star video -> signed drift + `ASTRO3.CSV` (`test_qemu_astro3.py`) |
| 17 | **Grad ND Shooting** (`gradnd.kphb`) | `0x49800000` (interactive) | K-3 III v2.10 / K-1 II v2.40 (`GradNdCommonProcess`) | QEMU 16-bit and KP-format DNG smoothstep blend (`test_qemu_gradnd.py`) |
| 18 | **Astrophoto Image Processing** (`astroproc.kphb`) | `0x49900000` (interactive) | K-3 III v2.20 / K-1 II v2.51 (`DigitalFilterAstroEffect`) | QEMU 6-stage sky/clarity/star/cast/fringe/vignette (`test_qemu_astroproc.py`) |
| 19 | **Live View Subject Tracker** (`lvtrack.kphb`) | `0x49A00000` (`bg=1` LV overlay) | Tier 2.5 — 24×24 integer SAD template tracker (~16 fps on OSD0) | QEMU moving checkerboard target `(360,240)->(495,170)` (`test_qemu_lvtrack.py`) |
| 20 | **Fine Focus and Stack** (`focstack.kphb`) | `0x49B00000` (`bg=1`) | Live view only, AF lever on AF, drive Single. RAW opens the focus keys (arrows step the lens, INFO sets the range, sharpness in %), RAW again shoots the stack and returns the lens; RAW, power switch or leaving live view stops it. `C:\KPHB\FOCSTACK.INI`: see the head of `focstack.c`. During each press of the shutter the AF button setting `0xBD` is AF2, then the user's value comes back | QEMU real shots, lens positions, setting restored, stop inside a shot (`test_qemu_focstack.py`) |
| 21 | **Hardware MJPEG Video** (`mjpeg.kphb`) | `0x49C00000` (`bg=1` LV recorder) | Custom — full-res `ColorProcess` NV12 + M-7M HW JPEG -> RIFF/AVI (`2K/2.5K/3K`, `1080p50/60`, `100/150/200 fps` slow-mo, HW bench; `docs/mjpeg-video.md`) | QEMU 6 sensor mode families + HW bench + `ffprobe`/`ffmpeg` decode (`test_qemu_mjpeg.py`) |
| 22 | **Firmware log** (`fwlog.kphb`) | `0x49300000` (`bg=1`) | Custom: appends the firmware's `Log()` ring to `C:\KPHB\FW.LOG` (at most one write a second, 2 MB cap; read only, no patch) | QEMU boot + live lines, idle growth, old file over 1 MB, unwritable file (`test_qemu_fwlog.py`) |
| 23 | **State snapshot** (`snap.kphb`) | `0x49D00000` (`bg=1`) | Custom: RAW appends the task list, LCD layer registers, AudioService/AudioDriver and GIC enable/pending words to `C:\KPHB\SNAP.TXT` (reads only, nothing with a read side effect) | QEMU status screen + live view, checked against guest memory (`test_qemu_snap.py`) |
| 24 | **Motion Shot** (`motion.kphb`) | `0x49E00000` (`bg=1`) | Custom: a picture when something moves in still live view (24 x 16 cells against a slowly following average, global light changes taken out); RAW arms, `C:\KPHB\MOTION.INI` | QEMU: seen after about 50 ms, no shot on a still or a brighter picture (`test_qemu_motion`) |
| 25 | **Star Trails** (`startrail.kphb`, card name `STARTRL.KPH`) | `0x49F00000` (interactive) | Custom: lighten blend or mean of the last N DNG shots of the newest DCIM folder into `C:\KPHB\TRAILS\TRnnnn.DNG`, in the KP's own lossless DNG format (`kphb_dng.h`); the shots are only read | QEMU: made-up shots and a torn one (`test_qemu_startrail.py`); three real 24 MP files equal to a host calculation pixel by pixel |
| 26 | **Time-lapse** (`timelaps.kphb`) | `0x4A000000` (`bg=1`) | Custom: interval series in M that follows the light, KP Studio's ramping rule in fixed point (`kphb_ramp.h`); status box on a copy of the OSD1 picture; restarts the auto power off timer, `C:\KPHB\TIMELAPS.INI` | QEMU: sunset by Exif, steady scene, stop, refusals, 75 s interval (`test_qemu_timelaps.py`); rule on the host (`test_kphb_ramp.py`) |
| 27 | **Live ND** (`livend.kphb`) | `0x4A100000` (`bg=1`) | Custom: mean or maximum of the 3000x2000 live-view frames of MJPEG's 3K presets (`kphb_lv3k.h`), read close behind the sensor's write so that no frame is torn (`kphb_livend.h`); JPEG from the camera's codec, 16-bit TIFF; `C:\KPHB\LIVEND.INI` | QEMU: a film whose frames can be counted in the picture, all ways to stop (`test_qemu_livend.py`); arithmetic and timing on the host (`test_livend.py`) |

- **2021–2025 Lens Table Audit**: Verified binary-identical `caf_tbl1`/`caf_tbl2`/`wobble` tables between KP v1.31 and KF v1.33 (Dec 2025); post-2017 pulse-lens default CAF speeds are already tunable via `movie_af_speed` / `lv_af_speed` (Section 3.4).

## 6. Zero-flash entry on the K-1 Mark II (static check, 2026-12-01)

Checked in K-1 II v2.51 `main.bin` (`fwdc240b.bin`, unpacked with `tools/fw_compare.py unpack-m7m`); nothing run, no K-1 II tested.

- `DEVELOP.MOD` keys: Key A and Key B are byte-identical to the KP's (K-1 II `0x40a3ba95` / `0x40a3ba9f`).
- Mode-set file: the same `%08ld.%03ld` name from the (project, EXIF id) words: K-1 II (0x255, 0x13240) gives `00078400.597` (KP `00078380.581`).
- `SCRIPT_EN_MODE`, `DEBUG_MODE`, `C:\script`, `startup.ttl`, `sendln`, `mpause` are present; the shell table `A:\cmd_dc.txt` has `SYS_reg` 0x408bb294, `SYS_mm` 0x408bb94c, `SYS_rcf` 0x408bbcfc, `SYS_rcftb` 0x408bbd6c.
- The start-up gate (KP `FUN_404e1770` = K-1 II `0x406daf44`) is instruction for instruction the same, except the door switch ID: `0x34` on the KP, `0x32` on the K-1 II. That `0x32` is the K-1 II card door is likely, not proven.
- So the entry path exists. What has to be ported: `loader_ram.bin` and the KPHB API (the KP firmware addresses in `CMD.TXT`, `startup.ttl`, the SVC/cache calls and the app API), plus `tools/zeroflash_sd.py` (file name, addresses).
