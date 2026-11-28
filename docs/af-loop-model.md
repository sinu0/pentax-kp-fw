# AF loop model: design for the QEMU model (fw 1.31)

Design (sections 1 to 6) and results (section 7: the model is built, AF.S runs in QEMU). Goal: run the phase-AF loop (AF.S on the CC) in QEMU so that its timing can be measured (`docs/qemu-plan.md`, Q7). Companion docs: `docs/af.md` (AF map, speed tables, AF-C), `docs/soc.md` ("CC AF sensor"), `emu/soc/stubs/afsensor.py`, `qemu/hw/misc/kp-stub-afsensor.c` (M100 start-up, and since Q7 the line data), `kp-stub-afmotor.c`, `kp-stub-aflog.c`.

Legend: **[F]** fact, read in the Ghidra pseudo-C (`unpacked/decomp/`) or measured in a run, with the address; **[G]** guess or inference, to be checked. Addresses are CC image addresses (CPU1). `FUN_x` means an unnamed function: `unpacked/decomp/_unnamed/*/FUN_x.c`. Names without a `FUN_` are in `unpacked/symbols.txt`.

How the run data below was made (Python emulator, level 1, default 100 MIPS, so times are instruction-count time of the emulator, not camera time):

```sh
.venv/bin/python -I tools/kpemu.py soc run --cores 2 --set lens=kaf \
    --keys "wait 1200; +sws; wait 600; -sws" --ms 2200 --quiet \
    --trace af.tsv --trace-window 1200:2000      # af.tsv (first time, hits), af.tsv.seq.txt (entry order, depth)
.venv/bin/python -I tools/kpemu.py soc run ... --break 0x40077dd8   # registers at a function: r2 = K value
```

## 1. AF.S path: half press to focus confirmation (CC)

### 1.1 Tasks and loop

- [F] The AF code runs in **one CC task**, created through `Task::CreateTask` (stack at the break: `Task::CreateTask+0x43c` < 0x400ff760 < 0x400242dc < 0x40020970 < `AfApplication::Initialize+0x45c`). Its body is the endless loop **`FUN_400207b8`** (first run 1264.6 ms in the trace). The name of the task was not read.
- [F] One loop turn: `FUN_40024f98` (the CC main-application tick: key scan, lens, power; 67 calls in the run) -> if AF is enabled (`AfAccessor+0x103 == 0`) `FUN_40020734` (`AfCoreComAccessor::ReadSettings` 0x4004e838 + the AF command block) -> `FUN_4002065c`, which dispatches on `AfAccessor+0xda2` / `+0xda4` / `+0xc2` to one **pass function**:
  - `FUN_40059728` (flag `AfAccessor+0xa6`): the pass that ran during the half press (12 calls, 1268 to 1732 ms);
  - `FUN_40059b84` (flag +0xa7): not seen in this run;
  - `FUN_40059d38` (flags +0xc3, +0xc5): ran after the release (from 1835.8 ms, a cycle every 12 ms). [G] a pass without a drive (AE/AF preparation); not traced.
  Which pass is "AF.S" and which "AF.C" is selected by `AfAccessor+0xda2/+0xda4` (AF mode, from CoreCom id 0x180/0x181 settings, `docs/af.md`); [G] `FUN_40059728` is the viewfinder AF pass of AF.S and AF.C, the difference being flags in the accessor (AF.C: `MovableObjectProcess` mode 2).
- [F] `FUN_4004bcc8(AfAccessor, n)` is a **checkpoint with the main application**: `AfAccessor::MainAppExeProcess` 0x4004bb08 (n = 0..0xb) then `AfAccessor::AfAppReturnProcess` 0x4004b744. It is called with n = 3 after a measurement, 9 at the end of a pass, 10 before an integration, 1 inside the integration wait, 8 inside the motor test loops, 0 at integration start. [G] it lets the main application abort AF (switch released) and carries the result events (focus state) back; the exact event for "focus OK" was not decoded (see 7).
- [F] Mode flags set per pass by `FUN_40059558(this, 0|1|2)` (enable check, calls `FUN_40059318`, a list of reasons to skip AF: lens state, `AfLens` flags, sensor error, user switch).

### 1.2 Chain with measured times (trace above; guest ms, sws pressed at 1200)

| t (ms) | What | Function (address) | Note |
|---|---|---|---|
| 1249.4 | CC sees the half press | `FUN_400799d4`, `FUN_40054d7c` | [F] 49 ms after the key script: CC key scan and debounce |
| 1250.0 | AF data set up | `AfOperationAccessor::SetPlaneHeight` 0x40051064, `FUN_4004f6c4` | |
| 1250.2 | sensor start | `AfSensor::WaitAfCpControl` 0x4009966c (<= 1 ms), `FUN_40099888`/`FUN_4009972c` | PPU DAC set (`AfPPUDriver::SetPPUDacData` 0x40076b54, 141 calls) |
| 1252.8 | M100 link test | `FUN_4009b2e8` (SP/TINT read-back), `AfSensorCommunicationBase::AfSensorSio` 0x4009bbd4 (2228 calls in the run) | modelled today (`kp-stub-afsensor.c`) |
| 1264.6 | AF task loop starts | `FUN_400207b8`; `AfCoreComAccessor::ReadSettings` | |
| 1268.4 | first pass | `FUN_40059728` -> `AfOperationAccessor::AfOperationDataInitialize` 0x4004fa0c (2384 calls: 85 blocks x 2 + 1) | |
| 1268.8 .. 1380.0 | **112 ms idle** | no AF function runs | [G] waits for the DC (the first command after AF start); not traced. Costs 112 ms of every first AF.S in the emulator run; check on QEMU whether it is real |
| 1380.2 | command arrives | `AfAccessor::MainAppExeProcess`, `AfAppReturnProcess` | |
| 1381.2 | cycle set-up | `FUN_40059020` (22 calls in the run): `AfFocus::SetInFocusWidth` 0x4006236c, `FUN_400653ec` | |
| 1381.2 | wait for previous integration | `FUN_400a301c` (waits for `AfSensorIntegral+0x81` to clear, about 31 ms max, `AF_SENSOR_READ_ERROR`) | [F] |
| 1383.8 | **integration start** | `FUN_400a2ab4(this, mode)` (mode 0 = first/dummy, 1 = real) | ADEND rising edge modelled at +0.2 ms |
| 1384.0 | INT1 (ADEND) | `AfSensorReadout::OnInterrupt` 0x400a20ac (GIC 216) | |
| 1383.8 .. 1388.8 | **read-out** | `FUN_400a27f8` -> `AfSensorReadout::WaitAdEnd` 0x400a250c (ch 1, then ch 0; 30 ms each, `AD_%d ProcessTime` error) -> `FUN_400a22ec(ch)` (PPU SPI reads, see 3) -> `FUN_400a2210/21c8/2198` (per block post-processing) | |
| 1388.8 .. 1391.2 | wave data correction | `AfSensorWaveDataCorrect::ChangeSaSbData` 0x400a88dc, `FUN_400a6e58`, `FUN_400a7838` | [F] SA/SB swap and fixed-pattern correction |
| 1391.2 | **operation** | `AfOperationAutoAlgorithm::Algorithm` 0x4008f664 -> `AfOperationAlgorithm::SetObjectWindows` 0x4008537c, `AfOperationSequence::SetSensorType` 0x400955b0, `AfCorrelation::OperateCorrelationAll` 0x4007d2e0, `AfPredictor::MeasureDefocus` 0x40098898 | all-zero data: every block "not OK" |
| 1392.4 | repetition | `AfOperationAutoAlgorithm::AutoProcessInRepetition` 0x4008e5b4, `CheckReliabilityInAuto` 0x4008dd8c | |
| 1393.2 | no result | `AfControl::OutFocusProcessInPredictorNg` 0x4005838c (from `FUN_40058758` for "predictor not OK", `FUN_40058e18` when OK), `FUN_400582e4`, `FUN_400581a0` | a drive is chosen: search drive |
| 1393.2 | pulses to defocus | `AfPulse::ConvertPulseIntoDefocus` 0x40077dd8 (K = 0x168 = 360 pulses/mm for the `lens=kaf` test ROM) | |
| 1429.4 | **drive** | `AfMotor::AfBacklashDriveSequence` 0x4006f9ac, `AfMotor::SetStartPwmDrive` 0x4006f700 (8935 busy-wait calls) | no encoder pulses arrive today |
| 1585.07 | timer interrupt | `AfMotor::OnInterrupt` 0x4006eb80 (first and only call) | [F] with no pulses, the wait ends here (156 ms after drive start) |
| every 12.6 ms | integration | `FUN_400a2ab4` at 1383.8, 1395.4, 1408.2, 1421.8, ... | [F] cycle time of the measurement while the lens does not move, emulator time |

[F] The loop after a measurement: measure (integrate, read, correlate) -> decide (in focus / drive / no result) -> drive, with `FUN_400a301c` and the `WaitAdEnd` calls as the only hardware waits. In a drive (`AfMotor`) the task waits **inside the drive functions** (busy loops that call `FUN_4004e508` = main application tick, and test the elapsed time `FUN_40048ebc(.., 3)` in ms).

### 1.3 Waits and time limits (all [F] unless noted)

| Wait | Where | Limit / signal |
|---|---|---|
| previous integration finished | `FUN_400a301c` 0x400a301c | `AfSensorIntegral+0x81` cleared by `AfSensorReadout::OnInterrupt` (ADEND falling edge); about 31 ms |
| integration end | `AfIntegral::WaitIntegralEndProcess` 0x400645bc (via `FUN_400653ec`) | loops `FUN_40099b64` (end flag) with a 1 ms housekeeping step; error `INTEGRAL_TIME_OVER_ERROR` after 1000 ms (elapsed mode 3 = ms); AGC re-start `FUN_4009f4ec`/`FUN_40099bc0` |
| A/D end | `AfSensorReadout::WaitAdEnd` 0x400a250c | ADEND level per channel (ch 1 high, ch 0 low); 30 ms (0x1e) -> `AD_%d ProcessTime` |
| PPU read | `FUN_40076374`, `FUN_400764ac` | `PPU AfSensor ReadRequest Comm Time:%d[us]` (> 1000 us is logged), 10000 loops -> `PPU Transfer Comm Timeout Error` |
| lens stop before release | `AfControl::WaitLensStopBeforeExposure` 0x400569b8 | `AFC_Release_TIMEOUT` at 1000 ms |
| motor drive start / stop | `AfMotor::AfBacklashDriveSequence`, `AfBacklashDriveSequenceForReverse` 0x4006fc18, `AfWaitDriveStop` 0x400702dc, `AfWaitForReverse` 0x4006fd8c | each loop 1000 ms (`DC_DRIVE_ERROR`, `PWM_DRIVE_ERROR`, `LENSAF_DRIVE_ERROR`, `REVERSE_BACKLASH_DRIVE_ERROR`, `DC_DRIVE_STOP_ERROR`, `PWM_DRIVE_STOP_ERROR`); reverse wait 30 ms (`REVERSE_DRIVE_WAIT_ERROR`) |
| motor stalled | `FUN_4006dd58` / `FUN_4006dd38` | no pulse for **30 ms** (`FUN_4006dd38` returns 0x1e) ends the drive |
| movable object | `AfMovableObject::MovableObjectProcess` 0x40073eb8 | 5 s drive timeouts (`MOVABLE_SDM_DRIVE_ERROR`, `docs/af.md`) |

Elapsed time helper: `FUN_40048ebc(AfAccessor, t0, mode)` = (now - t0) / 27 (µs) for mode 0, /27/1000 (ms) for mode 3, where `FUN_4005e084` reads **reload timer 6** (27 MHz, `emu/soc/devices/timer32.py`). The model needs a free-running, strictly moving TMR6 (already there).

## 2. AF motor (CC side)

### 2.1 Two lens kinds

- [F] `FUN_40066264(AfLens)` = bit 6 of byte 6 of the lens data = "the lens moves itself" (1: SDM/DC lens driven by commands over the lens contacts; 0: **screw-drive**, the body motor). Every `AfMotor` function starts with this test.
- [F] Body motor path (screw drive, KAF lens in the emulator): the `AfMotor` code below, PWM outputs, reload timers and the EXIU pulse line.
- [F] Lens motor path: `AfLensCommunication` (`FUN_400684b8` start drive, `FUN_400681a0` read status, `FUN_40068b8c` stop, `FUN_40068ea8` busy, `FUN_40068d04`, `AfLensCommunication::GetAfLensDriveState` 0x40068118). The lens commands are built into the lens TX buffer (`FUN_400be4b0(buf, cmd)`): **0x8912** drive by pulses (byte 4 = lens id byte, byte 5 bit 7 = direction, bits 0..5 + byte 6 = pulse count, 14 bit), **0x8900** drive by a 14-bit value from `AfPulse+0x32` (bytes 4..5, bit 15 = direction flag), **0x8203** read lens status (byte `+0x11`, bits 2..3 = drive state: 0 stopped, 1 or 2 = direction), **0x8016** stop. The drive is "done" when the status says stopped. To model it the lens (contacts, `cc_keys.py` / port chip) has to answer these commands; today only the KAF ROM read (`KAF_ROM_READ`) is stubbed. [G] SDM lenses are out of scope for the first model; start with the screw-drive path.

### 2.2 Body motor hardware (all [F] from the driver set-up, addresses are drivers of `AfDriver::Create` 0x4005dc04)

| Role | Driver id (AfDriver+) | Hardware | Evidence |
|---|---|---|---|
| encoder pulse counter | 0xaf (+0x58) | **reload timer 2** at 0x2c011020 (IRQ id 0x82 = GIC 130) | `TimerDriverFactory::BuildPackage` 0x4003b5dc; count read `FUN_4003ce28` = TMR (+4) |
| drive supervision timer | 0xb2 (+0x54) | **reload timer 5** at 0x2c011050 (IRQ 0x85 = GIC 133) | same; started with `FUN_4005ed80(period, 1, 0)`, interval in µs (count x 27 ticks, `FUN_4003ca30`) |
| encoder edge | 0x10 (+0x64) | **EXIU channel 16** (INT16, IRQ 0xbc = GIC 188: ch 0..19 -> GIC 172..191, `docs/qemu-plan.md`) | `InterruptDriverFactory::BuildPackage` 0x400360ec (id 0x10, line 0x10, GIC 0xbc); pending flag `FUN_4005ed50`, clear `FUN_4005ed60` |
| up/down counter | 0xfe (+0x60) | **UDC ch 3** at 0x2c014060 (count, 16 bit), status 0x2c01406c, IRQ 0x5f = GIC 95 | `FUN_4003d17c` (4 UDC channels 0xfb..0xfe at 0x2c014000 + 0x20n, IRQ 0x5c..0x5f); read `FUN_4003dcf0` |
| motor half-bridge A / B | 0xb7 (+0x40), 0xb8 (+0x44) | **PWM ch 0 and ch 1** at 0x2c012000 (IRQ 0xe1, 0xe2) | `FUN_40038584`; control register at +0x1c / +0x2c of the block (index order of the init struct, [G] not verified) |

- [F] `AfMotor::Create` 0x4006d590 attaches `AfMotor::OnInterrupt` to the ids 0x82 (timer 2), 0x85 (timer 5), 0xbc (EXIU 16), 0x5f (UDC 3).
- [F] Which pin is wired to EXIU 16 and to the timer-2 clock input is **not known**; the model does not need it (see 6).
- [G] Timer 2 counts **encoder pulses**: TMCSR is set with `0xc00` (`FUN_4003cc50`, CSL = 3) and mode bits 0x80/0x100/0x180 by `FUN_4003cc58`; on a Fujitsu-type reload timer CSL = 3 selects the external event clock. `timer32.py` and `kp-timer32.c` treat CSL = 3 as 27 MHz >> 6; the model has to add an **event-count mode** for timer 2 (TMR decrements per pulse, underflow at 0 raises GIC 130).

### 2.3 How the firmware drives and counts (all [F] unless noted)

- State in the `AfMotor` object (this = `FUN_40061cfc()[+0x4c]`, `AfPulse` keeps a copy at +0x18): +0x65 drive state (1 start, 2 accelerate, 3 steady, 4 brake, 5 stopped), **+0x6f drive level** (0 stopped, 1 fast, 2 slower, 3 slowest, 4 brake, 5 reverse brake), +0x6e/+0x72 direction, +0x7e target pulse count, +0x84 last count, +0x4d "target reached" flag, +0xa0 time of the last pulse, +0xb4 pulse counter, +0x78/+0x92 timer overrides (see 5).
- Start a drive: **`FUN_4006efcc(this, kind)`** (0x4006efcc, 10 callers; kind 0 = plain, 1/2 = search drives, 3, 4, **5 = backlash drive**, 6, 7, 8 = AF-C / contrast, 0xff = test). It computes the target pulse count (`AfPulse` +0x32 / +0xf8 backlash, defocus converted by `FUN_400778cc`: pulses = defocus x K >> 8), stores it with `FUN_4006ee7c(this, pulses, dir, kind)` -> `FUN_4006dc34` -> **`FUN_4005eb38` = load reload timer 2 with the target count** (TMRLR via `FUN_4005ea00`, arm with `FUN_4003cc58`), logs state via `FUN_4005d504(AfDebug, 0xe)`, and starts the PWM: `FUN_4006ec8c` / `FUN_4006e0ec`.
- PWM drive: **`FUN_4005e7b0(AfDriver, on, off)`** (half-bridge channel +0x40) and **`FUN_4005e744`** (channel +0x44): `period = (on + off)` and `second value = off`, both in µs x 0.843 (`x 0x34b / 1000`, i.e. a 843 kHz tick). The channel that gets (on, off) is the **direction**; the other one is held steady by `FUN_40039c60(ch, 3)` (mode 3 = register value 0x201). Mode 0 = off (coast), 2 = 0x200, 1 = PWM. `FUN_40039960` starts the channel. Direction/brake presets: `FUN_4005e498` (A active), `FUN_4005e46c` (B active), `FUN_4005e570`/`FUN_4005e608` (brake with period), `FUN_4005e81c`/`FUN_4005e848` (coast). Always call through these functions in a hook: they carry (channel, mode, on, off) as plain arguments.
- Levels and the PWM phases (`FUN_4006e95c`, `SetStartPwmDrive`, `FUN_4006e388`): level 1 on/off = 1000/500 µs, level 2 about 500/1000, level 3 about 500/2000; level 4 or 5 brakes (reverse-brake time `AfMotor::GetReverseBrakeTime` 0x4006e288: 0x4d / 0x7d / 0xa5 / 0xcd x 4 µs by level, shortened by the pulses already counted). The table at 0x40103a3a (`FUN_4006ee18`) is the slow-down distance, not a time: a drive runs at full power (level 0) until fewer than `+0x80` pulses are left, and `+0x80` is 100 for targets up to 100 pulses, 200 up to 500, 300 above (section 8). Duty = on / (on + off) is [G] 67 % / 33 % / 20 %.
- The **speed profile is a function of the pulses still to go** (`FUN_4006e388`, called from the pulse handler): level 1 is chosen when 20 <= remaining < target, **level 2 when remaining < 20 (and >= 4)**, **level 3 when remaining < 4**, then `AfMotor::GetReverseBrakeTime` and level 5. So the drive always ends slowly: the last 20 pulses at about half speed, the last 3 at one third.
- Supervision: **timer 5** is started by `AfMotor::PwmTimerControlProcess` 0x4006df84 with period `level x 500` µs (level 5 counts as 4; `+0x78` in contrast mode; `+0x92` overrides both). `OnInterrupt(0x85)`: if the EXIU-16 pending flag is set the pulse handler runs (`FUN_4006e6d8`) and the flag is cleared; if **not**, `FUN_4006ea30` runs. [G] `FUN_4006ea30` is the "no pulse in this slice" path: it advances the drive state (restarts PWM with the next phase `FUN_4006e95c`, timer to 1000 µs, or goes to brake). So pulses must arrive **faster than the timer period (0.5 to 2 ms, i.e. above 500 to 2000 pulses/s per level)** or the state machine escalates; at level 3 (2 ms) a missing pulse is normal at the end of a drive.
- Pulse handler (EXIU 16, `FUN_4006e6d8`): reads timer 2 TMR (`FUN_4005eb88(.., 0)`), compares with the last count (`+0x84`; equal = no progress, sets `+0x5c`), updates `AfPulse` (`FUN_40078f54`), runs the level logic `FUN_4006e388`, and at the end `FUN_4004c314` / `PwmTimerControlProcess` restarts timer 5. With `+0x64` set it logs the interval between pulses (`FUN_4006db9c`, array at +0x98, 3000 entries; a test aid).
- **Target reached**: timer 2 underflow (GIC 130) -> `OnInterrupt(0x82)` sets `+0x4d = 1`; the waits in `AfWaitDriveStop` (`FUN_4006dd40`, `+0x4d`) end on it, then `FUN_4006da98` stops all outputs (PWM off, timer off), logs state 0x10/0x11.
- Position: the firmware's lens position is `AfMotor` count `FUN_4006d9c8` = timer-2 TMR (counting down), `AfPulse+0x3a` (absolute position, 16 bit), and for contrast AF the UDC count (`FUN_4005eb88(.., 1)`, direction aware, enabled when `AfAccessor+0xec == 1`). `AfPulse::ConvertPulseIntoDefocus` 0x40077dd8: **defocus [1/256 mm] = pulses x 256 / K**; `FUN_400778cc`: pulses = defocus x K >> 8; **K = `AfPulse+0x5a`** [pulse/mm] (360 for the test ROM).
- Backlash: `AfPulse+0xf8` (LromBackLash from the lens), `AfBacklashDriveSequence` (kind 5) drives the backlash in the wanted direction first, then waits for stop (1000 ms limit).

## 3. AF sensor (SAFOX through the M100 and the PPU)

### 3.1 Control pins and link (already modelled)

- [F] SP = P17 bit 2, TINT = P5 bit 4 (command read-back, `FUN_4009b2e8`), ADEND = P0 bit 4 = EXIU ch 28 (GIC 216, `OnInterrupt` 0xd8). Commands: 2-byte (register, value, each inverted) over USIO ch 3 (`AfSensorSio` 0x4009bbd4, `...TimeLimit` 0x4009be04, `...NoLatch` 0x4009c0cc). `docs/soc.md`, `kp-stub-afsensor.c` implement this. M100 itself is a **serial slave**: command and wave-data registers; the A/D results do not arrive over USIO ch 3.
- [F] Integration is started by `FUN_400a2ab4(this, mode)`; the sensor raises ADEND when the integration ends (`FUN_400a201c` in `OnInterrupt` marks it done: `+0x81 = 0`, `+0x94 = 1`).

### 3.2 Read-out path (the part that is not modelled)

- [F] After the A/D, the CC reads the line data **from the PPU's memory over SPI1** (not from the M100): `FUN_400a22ec(this, ch)` (`ch` 0 or 1 = A/D channel) calls `FUN_4005f250` (set the CC destination), `FUN_4005f2f8` (-> **`FUN_400764ac(ppu, ppu_address, length)`**) per row. `FUN_400764ac` sets up the SPI + DMA (`FUN_40076374`: "PPU AfSensor ReadRequest"), then reads `length` bytes in 0x80-byte blocks with `FUN_40075c78(ppu, tx, rx, n, timeout)` (`PPU .. Comm Rx Count Error` if the byte count is wrong). It returns 1 on success. Errors print `AfSensor Read Error!!`.
- [F] PPU address of a row = **0x110000 + offset (ch 0)** or **0x128000 + offset (ch 1)**. Destination in CC SRAM: `*(AfPPUDriver+0x144)`, set by `FUN_4005f250` to **0x0100a000 + offset (ch 0)** or **0x0100c370 + offset (ch 1)** (`DAT_400a8de8`, `DAT_400a8dec`); `+0x148` is the same address used as TX dummy.
- [F] Row layout (from the loop in `FUN_400a22ec`; sample = 16 bit, little endian, `FUN_4007be50` reads `ushort`):

  | | ch 1 | ch 0 |
  |---|---|---|
  | rows | 7 | 5 |
  | first offset | 0x1c | 0x38 |
  | row length | 0x268 bytes (308 samples) | 0x4a4 bytes (594 samples); rows 0 and 4: 0x328 bytes (404 samples) from offset +0xbc |
  | row pitch | 0x2a0 bytes (336 samples) | 0x510 bytes (648 samples) |

  The PPU address is the destination offset + 0x110000 / 0x128000, i.e. both sides use the same row geometry.
- [F] After the read, `FUN_400a27f8` post-processes the rows (`FUN_400a2210`, `FUN_400a21c8`, `FUN_400a2198` -> `FUN_400a63c4`, `FUN_400a6a04`), then `AfSensorWaveDataCorrect::ChangeSaSbData`, `FUN_400a6e58`, `FUN_400a7838` (fixed-pattern / level-gap correction); the corrected block data are what the correlation reads.
- [F] Zone, block and pixel addressing (`AfSensorWaveData` 0x400a451c, `AfSensorConverter` 0x4009c3f4..): 30 zone data ids (0..0x1d), 85 blocks (0..0x54) + 1 whole-frame entry (0x55). `FUN_400a469c(this, block, second)` returns the address of a block's data: blocks 0..0x18: `base + ((block / 5) x 0xc0 + (block % 5 variant: 0, 10, 0x20, 0x40)) x 2`; 0x19..0x1b: `base + 0x780 + ... `; 0x1c..0x34: `base + 0x900 + ... x 0x8c`; 0x35..0x36: `base + 0xe78 + ... x 0x54`; 0x37..0x4a: `0xc0` rows; 0x50..0x54: `base + 0x900`. The **second image (SB) lies 0x7e4 samples after the first (SA)** (`iVar9 = 0x7e4` when `second != 0`). [G] `base = *(AfSensorWaveData+0x18)` is the corrected wave buffer, not the DMA buffers above; find it at run time (read `*(AfSensorWaveData+0x18)`).

### 3.3 From two images to defocus (all [F])

- `AfPredictor::MeasureDefocus` 0x40098898 -> `AfCorrelation::OperateCorrelationAll(this, A, B, n)` 0x4007d2e0 (also `OperateCorrelation3D` 0x4007deac when the shift is small) with **A = SA image pointer, B = SB image pointer, n = pixel count of the block** (`param_2`, `param_3`, `param_4`).
- The correlation is a **sum of absolute differences** `FUN_4007be50(this, a, b, n)`: `sum |a[i] - b[i + s]|` (and the sum of squares), 16-bit samples, evaluated at integer shifts `s` in `[ -range, +range ]` around a centre shift (`AfCorrelation+0x1f8`, `+0x4c`, ring `+0x4e`), keeping the three smallest points; the minimum is refined by interpolation (`FUN_4007cab4`, `FUN_4007c780`, `FUN_4007c970`: contrast and sub-pixel part, values `<< 6`), then checked (`FUN_4007c5d4`, `FUN_4007ce68`, `FUN_4007c298`) for contrast and reliability ("PredictorOk").
- Shift to defocus (`AfDefocus`, `FUN_4008002c(this, shift)`): `defocus = (shift x M + rounding) >> 8` with **M = `AfOperationAccessor::GetSfMagnification` 0x4005115c = AfOperationData+0xd2** (default 0xee = 238 for blocks 0x35/0x36 type 0, 0xe8 = 232 type 1, 0xeb = 235 type 4/5), halved for operation type 3; plus a quadratic lens term (the `AfDefocus` correction `FUN_4007ff2c` table lookup in the aberration case) and the lens/adjust corrections of `AfPredictor::SumDefocusCorrections` 0x40098568 (10 terms). Result unit: **defocus in 1/256 mm** (AF log), sign = direction.
- **The unit of the interpolated shift is not decoded** (it is the integer shift scaled by the interpolation code; `<< 6` appears in the contrast part). **Calibrate it instead of reading it**: see 6.4.
- Quality gates the synthetic data must pass ([F] from `AfPredictor::CheckDefocusResult` 0x40097e18, `FUN_4007cab4`, `AfOperationAccessor::IsBackup*`): enough contrast (the contrast value per pixel `x 64` must exceed 0x20 or 0x40 depending on the sensor type; `AfContrast+0x2a`), no saturation (`SetSaturationBitNo`), a clear single minimum (reliability), shift not at the range edge. A pattern with a few strong edges (for example a smoothed step or a sum of two sine waves with amplitude of several thousand counts on a lower offset) satisfies these; flat or random data gives "not OK" (this is what the zero data does today).
- Integration time and gain: `AfSensorData::SetIntegralTimeZoneData` 0x4009cac4 (per zone: integral time, AGC), `SetGainStep` 0x4009cb20 (1x..64x, 3 bit per zone: `FUN_4009b448/b484`), integration time unit 4 µs/step (`docs/af.md`, AF log). The model can start with a fixed integration time (as the stub does) and later take it from the zone data written to the M100 (`AfSensorCommunication` registers).

## 4. Contrast AF in live view (DC)

All of this is on the DC (CPU0). Facts are from `docs/af.md` plus the following new readings.

- [F] **Statistics hardware: `CProAfDetectUnit` at 0x20042000**, part of the pre-process block (`PreProcessDriverFactory::BuildPackage` 0x40561310, member `m_pcAfDetectUnit`). Dump `FUN_404d3d58` (the `CAF`/`CAP_REG_PRO` register dump) names: **AFTRG +0x00, AFEBEN +0x08, AFINTENB +0x10, AFINTFLG +0x14, AFGV +0x1c, AFGH +0x20, AFGVW +0x24, AFGHW +0x28**. `FUN_404d3178` / `FUN_404d3190` set or clear the low two bits of AFTRG (enable / trigger a measurement).
- [F] **Per-area results**: 35 area blocks (the area count is `ContrastAfService+0xac`; 0x23 = 35 entries are initialised) at **0x20042400 + 0x80 x i, i = 0..34** (`FUN_404d306c`; table at the service object +0x1c + 4i, getter `FUN_404d3d40`). Per area (read in `Af::fn_405d156c`, the body of `CAF_AfValueTest` 0x405d1654, printed as `[Af][%d] H:%d V:%d Y:%d`): **Y (brightness sum) at block +0x1c, H (horizontal high-pass sum) at +0x28, V (vertical high-pass sum) at +0x34**, 32-bit. Other blocks written by `FUN_404d306c`: 3 x 0x20042080 + 0x80i, 0x20042200, 3 x 0x20042280 + 0x80i, 2 x 0x20043580 + 0x40i (window / mask set-up, not decoded).
- [F] Timing: `ContrastAfService` waits **once per frame** in `FUN_405ce3d4` (`EventFlag::WaitOr` on bit 1 of the flag at service +0x50, with clear before and after). The bit is set by the notify target registered with the pre-process service (`m_pcPreProcessService`, `RegistNotifyTarget`) when the AF detect unit finishes a frame (AFINTFLG, interrupt enable AFINTENB). **Which interrupt id carries it is not found**; [G] it is one of the ImageInterruptService factors next to VSYNC (0x80000001, GIC 65) and ColorProcess (0x8000002b, GIC 81) that `liveview.py` / `kp-stub-liveview.c` already raise, probably a few ms after the ColorProcess frame end. Check what sets `ContrastAfService+0x50` bit 1.
- [F] Processing per frame: `ContrastAfDetection` (0x40917010, rings `m_dwLensPulseCountData`, `m_dwContrastAfData`, `m_dwYAveData` of 0x4000 bytes each; frame handler **`FUN_40917374`** 4216 bytes, filter helper `FUN_40917174`). It is fed with the lens pulse count at the frame, the contrast data of the area and the Y average, combines **three frames** (weights 1/2/1 for the lens position and the contrast: `(a + 2b + c) >> 2`), keeps min/max (`+0x60`, `+0x64`), and counts rising / falling trends (`+0xb8`, `+0xba`). Contrast values are software floats (`FUN_4030b880` etc.) normalised with the Y average. The format of the inputs to `FUN_40917374` (arguments 2..5: Y average, lens pulses, area data pointer, count) and the exact definition of "contrast" from H, V, Y were **not decoded**.
- [G] To drive it from the frame source picture, the model has to compute for each area rectangle the sums H = sum |I(x+1) - I(x)|, V = sum |I(y+1) - I(y)| (or the high-pass the hardware uses, see AFGHW/AFGVW as windows or weights) and Y = sum I, from the Ch1 (256x192) or Ch0 luma plane of `kp-framesrc.c`, write them to 0x20042400 + 0x80i, then set AFINTFLG and raise the frame interrupt. The area rectangles come from `CAF_AfAreaSet` 0x405d1470 / `FUN_405d04c0` (area set-up, regs 0x20042080.. block).
- [F] Movie AF-C is the `Wobbling` state machine (`docs/af.md`); its inputs are the same per-frame contrast samples plus the lens pulse count; the lens is moved through `FocusService` (pulse commands to the lens, or the body motor with the same pulse/PWM model as in 2).

### 4.1 Read path, lens drive and the QEMU model (2026-11-27, `tests/test_qemu_lv_af.py`)

- [F] Per frame: the live-view frame handler `FUN_406710d0` calls `FUN_405cf04c`, which sets bit 0 of the event flag at `ContrastAfService+0x50` (the wait in `FUN_405ce3d4`). No AF-unit interrupt is involved: the frame event comes from the live-view frame path that QEMU already drives (VSYNC GIC 65, ColorProcess GIC 81). The search step `FUN_405ca894` then reads the results with `FUN_405c787c(this, 1, frame)`: per area i < `+0xac`, H = block +0x28, V = +0x34, Y = +0x1c (`FUN_404d5a98`, `FUN_404d5abc`, `FUN_404d5a6c`) into the rings at `this+0x3988`, `+0x3a14`, `+0x3aa0`. `FUN_405c93dc` feeds each area's `ContrastAfDetection` (`this+0x508+0xc0 i`) with `FUN_40917374(obj, H, Y, gain this+0x3ed4, npix = w x h, lens pulses)`; V only in movie mode.
- [F] Area windows are inside the area blocks: +0x0c top, +0x10 left, +0x14 height, +0x18 width, in the gate AFGHW x AFGVW (+0x28 = 2008, +0x24 = 586; AFGV +0x1c = 8, AFGH +0x20 = 22). Still live view, single area: 15 areas of 236 x 126 (`this+0x3e10`, `+0x3e56`), left 446 + 216 k (k = 0..4), top 220 + 118 j (j = 0..2).
- [F, measured] `FUN_40917174` takes a noise floor off H that depends on Y, the gain and npix: with Y = 15.25 M (npix 29736, gain 0x200000) the contrast is 0 at H of about 615 k (4 % of Y). Below it an area has negative contrast and the search treats the scene as flat: it runs to the lens end stops and ends out of focus.
- [F] Lens drive with a screw-drive lens: in live view the **DC** drives the body motor itself (`FocusService`, 0x40919468; drivers 0x10 EXIU 16, 0xaf timer 2, 0xb2 timer 5, 0xfe UDC ch 3, 0xb7/0xb8 PWM ch 0/1, the same hardware as the CC's `AfMotor`). The CC's PWM functions are not called. A drive (`FUN_40919b60`): UDC ch 3 count cleared (CCR bit 3 written 0), compare value RCR = +-(2N - 1) for N pulses, CMS = 2 (x2: two counts per pulse), compare interrupt on, CSTR on. Power: `FUN_409198e0(this)` sets both channels from `this+0xf4` (-100..100 %, negative = reverse, the brake) and `this+0xb9` (1: the UDC counts up), period 0xa8c ticks. Speed loop: timer 2 (0x82) every 50 us runs `FUN_40919a30` (PI on target speed `+0xb4` minus measured `+0x10c`); timer 5 (0x85) is the stall watchdog (5 ms at full power, then stop); EXIU 16 (0xbc) is the pulse (`FUN_4091a49c` measures the interval, `FUN_4091a7d8` reads the direction from the UDC flags); UDC compare (0x5f) ends the drive. Register addresses (from the driver object): UDCR 0x2c014060, RCR 0x2c014064, CSR 0x2c01406c, CCR 0x2c014074.
- [F, measured in QEMU] Interrupt routing: in live view the firmware sets ITARGETSR of GIC 95 (UDC 3), 130 (timer 2), 133 (timer 5) and 188 (EXIU 16) to CPU0 (the DC); in the viewfinder they go to CPU1 (the CC, `docs/soc.md`). `ContrastAfService::MicromotionFocus` from the viewfinder (focstack, `tests/test_qemu_focstack.py`) still starts a DC drive, which then gets none of its interrupts: no speed loop, no compare, it stops on its 1.5 s timeout (`FUN_4091b438`). [G] What that does on the camera (the PWM outputs are shared) is not known.
- Model: `kp-stub-afmotor.c` hooks `FUN_409198e0` (direction = sign(+0xf4) x (+0xb9 ? +1 : -1), duty = |+0xf4| %), `FUN_40919a14` and `FUN_40444528` (mode not 1 on those channels: stop), and counts every pulse on a UDC ch 3 device (CSR flags, compare match -> GIC 95). Shortcuts: a DC drive moves the lens only while GIC 188 targets the DC (live view), so viewfinder micromotion stays a no-op as before; and ch 3 counts only in DC drives, because counting in the CC's phase-AF drives made the CC never end its drive (`tests/test_qemu_af.py`, reason not traced: the CC also arms ch 3). The pulses are the phase-AF model's: one shared lens position `pos`. End stops at 100000 +- `range` (QOM, [G] 4000): past them the motor stalls. `kp-stub-liveview.c` maps the AF unit (0x20042000, plain storage) and at every VSYNC writes Y, H, V for each area window, summed on the smallest live-view frame and scaled to the window's pixel count ([G] x 4 for Y, x 32 for H and V), with H and V times 1 / (1 + (d / depth)^2), d = |target - pos|, `depth` QOM (default 300 pulses). `target` is the subject for both AF systems.
- Timing [G, fits the firmware]: the values a VSYNC brings are those of the frame before (exposure, then read-out and statistics), so the model writes them with the defocus of the previous VSYNC. With the values of the current lens position the search stopped one frame of travel short of the peak (80..160 pulses, more at the faster search speed), as the firmware pairs each value with the lens position of the frame before.
- Result (`tests/test_qemu_lv_af.py`, `-icount`, test picture, QOM `target` = pos + 600 / - 700): in focus after 2.4 / 2.0 guest s, the lens stops 16 / 20 pulses off (47 once in 24 runs). A flat grey picture: out of focus at the end stop after about 8 s, and the full press is ignored (no review, no file). The search runs at about 2000..3000 pulses/s: the duty the firmware sets times `rmax` 3000. The test waits 200 ms after moving the subject before the half press: a subject that moves in the same frame as the half press gave the search a first value at the old focus and it reported in focus where it started (the flaky run of e3491dc). Under MTTCG with a loaded host the DC's 50 us speed loop misses its slices and the search fails (8 copies at once: all out of focus), hence `-icount`.
- Viewer and Studio `--emu` (2026-11-28): what starves the drive under MTTCG is the viewer's `-global kp-disp.shm`: kp-disp then composes the LCD at every 60 Hz vsync on the main loop, which delays the drive's virtual-clock timers. Same search (`test_qemu_lv_af.py` steps, ±600/700 pulses), Session with the shm: MTTCG 0/2 in focus, single-thread TCG 0/4 (the lens barely moves); without the shm MTTCG 6/6, also with a frame-polling emulator link client. `-icount shift=auto,sleep=on` (single thread) with the shm: 4/4, guest/host 0.99. `./kp emu-link` now runs that way: through Studio on 8743 with a feed client, 6/6 in focus (lens 15..23 pulses off), guest/host 0.98..1.04, feed ~120 fps (MTTCG ~250..380 fps, 0/5 in focus). `./kp view` alone still runs MTTCG: add `--single --qemu-arg=-icount --qemu-arg=shift=auto,sleep=on` for live-view AF there (no longer needed after the fix below). Studio's `/api/shoot` alone still gets no file in live view: its 400 ms half press is shorter than the search (2 to 7.7 guest s; 6.1..7.7 s when the lens already starts in focus), so focus priority drops it; with `/api/af` on and the search done, `/api/shoot` writes the file.
- After the ~30 Hz compose cap (`SHM_MIN_MS` 33, 2026-11-28), same ±600/700 search, Session with `-global kp-disp.shm=`, MTTCG, 5 runs x 2 searches: **0/10 in focus** (guest/host 0.87): the lens barely moves (stops within ~20 pulses of the start, out of focus after 1.2 s); the same build without the shm 2/2 (guest/host 0.89). So the cap does not fix it, the shm path under MTTCG still starves the drive; `emu-link` stays on icount. Not measured through Studio (the shm Session already fails).
- Cause and fix (2026-11-28): one compose takes ~4.3 ms (avg 4.2, max 5.0) on the main loop with the BQL held, and each such stall breaks the drive, whatever the rate. Same Session, MTTCG + shm, 2 runs x 2 searches each: compose skipped (timer path kept) 4/4; a 4.3 ms busy wait in its place 0/4 (so a stall, not a side effect of the console surface); 200 ms cap 2/4. kp-disp now composes for the shm on its own thread (`kp-disp-shm`, woken by the LCD vsync, at most ~30 Hz, no BQL; the guest-RAM reads go through `address_space_read`): **MTTCG + shm 10/10 in focus** (lens 12..24 pulses off, guest/host 0.89). `emu-link` runs MTTCG again. The console path (`screendump`, a display window) still composes under the BQL.
- Studio `--emu` end to end, `emu-link` on MTTCG (2026-11-28, own server on 8748, one /ws/feed client, LV lever held first): feed 355..386 fps (`/api/state` fps 380, frame_ms 1..2; 20 s client count 374 fps); `/api/af` after `/api/focus` +-600: **6/6 in focus** (green AF frames on `/api/screen.png`); `/api/shoot` after AF wrote a file (`C:\DCIM\102_0101\IMGP0001.JPG`). Screenshot `ext/screenshots/studio-emu-mttcg-af.png`. Caveat: with a /ws/feed client already connected before the LV lever, the guest stayed in Mode_0 and stopped answering (seen once in 2 tries, also once after a /api/af with no LV), so press the lever first.
- Feed before the lever, retried (2026-11-28, own Studio on 8749, `emu-link` as Session or `qemu view`, `KP_ADJUST` camera-backup, one /ws/feed client from boot, lever 0..3 s after connect, also with `/api/af` and `/api/focus` +-600 in the status screen first): **not reproduced as described**. 52 runs with the feed in place: LV in 50; without a feed 8/8. The two failures: (1) once stuck in mode 2 (ShootingGuide), guest still answering (feed ~450 fps), no LV capture started, after a slow boot under host load; (2) once the guest stopped answering during the third `/api/focus` (`shell camctl_drivefocus 600`) in the status screen, `qemu view` path, 1 in ~110 drive steps. Neither points at the feed. Ruled out: feed polling starving the GUI. KPHB_FRAME here runs in the hostlink task (tid 130, priority 16), polls go back to back (~350..450 fps) once the LCD main layer is on (already in mode 2), and even with that task at priority 4 (`pri 4`) mode 2 -> 3 took the usual ~3.06 s. `./kp studio --emu` does not press the lever; only the page does, on a click. So there is no Studio fix yet; the next stuck run needs `pri`, a QMP register dump and a feed pause (`{"pause":true}`) before it is stopped.

### 4.2 Noise floor (`FUN_40917174`) and the AF unit's filter registers (2026-11-28)

- [F] `FUN_40917174(obj, H, Y, gain, npix, flag)` is no filter set-up: pure soft float, no register access. Helpers (called in unicorn on `main.bin`): `FUN_4030e3dc` u32 -> float, `FUN_4030b880` ldexpf, `FUN_4030e2e4` sqrtf, `FUN_4030cd0c` logf, `FUN_4030d0cc` float -> u32, tail `FUN_4030c368` a / b. With n = npix / 4 (Bayer quads), m = Y / n, k = gain / 2^13 and row r = `obj+0xbd` (5 if `flag`):
  - sigma = a_r sqrt(m k) + b_r (shot noise per quad), N = n (4 c3_r / c2_r) (k / c1_r) log2(c0_r k / (c1_r m)),
  - **contrast = ((H - N) / n - sigma) / m**; stores a, b, c3 at `+0x3c/+0x40/+0x44` and (u32)N at `+0x80` (0 when N < 0).
- [F] `DAT_40917370` -> 0x40aa95b4: 6 x {a, b} floats, then (+0x30) 6 x {c0, c1, c2, c3}:

  | row | a | b | c0 | c1 | c2 | c3 |
  |---|---|---|---|---|---|---|
  | 0, 1, 2 | 0.115 | 0.4 | 391 | 64 | 7772 | 1800 |
  | 3 | 0.105 | 0 | 150 | 64 | 17956 | 8000 |
  | 4 | 0.115 | 0.3 | 450 | 64 | 7772 | 1800 |
  | 5 (`flag`) | 0.072 | 0.14 | 600 | 64 | 7772 | 1150 |

- [F] Check: the firmware function in unicorn with the 4.1 numbers (Y 15.25 M, npix 29736, gain 0x200000, row 0) gives contrast 0.0002 at H = 615 k, the measured zero. sigma dominates (83.7 of 84.2 per quad); N is about -1.7 % of H there.
- [F] Gain is Q13 [G: 0x2000 = 1x]: the sibling `FUN_40918fb8(obj, gain, Y, npix, flag)` (change threshold for `|c_ref - c|` in `FUN_405c7218`) interpolates over 10 gains 0x2000 .. 0x200000 (doubling), 0x2a0000 (table 0x40aa958c; 10 x 6 floats at 0x40aa949c, 0.0004 .. 0.0316 by row). QEMU live view runs at gain 0x200000 (256x), so its floor is high: H must exceed about 4 % of Y; at 1x the same area needs about 0.3 %. 256x is the live-view AE's gain limit (4.3).
- [F] Filter registers: names from the unit's dump functions (`FUN_404d3d58` control, `FUN_404d433c` luma, `FUN_404d4a48` vertical, `FUN_404d528c` horizontal, `FUN_404d5b34` window), values read from the plain-storage stub in QEMU still live view (same before and during the half press):
  - 0x20042080 `AFMTRXRR/GR/GB/BB` = 77, 75, 75, 29 (sum 256: one luma per Bayer quad); knee `AFKNB/INC/OFS` all 0.
  - 0x20042280 `AFHSCTLA/B` = 1, `AFFIRHBA` = `AFFIRHBB` = 0xe0002010, 0xf0: **5 taps 16, 32, 0, -32, -16** (signed bytes; a [1 2 1]-smoothed derivative), `AFCOR1HA/B` and the coring curves `AFCORB/INC/OFS` 0, `AFGAINHA/B` = 0x40 [G: 1.0 in Q6], `AFIIRHBA/B` = 0x3921, 0xe978 (format not decoded).
  - 0x20042200 `AFVSCTL` 3, `AFVSH` 22, `AFVSHW` 668, `AFIIRVB` 0x3921, `AFCOR2V` 0.
  - Area block: +0x1c `AFDATAS` (Y), +0x24 `AFDATAL`, +0x28 `AFDATAH0` (the H the search reads, path A), +0x2c `AFDATAH1`, +0x34 `AFDATAV`, `AFDATAMAX/MIN` 12 bit: **luma is 12 bit**.
- What the firmware expects: Y = sum over the window's quads of 12-bit luma (m = mean luma, 0..4095: the stub's x 4 per pixel is right, for that reason). H per quad = |FIR| of the luma rows; with the taps in Q6 a ramp of slope s gives 2 s and an edge of height D sums to 2 D (4 outputs 0.25, 0.75, 0.75, 0.25 D). A flat area gives H/n near sigma (contrast about 0); a textured area must beat sigma, which grows as sqrt(mean luma x gain).
- Patch for review, `ext/af-hpf.patch` (not applied): `af_stats` runs the 5-tap FIR on the small frame's rows and scales it to 12-bit luma per quad (factor 16 / 64 / 4 per window pixel = 8 on a ramp instead of 32); V stays a plain step x 8 (its IIR is not decoded). Tested on a scratch build: `tests/test_qemu_lv_af.py` passes (+600: -21 pulses after 4.9 s, was -15 after 2.4 s; -700: +58, was +20), `tests/test_qemu_af.py` passes; an 8-offset sweep (+-150 .. 2000) **8/8 in focus before and after** (errors 16..49 pulses after, 15..59 before). Left [G]: the taps' Q6 scale, IIR bypassed (`AFHSCTL` = 1), and that the small frame's pixel steps stand for sensor-quad steps (the real unit sees finer detail; the old x 32 was in effect that 4x).

### 4.3 Where the AF gain comes from, and why QEMU sits at 256x (2026-11-28, static)

Chain, back from the AF (all [F] from the decompilation unless marked):
- `ContrastAfService+0x3ed4` (with `+0x3ed0` Integ time us, `+0x3ec8` Hsync ns, `+0x3ecc` Vsync us, `+0x3ed8` F-number; names from the dump `FUN_405c53c0`) is copied at AF set-up by `FUN_405cd97c` from a sensor-info block at `FUN_4054c470()->+0x18` + 0x34c8 (gain at +0x34d4; +0x34e8 for display states 0x1a/0x27), and again in `FUN_405cc304` via the pointer `+0x78`. `FUN_405ca894` / `FUN_405c8600` rescale it once (gain x Integ / const, Integ set to 20000) in one branch (`+0xbf93` = 1).
- That block is `LiveViewServiceAeAfAwb`+8 [G: same object] and is written per frame by `FUN_406977c8`: gain = `LVAeAfAwb+0x5ac` (else `+0x69f8` or `+0x5d68` in two special cases); `FUN_4069e7c0` writes it from the 6-gain array `+0x6a48`. `FUN_4069cc5c` sets `+0x5ac` = `+0x590` = `+0x6870`.
- `LVAeAfAwb+0x67dc` is the LV exposure engine, so `+0x6870` = engine+0x94 (and integration `+0x6874` = engine+0x98). Only `FUN_409b311c` writes it, at the end of the AE program `FUN_409b3c94` in mode 0x12/0x13: **gain = max(0x2000, gain_req x t_req / t_max)** (`FUN_409b315c`), where `FUN_409b378c` caps gain_req at engine+0x214 << 13, and `FUN_409b3c60` sets engine+0x214 = 0x100 on every run. **So 0x200000 is the LV AE's gain limit (256x); 0x2000 = 1x (confirms Q13).**
- The exposure the engine works to, engine+0x68 (`LVAeAfAwb+0x6844`), is written per frame by `FUN_408ec1d8`: current exposure x 2^(c / 256), c = `AutoExposureService+0xc80` clamped to +-0x500 (+-5 EV per frame). `AutoExposureService::vfunc_5` (0x408ee45c) works c out as target (`FUN_408ed718`: log of 0x233, plus exposure compensation) minus the level `FUN_4098f0c0` meters on the grid at `AutoExposureService+0xc10` (one u32 per cell: 256 log2 of a 12-bit luma, see 4.4; grid w x h at `**(AES+8)`). `WhiteBalanceCalcPipeService` (`FUN_403bb240`) calls vfunc_5 on message 0x608002 from `LiveViewService` (pipe slot +0x9d4).
- Why 256x in QEMU [G, not run]: that grid is the PrePro AE statistics, which QEMU does not model (see the note above `on_display` in `kp-stub-liveview.c`). A dark or empty grid meters far below target, so every frame asks +5 EV until the integration time is at its maximum and the gain at the 256x cap. This is the image-sensor metering of live view, not the AE-sensor photometry `FUN_409d62cc` of `docs/qemu-plan.md` Q8 (that path stays zero in live view); not traced further here.

Real KP, bright scene [G: assumes 1x = ISO 100, t_max about one frame, 1/30 s]: gain stays at the 0x2000 floor once 2^EV > N^2 x 30, that is above about EV 8 at f/2.8 or EV 10 at f/5.6; daylight (EV 12..15) gives 1x and a noise floor near 0.3 % of Y (4.2). 256x is reached only near EV 0 at f/2.8.

QEMU fix (not applied):
- `shortcut:` hook `FUN_409b311c` (0x409b311c, ARM) and lower `r0+0xe8` (the engine's new gain) to 0x2000: the AE then behaves as in a bright scene and the AF gets gain 1x; nothing else in QEMU reads this exposure. Upgrade when the gain must follow the scene.
- Upgrade: fill the AE grid with the frame source's luma scaled by the exposure the engine chose (`+0x6870` x `+0x6874`), so the loop can close. A fixed picture without that scaling would drive the gain to one of its limits. Who fills the grid: 4.4.

### 4.4 Who fills the AE grid: PrePro AE/AWB unit, PW6 DMA, two pipe messages (2026-11-28, static)

All [F] from the decompilation unless marked. LVA = `LiveViewServiceAeAfAwb` (`LiveViewService+0xaa4`), LVS = `LiveViewService`.

- **Hardware: `CProAeAwbUnit` at 0x20044000** (`PreProcessDriverFactory` +0x08; dump `FUN_4038c068`). Registers: AETRG +0x00 (bits 0..1 as AFTRG), AEAWBCTL +0x04 (mode bits 0..2, = 2 in LV), **AEV +0x08 / AEH +0x0c** (grid start), **AEVW +0x10 / AEHW +0x14** (block size), **AEVBC +0x18 / AEHBC +0x1c** (block counts h / w, 7 bit), AECW +0x20, AWBCW +0x24 (two count-window fields each), AEYKRR/GR/GB/BB +0x28..+0x34 (= 77, 75, 75, 29, the AF unit's luma matrix), AWB limits +0x38..+0x70, LINE* +0x80..+0xa4. Set by `PreProcessService::SetupAeAwb` 0x406f8834 / `UpdateAeAwb` 0x406f89dc from the recipe block `recipe+0x94` (`FUN_409c6b10`: +2 AEH, +4 AEV, +6 AEHW, +8 AEVW, **+0xa w, +0xc h**, +0xe/+0x10 AECW, +0x12/+0x14 AWBCW, from tuning `+0x80..+0x92`).
- **Output: PrePro write DMA PW6** (`m_arpcWriteDma[6]` = `PreProcessService+0xa0`, base 0x20040000 + 0x4900 + 0x100 x 6 = **0x20044f00**; PWCHTRG +0, PWS +4, PWAXCTL +8, PWCHCTL +0xc, PWCHINTENB/FLG +0x10/+0x14, **PWSA +0x1c** = destination, PWLSIZE +0x20). SetupAeAwb's 4th argument is the destination: **`recipe+0x54`**, the recipe's AE buffer (`LiveViewProcessRecipe::SetBufferIndex` case 1: pool `recipe+0x8c` +4 + 4 i, 4 buffers, size at pool+0x100). Only error IRQs are named (`[PRO] IRQ PRO PW6 DMA_ERR`, `[CBS] ... PW6_AEAWB`); no done IRQ is waited for: the buffer is used in the LV frame path.
- **Raw layout** (from the reader `FUN_4057e72c`): per grid row, w u32 **Y sums**, then w cells of 4 u32 **{N, R sum, G sum, B sum}** (row stride 5 w u32, total 20 w h bytes). Source descriptor LVA+0x6ac8 (`FUN_4069cb8c`): u16 w, u16 h, OB R/Gr/Gb/B +4..+0x10 = 0, gains Q13 +0x14..+0x20 = 0x2000, buffer +0x24 (= `recipe+0x54`, set at +0x6aec by `FUN_4069e45c`), Y count +0x28 = AECW a x b / 4.
- **Conversion, message 0x608001** (LVS pipe slot 7, `FUN_4067145c(lvs, 7, LVA+0x6b1c, 1)`; `WhiteBalanceCalcPipeService` `FUN_403bb240` -> `FUN_4057e72c`): per cell, plane = clamp((sum - n x OB) / n x gain >> 13, 0, 0xfff), n = Y count for Y, N for R/G/B (G feeds both Gr and Gb planes). Output descriptor **LVA+0x6c4c**: u16 w, h; u16 planes **Y +4, R +8, Gr +0xc, Gb +0x10, B +0x14** at `*(LVA+0x30)+0xe0` + {0, 2, 4, 6, 8} x w h; N (u32) at +0x1c.
- **AE, message 0x608002** (slot 8, `FUN_4067145c(lvs, 8, LVA+0x69f4, 0)`; payload `FUN_4069cb2c`: {&LVA+0x6c4c, engine LVA+0x67dc, 0, ...}) -> `AutoExposureService::vfunc_5`, so `AES+8` = LVA+0x6c4c and `AES+0xc` = the engine. **`FUN_408eda88` fills `AES+0xc10`** (`m_ardwLogAeData256`, 0x1000 bytes): per cell, G = min((Gr + Gb) / 2, 0xfff), **Y' = (219 G + 168 ((R x (k x 0x15f0 >> 13)) >> 13)) >> 8** (k = u16 `*(AES+0x1c)+0x5c`, [G] 0x2000: Y' = 0.86 G + 0.45 R), cell = `FUN_40950838(Y')` = **256 log2 Y'** (table 0x40b29d98 in 1/256 EV). Target `FUN_408ed718` = 256 log2 0x233 (Y' = 563, 13.7 % of full scale) + compensation. `FUN_4098e674` averages rows 5..26, cols 3..28 with a fixed 32-cell row stride: **w = 32**, h >= 27 ([G] 32 x 32; the real counts are `recipe+0x9e/+0xa0`). An empty grid gives Y' = 0, log 0, c = +9 EV, clamped to +5 EV per frame: the 256x of 4.3.
- **Sequence** (`FUN_40678d88`, state LVA+0x6a06, run from `FUN_406792b4` <- LVS frame handler `FUN_4067ab78` when `FUN_4069eb0c(LVA)` and LVS+0x7fc = 0): 0 -> 1 (slot 10); **1: 0x608001** (convert), -> 6; reply flag 0x20000 -> 2 (`FUN_4067aad0`); **2: 0x608002** (AE), `UpdateAeAwb`, -> 7; reply 0x400000 -> 3; 3: 0x608001 again (AWB, payload byte 0 cleared by `FUN_4069e744`) and **`FUN_4069e858`: LVA+0x6ac0 = LVA+0x682b** (= engine+0x4f = `AES+0xc71`, [G] the AE-settled flag: set when the level stays in band for 2 runs, `FUN_408ec7f4`) -> 4 -> 8 -> 5 -> 0.
- **Is 0x608002 sent in QEMU?** No doc, test or log in the repo names 0x608002, `FUN_403bb240` or vfunc_5 running: not known. Indirect: `on_display` in `kp-stub-liveview.c` forces LVA+0x6ac0 = 1 because it "never sets"; 0x6ac0 is the AE-settled flag copied in state 3, so either vfunc_5 runs and never settles on the empty grid (fits 256x) or the sequence stalls before state 3. In QEMU 0x20000000..0x28000000 is an unimplemented device (reads 0), so nothing writes the PW6 buffer. Check first: LVA+0x6a06 per frame, and a hook log at 0x408ee45c.

**Stub plan** (`qemu/hw/misc/kp-stub-liveview.c`, not applied):
- Write the raw buffer as the unit would, so 0x608001 (AWB) and 0x608002 (AE) both see it: new `ae_stats(s)` next to `af_stats(s)` in `vsync_tick`. For each recipe in `s->recipes`: `dst = kp_r32(recipe + 0x54)`, skip if 0; w = u16 `recipe+0x9e`, h = u16 `recipe+0xa0` (32 x 32 max), n = u16 `recipe+0xa2` x u16 `recipe+0xa4` / 4 (the firmware's Y count). Cell (i, j) covers the frame rectangle [i, i+1) fw / w x [j, j+1) fh / h of the smallest filled frame (shortcut: the AEH/AEV/AEHW/AEVW window taken as the whole frame).
- Value per cell: **P = min(4095, lin(mean Y8) x (gain / 0x2000) x t / K)**, lin(v) = (v / 255)^2.2, gain = `kp_r32(LVA+0x6870)`, t = `kp_r32(LVA+0x6874)` read at the previous VSYNC (the exposure of the frame now read out, as `af_d`); LVA pointer cached in `on_display` (`kp_r32(arg0 + 0xaa4)`); K a QOM knob, calibrated so a test scene settles at gain 1x with t below its maximum ([G]: unit of +0x6874 not decoded). Write Y sum = P n into u32 [row 5 w + i], cell {N = n, R = G = B = P n} at u32 [row 5 w + w + 4 i] (grey: AWB stays neutral). Since R = G, Y' = 1.31 P: the AE settles at P of about 431.
- Expected: c drops to 0, gain falls toward 0x2000 in bright scenes, the AF noise floor goes from ~4 % to ~0.3 % of Y (4.2), and LVA+0x6ac0 sets by itself, so the `on_display` force can go. Fallback if the sequence never reaches state 2: hook vfunc_5 entry (0x408ee45c) and write the R/Gr/Gb/B planes of LVA+0x6c4c directly (same P); or the 4.3 `shortcut:` gain hook.

## 5. Parameters that set AF speed and behaviour

"RAM" = a field of a live object (written by a debug stub or the monitor at run time, no patch of code). "Image" = a literal or table inside the loaded CC/DC image in DRAM (QEMU can write it at run time; on the camera it is a code patch, `docs/af.md` has patch proposals). Defaults are read from the image.

### 5.1 Phase AF (CC)

| Parameter | Address | Meaning | Default | Where |
|---|---|---|---|---|
| K value (pulses per mm) | `AfPulse+0x5a` (object from `FUN_40061cfc()`) | lens constant; converts defocus to pulses | 360 (`lens=kaf` test ROM) | RAM (from lens data) |
| Backlash | `AfPulse+0xf8` | pulses of backlash drive before the real drive | from lens | RAM |
| Search / min drive | literals in `FUN_4006efcc` 0x4006efcc, `FUN_4006e388` 0x4006e388 | 0x14 = 20 pulses = shortest drive; level thresholds 20 and 4 pulses remaining | 20, 4 | Image |
| Drive level timer | literals 500 / 1000 / 2000 in `FUN_4006e388`, `SetStartPwmDrive` 0x4006f700, `AfMotor::PwmTimerControlProcess` 0x4006df84 (`level x 500`) | supervision slice per level, µs | 500, 1000, 1500, 2000 | Image |
| PWM phases | `FUN_4006e95c` (on 1000 / off 500 at level 1; 500 / 1000 or 2000 at 2, 3) | motor power per level | see 2.3 | Image |
| Timer override | `AfMotor+0x92` (ushort), `AfMotor+0x78` (ushort, contrast mode) | replaces the level timer when non-zero | 0 (not set); writers not found | RAM |
| Slow-down distance table | 0x40103a3a (2 shorts per 100 pulses, one per direction, 29 rows; `FUN_4006ee18` -> `AfMotor+0x80`) | pulses left when full power ends and level 1 starts (section 8) | 100, 200, 300 | Image |
| Reverse-brake time | `AfMotor::GetReverseBrakeTime` 0x4006e288 constants 0x4d, 0x7d, 0xa5, 0xcd (x 4 µs by level) | brake time at the end of a drive | 0x4d..0xcd | Image |
| Stall timeout | `FUN_4006dd38` 0x4006dd38 returns 0x1e | ms without a pulse before the drive is stopped | 30 | Image |
| Drive error timeouts | 0x3e9 (1000 ms) in the `AfMotor` sequences; 0x1e (30 ms) `AfWaitForReverse` | | 1000 ms | Image |
| In-focus width W | `AfFocus::SetInFocusWidth` 0x4006236c, table 0x40103313 = 12, 13, 15, 18, 22, 26 per aperture step, scale `+0xd3 / 32` | how close counts as focus | 12..26 (1/256 mm) | Image table + RAM scale |
| Check-focus width | `AfFocus::SetCheckFocusWidth` 0x40062eb8 | W + contrast dependent margin + 25 | | Image |
| Windows, hold times, motion threshold, AF.A thresholds | `docs/af.md` "Phase AF-C" (`G_ALG` 0x402005b8 fields, `SetHoldTime` 0x400850ec, W + 15 at 0x40085404) | AF-C and tracking behaviour | 400/800/1200 ms hold, W + 15 | RAM (windows) / Image (literals) |
| Magnification M | `AfOperationData+0xd2` (`GetSfMagnification` 0x4005115c) | shift to defocus gain | 232..238 | RAM (adjust data) |
| Integration time, gain, AGC | `AfSensorData::SetIntegralTimeZoneData` 0x4009cac4, `SetGainStep` 0x4009cb20, `AfSensorSoftAgc`, `AfSensorIntegral`, `AfSensorExtraGain` | measurement time per zone (4 µs/step), gain 1x..64x | per zone, from light | RAM (per run) |
| Release timeout | 0x3e8 in `AfControl::WaitLensStopBeforeExposure` 0x400569b8 | ms | 1000 | Image |
| Measurement cycle | no constant: the cycle is integration + A/D + SPI read + processing; one SPI read is `n x 0x80` bytes per row, 12 rows | | 12.6 ms in the emulator | emergent |

Candidate levers for **faster AF.S** ([G], to be tested with the model; risk = mechanical): the drive level slices and PWM phases (higher duty at the end of the drive: the last 20 and 3 pulses run at 1/2 and 1/3 power), the thresholds 20 and 4 (later slow-down), the brake table, backlash pulses, the 112 ms start-up gap if it is real, the 12.6 ms measurement cycle (SPI read time: rows are read one at a time with an end check in between), and the integration time ceiling.

### 5.2 Contrast AF (DC), from `docs/af.md`

| Parameter | Address | Default | Where |
|---|---|---|---|
| Search speed override `CAF_SetSearchParam` (pulses/s) | `ContrastAfService+0x15d68` | 0 = computed | RAM (debug command) |
| Movie speed cap per lens | table 0x40aaa73c, default period 1250 us at 0x406ca02c, 0x406ca0d4 | 800 pulses/s | Image |
| Still limits per lens | table 0x40aaa6f4 | 6944 / 250..3003 | Image |
| Still cap, body-driven lens | `movweq r6, #7000` at 0x405ca6e8 | 7000 | Image |
| Step multipliers 4.8 / 2.4 / 1.2, depth 0.06 mm | 0x405ca4e0.., 0x405cb2c8 | | Image |
| Wobble step 1275.0 | 0x4091e7b0 | 36 pulses at f/2.8, K = 1000 | Image |
| Wobble hunting thresholds | float literals listed in `docs/af.md` | 0.008..0.05 | Image |

## 6. Build plan for the model in QEMU

House style: `qemu/hw/misc/kp-stub-<name>.c`, one file per Python module, hooks through `kp_hook(addr, KP_CC, fn, opaque)` (`kp-hook.h`: `kp_arg`, `kp_return`, `kp_wait`, `kp_r32`, `kp_read`, `kp_write`, `kp_ext_irq`, `kp_irq`), timers on `QEMU_CLOCK_VIRTUAL`, shortcuts commented `shortcut:`, pin levels through `kp_gpio_set_level` (`kp-ui.h`). Time: run with `-icount shift=0,sleep=off` for host-independent numbers; every device timer uses the virtual clock.

### 6.1 Devices and hooks

1. **`kp-timer32.c`: event-count mode.** When a timer's CSL (bits 10..12 of TMCSR) is 3, TMR does not run on the 27 MHz clock; it decrements by one per `kp_timer32_count(n, pulses)` call from the motor model; underflow (TMR 0 -> reload or stop) latches UF and raises the timer IRQ (timer 2: GIC 130). `timer32.py` has the same gap (CSL = 3 treated as a divided clock). Smallest change: a hook-free function in the timer device that the motor model calls.
2. **`kp-stub-afmotor.c`** (new): the body motor and the lens position.
   - State: `pos` (pulses, float or int), `target`, `dir`, `level`, a pulse timer.
   - Observe the firmware, do not replace it. Hooks on the drive primitives (all in CC): `FUN_4005e7b0` (PWM A: on, off), `FUN_4005e744` (PWM B: on, off), `FUN_4005e498`, `FUN_4005e46c`, `FUN_4005e570`, `FUN_4005e608` (presets), `FUN_4005e81c`, `FUN_4005e848` (coast), `FUN_4006da98` (stop). From the arguments the model knows direction and duty. Call the original (`return false` from the hook), as the afsensor stub does.
   - Speed: `rate = duty x R_max` pulses/s (**calibrate** `R_max`; start from 3000 and check the 30 ms stall limit and that level 3 still produces pulses faster than every 30 ms; contrast AF caps give 800..7000 pulses/s for the same motor: `docs/af.md`). Start with a step in the first 5 ms (acceleration) if needed.
   - Pulse: every `1/rate` s, `pos += dir`, `kp_timer32_count(2, 1)`, set EXIU 16 pending (`qemu_irq_pulse(kp_ext_irq(16))`). The firmware's `FUN_4005ed50` (pending flag) reads the EXIU REQSTA/RAW bit, so the EXIU edge channel must be configured (the firmware does) and the pulse must latch (edge channel: latches until REQCLR, `kp-exiu.c`).
   - Timer 5 needs nothing (it is a normal reload timer, interrupts at `level x 500` µs).
   - UDC ch 3: only for contrast AF (`AfAccessor+0xec == 1`): count register 0x2c014060 follows `pos` (a small register device) and the UDC interrupt GIC 95; not needed for AF.S.
   - Stop condition: with PWM off the position stops; the model adds a short coast (a few pulses) when mode 3/brake is set.
   - Lens position to image: expose `pos` (QOM property, read-only) to the sensor model.
3. **`kp-stub-afsensor.c`** (extend): the pixel data.
   - Level A (start here): hook **`AfCorrelation::OperateCorrelationAll` 0x4007d2e0** (entry; args A, B, n are in r1, r2, r3) and write the synthetic images into the two buffers before the real code runs: `A[i] = P(i)`, `B[i] = P(i - s)` for `i` in `[0, n + 2 * range)`, 16-bit LE, with `P` a textured pattern (see 3.3), `s = round(c x (target_pos - pos))`. The real correlation, defocus conversion and all decision code then run on the data. Caveat: the correction code before it runs on zero data (harmless).
   - Level B (later, for the PPU transfer time and the raw format): hook **`FUN_400764ac(ppu, ppu_addr, length)`** (0x400764ac): fill `*(ppu+0x144)` with `length` bytes of the raw rows (ch 0: 0x110000.. -> SRAM 0x0100a000+, ch 1: 0x128000.. -> 0x0100c370+), return 1 after a delay of `length x 8 / spi_rate` (SPI rate unknown; `PPU AfSensor ReadRequest Comm Time` prints the real transfer time, 3.2 and `FUN_40076374`). Needs the raw-to-wave mapping (3.2) and is only worth it if the read-out time is a lever.
   - Shift model: the lens "target position" is the subject distance in pulses (a QOM property, or a function of the frame source for later); `defocus [1/256 mm] = (target - pos) x 256 / K` (2.3, [F]); `s = defocus x 256 / M` in correlation shift units (**calibrate with step 6.4**, M about 235).
   - Integration time: keep the stub's fixed ADEND times (0.2 ms rise, 0.8 ms fall) at first; then use `0.004 ms x integral_steps` read from `AfSensorData` zone data so the integration time follows the pattern contrast (low light = long integration, the biggest real-time cost besides the drive).
4. Done in `kp-stub-liveview.c` and `kp-stub-afmotor.c` (4.1). Plan was: **`kp-stub-afcaf.c`** (later, contrast AF): registers 0x20042000 (control: AFTRG, AFEBEN, AFINTENB, AFINTFLG, as plain storage plus a flag) and 0x20042400 + 0x80i (H, V, Y). Compute them per frame from `kp-framesrc.c` luma, write them, set AFINTFLG, raise the frame interrupt (find the factor, see 4). Then `Wobbling` and `ContrastAfService` run on a webcam.

### 6.2 Calibration of the shift unit (do this once)

1. With hook A, set `s` to a constant (0, +4, +8, -8 samples) and read the result at `AfOperationAccessor::GetBackupDefocus` (0x4004fee4, block 0x55) or at `AfPredictor::MeasureDefocus` return, or from the AF log line (`AfDebug` `Defocus [1/256mm]`).
2. Fit `defocus = g x s`; set `c` in the sensor model so that `(target - pos) x 256 / K = g x s`. Expect g of the order of 20..60 (1/256 mm per sample), [G].
3. Repeat for another block type and for the sign (SA/SB order).

### 6.3 What to measure and where to log (virtual time, one `kp_log` line each)

Log `t_ns`, event, key values; the first column of 1.2 gives the order. Points:

1. SWS pin change (key device) and `FUN_400799d4` (CC sees it).
2. First AF task turn `FUN_400207b8`; pass start `FUN_40059728` (and the idle gap before the first command, 1.2).
3. Integration: `FUN_400a2ab4` (start, mode), ADEND rise and fall, `AfSensorReadout::OnInterrupt` entries, `FUN_400a301c` return.
4. Read-out: `FUN_400a27f8` entry and exit, `WaitAdEnd` entries (ch), each `FUN_400764ac` (length, duration).
5. Compute: `AfCorrelation::OperateCorrelationAll` entry/exit, `AfPredictor::MeasureDefocus` exit (defocus), `AfControl::OutFocusProcessInPredictorNg` or `FUN_40058e18` (decision), pass end `FUN_4004bcc8(.., 9)`.
6. Drive: `FUN_4006efcc` (kind, target pulses), first PWM write, first pulse, level changes (`AfMotor+0x6f` read after each pulse), underflow IRQ (target reached), `FUN_4006da98` (stop), `AfBacklashDriveSequence` entry/exit.
7. Result: every `AfAccessor::AfAppReturnProcess` code (focus OK) and release.
8. Derived numbers per AF.S: total (half press to focus OK), time in integration, in read-out, in compute, in drive, in the fixed waits; number of measurement cycles and drives; final defocus against W.

Run the same scenario with the speed parameters of 5.1 changed at run time through a QOM property that writes the image word or the object field after the CC reaches the AF task (the hook that sees `FUN_400207b8` first) and compare the 8 numbers. The mechanical risk of a parameter is judged by the pulse rate it implies against the 30 ms stall limit and the brake table, not by the model.

### 6.4 Open questions and guesses to check first

1. [G] The 112 ms gap between the first pass (1268.4) and the first command (1380.2): what the task waits for (a DC command? the lens-info exchange?). Trace `FUN_40024f98` and the CoreCom path; if real, it dominates AF.S latency from a cold half press.
2. [G] Encoder pulse rate per PWM duty and the meaning of `FUN_4006ea30` (timer 5 without pulse); read the rest of `AfMotor` (0x4006e95c..0x4006ea30, `FUN_4006ec38`) and `AfTestData`; the debug log ("Pwm", pulse interval array +0x98) would give real values.
3. [G] The unit of the interpolated correlation shift and the real value of M for the user's body (`AfOperationData+0xd2`, adjust data).
4. Answered in 4.1: no AF-unit interrupt (the frame event is `FUN_405cf04c`), inputs H, Y, gain, npix, pulses. Noise table and filter registers: 4.2 (IIR format and the taps' scale open). Open: where the area windows sit in multi-area and face modes.
5. [G] Timer 2 clock source (event count) and which pin is EXIU 16 (the model does not need it).
6. [G] PWM register layout (`FUN_40038584`: control registers at +0x201c / +0x202c of the 0x2c010000 block) and mode 1/2/3 bit meanings (0x200, 0x201): only the argument-level hooks are used, so this is not blocking.
7. [G] Focus confirmation: which `AfAppReturnProcess` code or CoreCom message carries "focus OK" to the DC (`AfCoreComAccessor`, `FUN_4004e5c4`, `FUN_4004e81c`); needed for the "half press to confirmation" timestamp. Until then use the AF log state ids (`FUN_4005d504`, ids 0xb..0x12) as the markers.
8. [G] Names of the AF task and its priority; the raw-to-wave mapping of the SPI rows for the level B sensor model (3.2).
9. [G] SDM/DC lens path: the lens command answers (`0x8912`, `0x8203`, `0x8016`) for lenses that move themselves; a second step once the screw-drive path works.

## 7. Results (Q7, QEMU, `tests/test_qemu_af.py`)

**AF.S reaches focus OK.** With `lens=kaf` a half press (`sws`) makes the firmware's own chain measure, drive the body motor and settle; the lens ends within the in-focus width of the target. Everything is the firmware's code; the model supplies the encoder pulses (motor stub), the line images (sensor stub) and the timing taps (log stub). Several corrections to section 1..6, all [F] from the runs:

- **Focus OK** is the return code **0xc of `FUN_400582e4`** (`AfControl`, called in the pass `FUN_40059728` or its twin `FUN_40059d38` after the decision: 0 = first drive, 1 = correction drive, 0xc = in focus). The pass then logs `AfDebug` state 3, calls `FUN_400581a0(this, 0xc)` and locks: `FUN_40059728` runs every 7 us (state 1, checkpoint `AfAppReturnProcess` 9). The tap `decision` of `kp-stub-aflog.c` logs it. (A beep or an AF frame was not looked for: the LCD is blank during a half press, see section 8.)
- **The CC measures all the time**: while no half press is active the pass `FUN_40059d38` ("pass_c") runs a full measurement (integrate, read, 85 blocks) every 6.3 ms (that is the 12.6 ms of section 1.2 on QEMU timing). A half press does not start AF; it changes the pass to `FUN_40059728` 1 to 5 ms later, which uses the last measurement: first drive at +5 ms. So a subject that moves at the press can end in focus OK at once on a measurement of the old one (no drive): `tests/test_qemu_af.py` failed 5 runs in 32 that way when the last idle measurement was 8+ ms old (the CC's 1 ms tick then stalls about 5 guest ms: the firmware's own flash exchange, next item), and now moves `target` 30 ms before the press.
- **The CC's tick stalls ~5 ms in its flash exchange (firmware, not the emulator)**: about every 128 guest ms `CMainApplication::WaitFlashCom` (0x40021B54, 8 callers, which one not traced; `flash_com` tap, level 1) clocks an exchange on the A9 global timer: two 100 us steps, then comparator 0x6e1b7 (451000 counts, 4.5 ms) with GIC 27 enabled and GIC 50, 61, 93, 129 (the 1 ms tick), 200, 208, 209 and 216 **disabled in the distributor** (QEMU `-trace gic_disable_irq`), and busy-waits on a RAM flag that the GIC 27 handler sets. The tick and everything else on the CC wait until it ends; the pending GIC 129 is taken right after (gap 4.8..5.7 ms). It lies at the same guest times with or without QMP calls (stop/cont, qom-set, qom-get) and at both tap levels; "after QMP calls" was chance (tests poll every 10..30 ms). The Python emulator shows the same 4.6 ms wait (docs/soc.md). Not known: whether a real KP with no flash on the hot shoe runs the exchange this often. `tests/test_qemu_cc_tick.py` checks that every gap over 1.5 ms holds a flash exchange.
- **What starts the pass**: `FUN_4005a3cc` (called by `FUN_4005bc20`, `PowerHoldService` on the 1 ms reload-timer-1 interrupt, GIC 129) reads the half-press switch itself (`FUN_4005f520` = bit 1 of 0xD0004008, 0 = pressed). Not the DC and not the command block `FUN_40020734` (that stays 0,2,3 in both emulators).
- **The correlation is not called by the correlation stage with the sensor data**: `OperateCorrelationAll` is only reached when the wave data pass the contrast check `FUN_4007aab8(this, A, B, n)`, and `AfFilter` flattens A and B (to 16384) before `AfPredictor::MeasureDefocus` (0x40098898, same A, B, n, args r1..r3). The sensor stub therefore writes the scene at **both** entries. The buffers lie in the heap among live objects (`0x7ffc....`, A and B 0xfc8 apart): write exactly n samples, no margin (a margin before A overwrote the `PowerHoldService` busy byte and stopped the whole CC service: AF never started).
- A drive is not one count: `FUN_4006ee7c` reloads reload timer 2 every 2.5 ms with the pulses still to go (the firmware re-measures during the drive); the drive ends when the level logic of 2.3 stops it and the next pass decides 0xc.
- Positive defocus makes the firmware drive half-bridge B (`FUN_4005e46c` / `FUN_4005e570`); the model moves the lens toward the target on B (+1). A target beyond the infinity end (negative from the start position) gives decision 0xc at once (no drive possible).

**Constants of the model** (calibrated with the constant-shift run: force `shift-force` = 100000 + 16 x s, read `defocus` after `FUN_4008002c`):

| Constant | Value | Source |
|---|---|---|
| shift unit of the correlation (`FUN_4008002c` argument) | about 256 per sample (s = +8: 2086, s = -8: -2030, s = 0: 17..19) | run |
| defocus per sample of shift | about 115 units of 1/256 mm (+8: 920, -8: -860; blocks 0x35/0x36 type 3 halve M = 232) | run |
| `shift-gain` | 60 / 10000 sample per pulse = 0.006 (1 pulse = 256 / K = 0.711 units, K = 360 pulses/mm) | measured: +400 pulses read back as defocus 294 (275..301 by block), 413 pulses driven |
| scene | 4000 +- about 2000 counts, 5-tap smoothed pseudo-random edges (LCG seed 12345), B = scene shifted by (target - pos) x gain with linear interpolation | stub |
| `R_max` (`rmax`) | 3000 pulses/s at full duty; pulse rate = duty x R_max, duty = on / (on + off) of the PWM call (`FUN_4005e874`, `e7b0`, `e744`) or 1 for the full-power presets | assumption; the firmware's 30 ms stall limit is not hit, level 3 (duty 0.2) still gives 600 pulses/s |
| ADEND timing | rise 0.2 ms, fall 0.8 ms after the edge was taken (unchanged) | stub |
| time scale | `-icount shift=0`: one guest instruction = 1 ns | QEMU; the real CC clock is not known, so times scale with that |

**Profile** (`tests/test_qemu_af.py`, `-icount shift=0,sleep=off`, guest ms from the half press, +-1 ms because the press time is the guest ms counter; `table.py`-style run, lens at rest at the start of each row, targets in pulses from the lens position):

| target | final error | key seen (`pass`) | first correlation | drive start | drive end | confirm measurement | focus OK | drives |
|---|---|---|---|---|---|---|---|---|
| 0 | 0 | 5.4 | 1.1 | - | - | 1.1 | 8.6 | 0 |
| +100 | -42 | 5.6 | 1.2 | 5.6 | 234.5 | 243.1 | 244.8 | 4 |
| +400 | +10 | 5.6 | 1.5 | 5.6 | 184.5 | 193.4 | 198.6 | 1 |
| +800 | +6 | 5.8 | 1.4 | 5.8 | 341.5 | 351.0 | 357.4 | 1 |
| +1500 | +10 | 13.6 | 1.8 | 13.6 | 606.2 | 607.6 | 614.9 | 2 |
| +3000 | +10 | 6.6 | 0.9 | 6.6 | 1098.1 | 1100.4 | 1107.6 | 2 |
| -800 | +17 | 5.6 | 0.9 | 5.6 | 335.5 | 345.2 | 351.9 | 1 |

(first integration is 0.2 to 7 ms: the idle measurement is already running, so "first correlation" is the measurement before the pass takes over.) Reading: **the drive is 95 % of the time** (about 0.4 ms per pulse at the start rate and 1.7 ms per pulse in the last 20 pulses): +400 pulses take 180 ms, +3000 take 1.09 s. A short move is expensive (+100: 4 drives, 245 ms: the 20-pulse minimum drive and the slow tail, the correction drives repeat). The tail (drive end to focus OK: 6 to 15 ms) is one measurement cycle plus the decision; the half press itself costs 5 ms.

**The 112 ms gap is not a half-press wait.** In the Python run it was the start-up of the AF task (first pass at 1268.4, nothing until 1380): the half press at 1200 fell into the boot of the CC and the gap was read as a reaction to it. On QEMU the half press reaches the pass in 1 to 5 ms (above). What the gap really was is not reproduced: at start-up QEMU shows one 35 ms hole (the first integration at 176.6 ms waits for the ADEND falling edge that the sensor stub loses because the firmware has not unmasked INT1 yet: `AF_SENSOR_READ_ERROR`, `FUN_400a301c` times out after 31 ms). The DC side is slow instead: the DC notices a half press only at its switch scan (`SwitchService::BuildSwitchInfo` every 85..130 ms: 39, 165, 291, 421, 546 ms ...), then does `DoSwitch` and a DPU command (0x7C00, set/clear port 5 bit 1, reply 6.5 ms later; with it the status LCD goes dark); that latency, up to 125 ms, is probably what the user sees as "AF is slow to react" on the LCD but it does not delay AF.

**Taps and properties** (`/machine/kp-af`): `target`, `pos` (read only), `rmax`, `shift-gain`, `shift-force`, `trace` (1: log every PWM call with on, off and the caller, and every pulse-motor event), `poke` (write only: `addr << 32 | word` is written into guest memory, the parameter sweep of section 8), `log` (1: timeline points, 2: per-block debug; env `KP_AF_LOG` sets it from the start). Log lines `af: <virtual ns> ns <point> <r0> <r1> <r2>` on stderr (`qemu: ` lines in `Session.log`). Level 2 is 100 000 lines per guest second: the Python side cannot drain that in time; keep it to short windows.

**Open**: the lens model has no acceleration, no brake pulses after the stop, no end stops (a drive past the infinity end is not stopped); the real `R_max` and the CC clock; the AF frame and the beep were not looked at; SDM lenses (`lens=ka` has no AF); the speed parameters of 5.1 were varied in section 8; the Python emulator still lacks the line data.

## 8. Parameter sweep (`tools/af_sweep.py`, QEMU `-icount`)

Method: after boot (1.7 s guest) one image word of the CC is written through `/machine/kp-af` `poke` (never `main.bin`; the words are the ones a `MODS.INI` `patch32` would change, the tool checks the old value against the image), then a half press with the lens at rest and the target 0, +100, +400, +800, +1500, +3000, -800 pulses away. **One session per target**: a half press leaves AF state behind (a second press in the same session took 1142 ms for +1500 instead of 604). Each cell: guest ms from the half press to focus OK, number of drives, final error in pulses. The table is the output of `tools/af_sweep.py` (run to run identical: icount).

**Where the time goes (the sweep's first finding).** The move is **not** at the level-1 duty. A drive starts at **full power** (`FUN_4005e46c`/`e498`, level 0) and only when the pulses still to go fall below `AfMotor+0x80` does level 1 (duty 0.67) begin. `+0x80` comes from the **stop-distance table at 0x40103a3a** (`FUN_4006ee18`; row = (target pulses - 1) / 100, two shorts per row, one per direction): 100 for targets up to 100 pulses, 200 up to 500, 300 above. So +1500 pulses = 1200 pulses at full duty (400 ms), 280 at 0.67 (144 ms), then the 20-pulse tail at 0.33 and 0.20 (29 ms) and the brake. The table is therefore the "start braking" distance, the level 1 PWM only shapes the last 300 pulses. (Sections 2.3 and 5.1 first called the table the brake time; they now say the same as this section.) Not present on the AF.S path with the test lens: backlash (`kind` 5 drives never start: only kinds 0 and 1 occur, the KAF test ROM has no backlash) and the stall timeout; the integration-time ceiling is not modelled (the sensor stub's integration is fixed; the whole measurement is 6 to 9 ms of the 70 to 1100 ms).

| change (words, ARM instructions of the CC image) | 0 | +100 | +400 | +800 | +1500 | +3000 | -800 |
|---|---|---|---|---|---|---|---|
| base (stock) | 8.6 ms, 0d, +0 | 243.1 ms, 4d, -42 | 199.1 ms, 1d, +11 | 355.6 ms, 1d, +5 | 603.7 ms, 2d, +10 | 1110.2 ms, 2d, +10 | 349.4 ms, 1d, +17 |
| L1-off100: level 1 PWM off 500 -> 100 us (duty 0.67 -> 0.91) | 8.6 ms, 0d, +0 | 73.0 ms, 1d, +12 | 180.6 ms, 1d, +11 | 335.4 ms, 2d, +9 | 571.6 ms, 2d, +7 | 1074.0 ms, 2d, +8 | 325.3 ms, 2d, +18 |
| L2-off500: level 2 off 1000 -> 500 (0.33 -> 0.50) | 8.6 ms, 0d, +0 | 222.3 ms, 4d, -42 | 193.6 ms, 1d, +11 | 350.4 ms, 1d, +5 | 596.9 ms, 2d, +9 | 1102.2 ms, 2d, +10 | 344.4 ms, 1d, +17 |
| L3-off1000: level 3 off 2000 -> 1000 (0.20 -> 0.33) | 8.6 ms, 0d, +0 | 234.3 ms, 4d, -42 | 196.6 ms, 1d, +11 | 352.5 ms, 1d, +5 | 601.7 ms, 2d, +10 | 1103.2 ms, 2d, +10 | 347.4 ms, 1d, +17 |
| L23: L2 and L3 together | 5.6 ms, 0d, +0 | 203.0 ms, 4d, -42 | 187.8 ms, 1d, +8 | 347.4 ms, 1d, +5 | 579.5 ms, 1d, +5 | 1097.1 ms, 2d, +10 | 341.4 ms, 1d, +17 |
| T12: level 1 -> 2 at 12 pulses instead of 20 | 8.6 ms, 0d, +0 | 228.0 ms, 4d, -42 | 190.6 ms, 1d, +11 | 348.4 ms, 1d, +5 | 602.7 ms, 2d, +10 | 1104.2 ms, 2d, +10 | 343.4 ms, 1d, +17 |
| T8: level 1 -> 2 at 8 pulses | 8.6 ms, 0d, +0 | 220.0 ms, 4d, -42 | 189.6 ms, 1d, +11 | 347.4 ms, 1d, +5 | 600.7 ms, 2d, +10 | 1103.2 ms, 2d, +10 | 343.4 ms, 1d, +17 |
| T12-2: thresholds 20, 4 -> 12, 2 | 8.6 ms, 0d, +0 | 224.0 ms, 4d, -43 | 193.6 ms, 1d, +12 | 350.4 ms, 1d, +6 | 584.6 ms, 1d, +5 | 1102.2 ms, 2d, +11 | 344.4 ms, 1d, +16 |
| slice-half: level 2 / 3 / brake supervision slices 1000 / 2000 / 2000 -> 500 / 1000 / 1000 us | 8.6 ms, 0d, +0 | 243.1 ms, 4d, -42 | 197.6 ms, 1d, +11 | 355.6 ms, 1d, +5 | 586.6 ms, 1d, +5 | 1110.2 ms, 2d, +10 | 349.4 ms, 1d, +17 |
| brake-half: reverse-brake times (0x4d, 0xa5, 0xcd, 0x7d) halved | 8.6 ms, 0d, +0 | 243.1 ms, 4d, -42 | 199.1 ms, 1d, +11 | 355.6 ms, 1d, +5 | 604.2 ms, 2d, +9 | 1110.2 ms, 2d, +10 | 350.4 ms, 1d, +18 |
| tbl-x0.67: stop-distance table x 2/3 (300 -> 200 pulses) | 7.6 ms, 0d, +0 | 238.4 ms, 4d, -42 | 191.6 ms, 1d, +12 | 358.5 ms, 2d, +9 | 591.6 ms, 2d, +7 | 1094.1 ms, 2d, +8 | 348.4 ms, 2d, +18 |
| tbl-x0.5: table x 1/2 (300 -> 150) | 8.6 ms, 0d, +0 | 76.1 ms, 1d, +12 | 182.0 ms, 1d, +11 | 348.4 ms, 2d, +8 | 580.6 ms, 2d, +7 | 1083.1 ms, 2d, +7 | 337.5 ms, 2d, +18 |
| best = L1-off100 + L2 + L3 + T12 | 8.6 ms, 0d, +0 | 62.0 ms, 1d, +12 | 170.5 ms, 1d, +11 | 321.3 ms, 2d, +9 | 554.4 ms, 2d, +7 | 1055.9 ms, 2d, +8 | 311.2 ms, 2d, +18 |
| L1-off100 + table x 2/3 | 8.6 ms, 0d, +0 | 212.2 ms, 4d, -42 | 178.6 ms, 1d, +10 | 332.3 ms, 2d, +8 | 567.8 ms, 2d, +8 | 1069.0 ms, 2d, +7 | 323.3 ms, 2d, +17 |
| L1-off100 + table x 1/2 | 8.6 ms, 0d, +0 | 214.3 ms, 4d, -42 | 175.6 ms, 1d, +11 | 329.3 ms, 2d, +8 | 564.5 ms, 2d, +8 | 1067.0 ms, 2d, +8 | 321.3 ms, 2d, +18 |

**Reading.**
- All gains are small, **2 to 14 %**, because 90 % of a long move is already at full duty. The sweep cannot beat the model's `R_max` (3000 pulses/s); +3000 pulses already runs at 2700 pulses/s on average. A faster AF.S on the camera is bounded by the real motor, not by these parameters.
- **L1-off100 is the largest single lever** (-9 % at +400 / +800 / -800, -5 % at +1500, -3 % at +3000) and `best` (L1 + L2 + L3 + T12) adds a little (-14 % at +400, -10 % at +800, -8 % at +1500, -5 % at +3000).
- **+100 pulses is chaotic, not a gain.** With the stock firmware it makes 4 drives (ping-pong around the target with 14 to 30 pulse overshoots) and ends 42 pulses off; every change that happens to land the first drive differently ends in one drive (62 to 76 ms) or in 4 (220 to 243 ms). Treat it as noise of the AF decision for tiny defocus, not as a speed result.
- The drive counts +1500 1 vs 2 (T12-2, slice-half) is the same effect: whether the first drive arrives inside the in-focus width.
- Final errors do not get worse (+5 to +18 pulses; in-focus width 12..26 units is 17..36 pulses at K = 360).
- brake-half and the supervision slices only change the pauses; they show no gain except where they shift the drive count, and **their effect on a real motor cannot be judged here**.

**What depends on the model's assumptions.** (1) Speed = duty x `R_max`, linear: a real DC motor on a screw drive has friction, a load-dependent top speed and a duty at which it saturates; the gain of L1-off100 is only as big as the motor still gains speed between duty 0.67 and 0.91. (2) **No inertia, no overshoot after the stop**: the model stops the lens exactly where the firmware stops the PWM, so every braking change (table, brake times, slices, thresholds T) looks free. A real motor with a gear train coasts; the table (300 pulses of slow zone) and the reverse-brake pulses exist for that. The model cannot say where overshoot starts; **tbl-x0.67 / x0.5 and brake-half are not recommended without a measurement.** (3) No clutch slip, no end stops, no backlash.

**Mechanical risk per change** (screw-drive lens: the body motor turns the lens's focus screw through a clutch; a hard stop at an end with the motor still driving slips the clutch):

| change | risk | why |
|---|---|---|
| L1-off100 | low to moderate | the approach runs at 0.91 instead of 0.67 duty, still below the 1.00 of the cruise phase the camera already uses; arrives at the slow zone a little faster |
| L2 / L3 (0.33 -> 0.50, 0.20 -> 0.33) | low | the final landing stays slower than level 1; tail stalls less often |
| T12 / T8 / T12-2 (later slow-down) | moderate | the last 8 to 12 pulses are run faster and the brake starts closer to the target: overshoot grows with motor inertia |
| slice-half, brake-half | moderate to high | shorter reverse-brake / settle times: the motor may still be turning when the next measurement starts |
| table x 2/3, x 1/2 | high | halves the braking distance of long moves from full power; the stock numbers are what keeps a long drive from overshooting the target and, at the end of travel, from hitting the stop at speed |

**Recommendation** (apply with the MODS.INI patcher, `patch32=0xADDR,0xOLD,0xNEW`; ARM instruction words of the CC image in the CC's function `FUN_4006e95c`, address and old word verified against `unpacked/main.bin` by the tool):

1. `patch32=0x4006E97C,0xE30051F4,0xE3005064` : level 1 PWM off 500 -> 100 us (duty 0.67 -> 0.91). Best gain, lowest risk. About -9 % AF.S time on 400 to 800 pulse moves, -5 % on 1500.
2. `patch32=0x4006E9B4,0xE30053E8,0xE30051F4` and `patch32=0x4006EA04,0xE30057D0,0xE30053E8` : level 2 off 1000 -> 500 and level 3 off 2000 -> 1000 (0.33 -> 0.50 and 0.20 -> 0.33). Together -2 to 4 % alone (the +1500 move saves a whole correction drive); low risk because the landing is still slower than level 1.
3. `patch32=0x4006E3F8,0xE3500010,0xE3500008` : slow down at 12 pulses instead of 20. Gain 1 to 4 % (alone), moderate risk; **skip unless the real camera shows no overshoot with 1 and 2**.

`best` (1 + both of 2 + 3) is -14 % at +400 and -5 % at +3000 in the model; with 1 and 2 only the gain is about 1 % smaller (`L1-off100` + `L23` were not run as a pair).

**Check on the real camera first.**
- That the patched words take effect at all: the CC core runs from the image in DRAM and has its own instruction cache; `docs/stage4-stage6.md` says USR code has no `ICIALLU`. A patch applied after the AF code ran may sit behind a cached copy. Read the PWM `on / off` through the debug UART or the `trace` of the AF debug (`FUN_4005e7b0` arguments) or time one move.
- That the motor really runs faster at duty 0.91 than at 0.67 (pulse rate against the stock rate on the same move, e.g. +800 pulses: the stock firmware needs about 2 ms per pulse at level 1).
- Overshoot and final position with the new levels at both ends of the lens travel (a lens at infinity or at the near end), and that the clutch does not slip or click when a long move ends at an end stop.
- 100 repeats of one short move (+100 pulses and +400): focus OK rate and the number of correction drives, because the model's ping-pong at +100 is not understood and may be a model artefact.
- Temperature of the body motor and battery drain over a series of 30 AF.S.

**LCD during a half press** (an earlier open item). Not a `kp-disp.c` bug. The LCD interface goes to the forced colour (`LCD_OUT_FDOEN` = 1, `FODATA` black) and both OSD area enables (`OSD0_AREN`, `OSD1_AREN`) are cleared about 195 ms after the press (the DC's `UiService::DoSwitch` path, the same time as the DPU 0x7C00 exchange, which only sets or clears a CC port bit and does not touch the display). `emu/soc/frame.py` and `kp-disp.c` read these registers the same way, and the **Python emulator blanks the screen too** (FDOEN = 1 at +195 ms; checked with `frame.render`); it only looked as if it kept the picture because `--png` writes a new frame only when it has more than one colour, so the file keeps the last status screen. After the release the DC draws the status screen again. The firmware does it, so QEMU matches; `tests/test_qemu_af.py` (`lcd_half_press`) checks it: picture before, one colour during, the identical picture after.
