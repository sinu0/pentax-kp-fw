# Level-2 system emulator (fw 1.31)

> **Historical (retired 2026-11-30, decision #38).** The Python level-2 emulator (`emu/soc`, `kpemu.py soc run`/`soc view`)
> is gone; QEMU (`docs/qemu-plan.md`) does its job. The device and firmware notes below still hold: the QEMU devices are ports of these models. The `emu/soc/...` files named here and in `qemu/` comments
> are in git: `git show 43767fb:emu/soc/<path>`. What QEMU, Studio and the tests still use moved to `emu/kp/`
> (`keys.py`, `frame.py`, `viewer.py`, `fatimage.py`, `nand.py`).

Boots the camera firmware from its reset vector: MMU setup, scatterload, `main`, the REALOS kernel, the 1 ms tick, tasks and the idle loop all run as on the camera. Hardware is modelled by small device files; what is not worth modelling is faked at function level by stub files. Plan and platform facts: `docs/soc-plan.md`. Register notes: `docs/mmio.md`.

Current state (2 cores, all stubs): the camera boots to the normal status screen at about 0.65 s guest time (no lens and `lens=kaf`), the menu, keys, runtime mode/e-dials (`dial`, `sfd`, `fd`, `rd`, `sd`) and K-mount lens models (`--set lens=none|ka|kaf`) work, `soc view` shows the screen live in a browser with keyboard and dial controls, live view streams a host image (`--set liveview=PATH`), a full shutter press develops a host image (`--set photo=PATH`, default `logo:`) into an Exif JPEG on the emulated SD card with instant review, and pressing `disp` plays the captured JPEG back in mode 190. `docs/img/` has the frames.

| Guest time | Event (`--cores 2`) |
|---|---|
| 62 ms | `System is started`, `BasicFactory is started` |
| 79 ms | NAND drives B, E mounted (stubs) |
| 249 ms | NAND drive A mounted, `FileSystem is started` |
| 310 ms | `Service is initialized`, `RootFactory is started` |
| 384 ms | `StartupMode : Normal` |
| 390 ms | GUI mode 259 |
| 414 ms | mode 1 (StatusDisplayMode); first frame at 652 ms (`lens=kaf` the same; see "Boot IPCU timeline") |

The CC scans the keys from about 1500 ms, so use `wait 1500` before the first key.

Speed: about 2.0 s of host time per guest second (`soc run --cores 2 --ms 8000 --quiet`: 16.1 s wall) with 2 cores, under 1 s with 1 core. A 1-core run stops after `RootFactory is started`, because the DC waits for the CC.

## Run

```sh
.venv/bin/python -I tools/kpemu.py soc selftest
.venv/bin/python -I tools/kpemu.py soc run [options]
.venv/bin/python -I tools/kpemu.py soc view [--port 8765] [options]   # live screen + keyboard at http://127.0.0.1:8765/
```

| Option | Meaning |
|---|---|
| `--root DIR` | unpacked firmware: `DIR/main.bin` and `DIR/res/`. Default `unpacked` |
| `--fw FILE` | packed firmware file; unpacked with `tools/pfw.py` into a temporary directory first, so the emulator boots what the packer produced |
| `--cores N` | 1 = DC only (default), 2 = DC and CC. The GUI needs 2 |
| `--ms N` | guest time limit, default 10000 |
| `--until X` | stop at `idle`, at an address (`0x40313a3c`), or when a new log line matches the regex X |
| `--mips N` | million guest instructions per guest second, default 100 |
| `--board-ver N` | board version straps, default 4 (the value of a production camera is not known) |
| `--uart FILE\|-` | debug UART output (the firmware's own log) |
| `--sdcard DIR\|FILE` | host directory (or card image file) served as the SD card (C:); the SD Writer sees it as a read-only SDHC card (`docs/sdwriter.md`). No `--sdcard`: no card |
| `--nand FILE` | host file of the raw NAND model, 64 pages x (2048 + 64) bytes per block; `--set boot=nand` starts from it like a boot ROM would (`docs/sdwriter.md`) |
| `--flash FILE` | host file for the flash-memory records; keeps settings between runs |
| `--png PATH` | write each new display frame here; `--until frame` stops at the first one |
| `--keys SCRIPT` | camera buttons, e.g. `"wait 1500; menu; wait 300; down; ok"` (names: `emu/soc/keys.py`) |
| `--trace OUT.tsv` | record every known function entry per core (core, addr, name, decomp file, first_ms, hits); about 3.5x slower. `tools/trace_diff.py A B` lists what B runs that A does not |
| `--trace-window A:B` | also write `OUT.seq.txt`: entries between A and B ms, in order (first 20 per function) |
| `--set KEY=VALUE` | sets `machine.board[KEY]`: options of devices and stubs that have no flag of their own. `--set boot_pins=0` boots the SD Writer |
| `--patch ADDR:HEX` | poke bytes after loading, before the first instruction runs. Repeatable |
| `--stubs a,b` | install only these stub files; `none` for none. Default: every file in `emu/soc/stubs/` |
| `--break ADDR` | stop when a core reaches ADDR and print its registers. Repeatable |
| `--poll-limit N` | same-value reads that count as a stuck poll, default 100000; 0 never stops |
| `--mmio-report` | after the run, list every MMIO page touched |
| `--quiet` | do not print the firmware's log lines |

The run prints the firmware's log lines with their guest time, then `stop: <reason>` and one line per core. Exit code: 0, or 1 after a fault and when `--until` was given but not reached.

Stop reasons (the first word is the kind):

| Kind | Meaning |
|---|---|
| `time` | `--ms` of guest time passed |
| `idle` | `--until idle`: every core waits in `wfi` and no interrupt is pending |
| `log` | `--until REGEX`: a new log line matched |
| `pc` | `--until ADDR`: a core is about to execute that address |
| `break` | `--break ADDR` was reached; registers follow |
| `poll` | a core keeps reading the same value from one register, see below |
| `fault` | CPU exception or invalid memory access; registers follow |
| `halt` | every core waits in `wfi` and no event is scheduled, so nothing can happen any more |

Other `--set` keys: `dial=P|Sv|Tv|Av|TAv|M|B|AUTO|U1..U5|N` (mode dial at start; without a lens on A the firmware shows Av for P/Sv/Tv/TAv/AUTO; can also be turned at run time via `--keys` or `soc view`), `lens=none|ka|kaf` (K-mount contacts on port-chip port 25; `kaf` mounts the firmware's built-in f/1.4 test ROM from CC `0x400bb85c`), `photo=PATH` (host image for fake photo capture, default `logo:`), `liveview=SPEC` (live-view source: an image, a video file (looped), a camera `/dev/videoN`, or `list` to print the sources and exit; falls back to `photo` then `logo:`; see "Live-view source"), `media_dir=DIR` (image and video files offered by the viewer's source list and receiving its uploads), `wake=<bit>` (power monitor wake cause), `boot_pins=0` (SD Writer).

### The red `E000` status-bar warning

The red `E000` shown at the bottom-left of the status screen (in place of `JPEG 35`) is returned by `FUN_405f0994` (`0x405f0994`, string `"E000"` at `0x405f0a54`), enabled at boot by `DebugServiceFactory::vfunc_5` (`0x403ee2ac`, setting `*(debug + 0x5c) = 1`). It checks two factory-adjustment items:
1. `AdjustMemoryService` record `0x57` (`E:\Adjust.bin`, `ADJUST_GENERAL`) reports state 1 (`FUN_4073a838` calls the record's vfunc +0x14; `FUN_405ed140`); the blank template does not, the owner's backup (records start with `0xa55a5aa5`) does.
2. `WirelessLanAdjustInformation` (`0x41012d10`, from `E:\WLan.bin`, `WIRELESS_LAN`) has its calibration-valid word `*(+4) != 0` (`FUN_403681bc`).

In the firmware update package (`unpacked/res/E/`), both `Adjust.bin` and `WLan.bin` are blank `0xffffffff` templates, so both checks fail and the camera warns that factory adjustment data has not been written. Stubbing `0x405F0994` to return `0` clears `E000` and reveals the normal `JPEG [SD] 35` counter.

#### The camera's own calibration (`--adjust`)

Developers Menu 2 `DSP ADJ DAT CAMERA=>SD` (`docs/developers-mode.md`) writes the camera's adjustment data to `C:\KBnnn.ADJ`, and `SD=>CAMERA` (`FUN_405e9cdc`) puts it back: it reads the whole file and writes fixed slices of it to the `E:` files, from `Adjust.bin` at offset 0 (16 bytes) to `SwExPixl.bin` at `0xD49FD4`, so the file is `0x18BBADC` bytes. The table is `RESTORE` in `emu/adjust.py`. The restore also writes `B:\Mode.bin` (offset `0x70`) and flash record `0x70` (offset `0x1E000`); the emulator leaves both out. `CPU ADJ DAT SD=>CAMERA` (`FUN_405e77f8`) writes the 16 KB `KBnnnCPU.ADJ` to `E:\CpuAdj.bin` and `E:\TestAdj.bin`, the same bytes as `KBnnn.ADJ` at `0x18000`. The Wi-Fi restore (`FUN_405e74e0`) copies `KBnnnWiF.DAT` to `E:\WifiInfo.bin`. `KBnnnNF.ADJ` has no restore in Menu 2 and is not used.

`kpemu.py qemu run --adjust DIR`, `soc run --adjust DIR`, `Session(adjust=DIR)` (or `KP_ADJUST=DIR`) boot with the E: files built from the backup in `DIR` the same way. `qemu view` (so `./kp view`, `./kp emu-link` and `./kp studio --emu`) does this by default when `camera-backup/` holds a `KBnnn.ADJ`; `--adjust none` gives the blank templates. The built files are cached in `ext/adjust/` and never go into the repository: they hold the camera's serial number and Wi-Fi name. Tests use the blank templates unless `KP_ADJUST` is set.

With the owner's backup the red `E000` is gone and the status screen shows `JPEG [SD] 35`, in QEMU and in the Python emulator. The firmware now reads about 60 E: files at boot instead of about 40 (with the templates it skips the ones behind records it finds blank). Nothing else changed on the status screen; the capture and live-view tests pass with it too.

AE and AWB with and without `--adjust` (QEMU, 2026-11-30; a viewfinder shot in P with `lens=kaf`, then live view and a half press; only what differs is noted here, no values):
- Who reads the calibration for AE and AWB: the AWB-gain record (adjust id 9, RAM 0x41013950, "adjusted" when its first word is 0xa55a5aa5, `FUN_408f7a38`) through the getters `FUN_408f7aac`..`FUN_408f7ac4` (base gains R, Gr, Gb, B) in `BackEndProcessRecipe::SetupGain` (shot; it uses 0x2000 = 1.0 instead when `FUN_40728cc0(.., 0x46)` is set), `BackEndProcessRecipe::SetupImagePipe` and `LiveViewService::SetupImageSetupParameter` (live view); the CCD gain at standard ISO (adjust id 8, `FUN_408f7d5c`..) in `GetCisTotalGainX8192`, `GetCisMaxTotalGainX8192`, `SetupGain` and `LiveViewServiceAeAfAwb::SetupAeConfig`. `FUN_409357d0` logs all of them (`[ID_ADJUST_*]`, log level 0); QEMU prints only its `GetSensorVersion` line, the same with and without the backup.
- Shot: exposure is the same (Tv, Av, ISO, LightValue in Exif), and so are the JPEG pixels (the picture comes from the photo source, the back-end gain stage is not modelled). The MakerNote differs in `WhitePoint` (the AWB coefficients the firmware computed: R and B change), the 16 `KelvinWB_*` entries (the Kelvin-to-gain table), the identity fields (model id, manufacture date, production code, serial numbers) and the CpuAdj-dependent `RollAngle`, `PitchAngle` and `CompositionAdjust*`.
- Live view: the Tv/Av/ISO on the screen and the frame colours are the same (the frames come from the frame source); only the electronic-level marks move (the CpuAdj accelerometer record above). About 0.2 % of the pixels differ, all in the OSD.
- So in QEMU `--adjust` changes the numbers the AWB writes into the file, not the image or the exposure; an image-level AWB comparison needs the modelled raw/back-end path.

`B:\Mode.bin` and flash record 0x70 (the two parts of the restore that `--adjust` leaves out) are not needed by any test (checked 2026-11-30): `Mode.bin` is the `CAMERA_MODE` record (debug and service flags, `docs/developers-mode.md`), which `test_qemu_storage`, `test_qemu_service_modes` and `test_zeroflash` write themselves; booting with the owner's copy would turn on whatever service flags the camera has, so it stays out by default. Record 0x70 is `DefectPixelCorrectSoftware`'s `m_pcDefectPixelAdjustInfoSerial` (`DefectPixelCorrectSoftware::Initialize` 0x4092bdb0, check `FUN_4092bd24`), software defect-pixel correction of raw data, which QEMU never runs on sensor data; its `ADJUSTED SW SERIAL DEFECT PIXEL DATA` line comes from this record, and with `--adjust` the firmware already logs it (without: `NOT ADJUSTED`), because in the owner's backup the record-0x70 slice (0x1E000) is byte for byte the `SwSerial.bin` slice (0x1C000) that `--adjust` restores (the backup's record 0x70 is a copy of the SwSerial data, not new data). No test greps for it.

## QEMU

The level-2 emulator is moving to QEMU (see `docs/qemu-plan.md`). Build it with `tools/qemu/build.sh`: it clones the latest stable tag into `ext/qemu`, copies `qemu/` into it, applies `qemu/patches/*.patch` and builds `ext/qemu/build/qemu-system-arm` (about 1 minute from clean, seconds when re-run). Check with `python3 tests/test_qemu_build.py`; `qemu-system-arm -M kp` is the board.

## Layout

| File | Content |
|---|---|
| `emu/targets/soc.py` | the CLI and the selftest |
| `emu/soc/machine.py` | `Machine`: RAM, clock, events, core scheduling, stop conditions, log tap, `state_hash` |
| `emu/soc/cpu.py` | `Cpu`: one Unicorn instance, exception entry, `wfi`/`wfe`, stubs and taps, fault report, every Unicorn workaround |
| `emu/soc/device.py` | `Device`, `reg`, device loading, the MMIO bus with its statistics and poll detector |
| `emu/soc/devices/*.py` | one file per device; `sdhci.py` (SD host and card), `nandc.py` (raw NAND and controller) serve the SD Writer |
| `emu/soc/romboot.py`, `emu/soc/fatimage.py` | boot-from-NAND model of the unseen boot ROM; FAT32 card image from a directory |
| `emu/soc/stubs/*.py` | one file per stub |

From Python:

```python
from emu.soc.machine import Machine

m = Machine(root="unpacked", cores=1, mips=100, board={"board_ver": 4}, stubs=None)
reason = m.run(ms=1000, until="BasicFactory is started")   # ms and until are both optional
m.log                      # list of log lines so far
m.now_ms                   # guest time
m.cpus[0].reg("pc")        # reg(name) reads, reg(name, value) writes
m.read(addr, n); m.write(addr, data); m.r32(addr); m.cstr(addr)   # RAM only
m.at(5, fn)                # call fn() 5 guest ms from now
m.irq(40); m.irq(40, 0)    # raise and lower GIC line 40
m.dev["gic_dist"]          # devices by name
m.sym(addr)                # "name+0x12 (0x40123456)"
m.add_log("text")          # your own line in the log; --until can match it
m.stop("kind: why")        # end the current run from a device, stub or tap
m.state_hash()             # SHA-1 of clock, registers and RAM
m.bus.report()             # the --mmio-report text
```

`run` can be called again to continue. The stop reason is the return value; for a fault the register dump follows on further lines.

## Add a device

One file in `emu/soc/devices/`. Every `Device` subclass there that sets `base` is loaded for every run; there is no list to edit.

```python
# emu/soc/devices/rtc.py
from emu.soc.device import Device, ignore, reg


class Rtc(Device):
    """RTC block. STATUS bit 7 = ready."""
    name, base = "rtc", 0xD0003000

    def read_seconds(self, off):
        return int(self.machine.now_ms / 1000) & 0xFF

    def control(self, off, value):
        self.v[off] = value
        if value & 1:
            self.at(2, lambda: self.irq(77))   # interrupt 77 two guest ms later

    REGS = [*reg(0x00, "STATUS", reset=0x80, write=ignore),
            *reg(0x04, "SECONDS", read=read_seconds),
            *reg(0x08, "CONTROL", write=control),
            *reg(0x40, "ALARM", count=4)]      # ALARM0..ALARM3 at +0x40, +0x44, ... (step=4 by default)
```

- A row is `reg(offset, name, reset=0, read=None, write=None, count=1, step=4)`. Without handlers it is storage in `self.v[offset]`. Handlers are `read(dev, off) -> value` and `write(dev, off, value)`; `ignore` is a ready-made write handler that drops the value.
- A row answers accesses at exactly its address, whatever their size. A byte access at `+0x13` needs a row at `0x13`; it does not reach into a word row at `0x10`. Inside a handler `self.size` is the access size and `self.core` the index of the accessing core.
- A register nobody claims reads 0 and ignores writes. Two devices that claim one address are an error at start-up.
- Extra state goes in `__init__(self, machine)`; call `super().__init__(machine)` first. State that exists once per core is a list indexed by `self.core` (see `PrivateTimer` in `a9.py`).
- Time: `self.machine.now_ms`, and `self.at(ms, fn)` for later. Inside the callback `now_ms` is the time it was scheduled for, so a periodic device that calls `self.at(period, ...)` again does not drift.
- Interrupts: `self.irq(n)` raises GIC line n, `self.irq(n, 0)` lowers it. Raising latches one delivery; a line that is still high when the firmware ends the interrupt is delivered again (the firmware leaves all SPIs level-sensitive). So lower the line when the firmware acknowledges your device, or raise and lower at once for a single pulse. Ids below 32 are per core: `self.irq(29, core=k)`.
- Several instances of one block: one subclass per instance (`class Usio5(Usio): name, base = "usio5", 0x2C090050`), or one device whose rows use `count=` and `step=`.
- A file whose name starts with `_` is still imported; put shared helpers there.

The same row format is used by `emu/targets/bootprobe.py`, whose `Gpio`, `Mxic`, `SdHost`, `NandGlue` and `Nand` classes can be copied over with one change: `__init__` takes `machine`.

## Add a stub

One file in `emu/soc/stubs/` with `install(machine)`. All stub files are installed unless the run names a list (`--stubs nand,files`, `Machine(stubs=[...])`), in name order.

```python
# emu/soc/stubs/nand.py
"""CNandFlashDriver at its method boundary: every operation succeeds at once."""
READ_PAGE = 0x40123456                         # the addresses in this example are made up


def read_page(cpu):
    this, page, buf = cpu.arg(0), cpu.arg(1), cpu.arg(2)
    cpu.machine.write(buf, bytes(2048))
    cpu.machine.add_log(f"nand: read page {page}")
    return 0                                    # r0; return None to leave r0 alone


def install(machine):
    dc = machine.cpus[0]
    dc.stub(READ_PAGE, read_page)
    dc.stub(0x40123460, ret=1)                  # a function that just returns 1
    dc.tap(0x40123470, lambda cpu: machine.add_log(f"erase {cpu.arg(1)}"))   # observe; the function still runs
```

- `cpu.stub(addr, fn)` replaces the function at `addr`: `fn(cpu)` runs instead and execution returns to `lr`. `cpu.tap(addr, fn)` only watches. Both work for ARM and Thumb code; bit 0 of the address is ignored.
- `cpu.arg(i)` is valid at the function's entry (r0..r3, then stack words). Registers: `cpu.reg("r5")`, `cpu.reg("r0", value)`.
- DC code runs on `machine.cpus[0]`. CC code runs on `machine.cpus[1]`, which exists only with `--cores 2`.
- A stub cannot call firmware functions. It can schedule work with `machine.at`, raise interrupts with `machine.irq`, and end the run with `machine.stop`.
- Options for a stub come from `machine.board` (`--set sdcard=/path`), files from `machine.root`.
- A file whose name starts with `_` is not installed; use it for helpers shared by stubs.

## Read a poll report

```
stop: poll: cpu0 read 0x32800410 (unmodelled) = 0x0 100000 times in a row at DigitalFilterParameterMode::SetDigitalFilterParameter+0x908 (0x4062aaf8)
```

The core read one register 100000 times and always got the same value. Between those reads it did not write that register and never went idle, so it is waiting for a bit that will not change.

| Part | Meaning |
|---|---|
| `cpu0` | the core that reads |
| `0x32800410` | the register; `(unmodelled)` means no device claims it, otherwise `device.REGISTER` |
| `= 0x0` | the value it keeps getting |
| `at ... (0x4062aaf8)` | start of the basic block that reads. The symbol is the nearest one below the address and is often a neighbour (the symbol file is sparse); trust the address |

What to do: disassemble around the address to see which bits the loop tests, then give the register a model (a row with the value that ends the loop, or real behaviour) and record the finding in `docs/mmio.md`. Here the loop at 0x4062aaf8 leaves when bit 13 (done) or bit 3 (error) is set and acknowledges by writing the bits back.

`--mmio-report` shows the surroundings: per 4 KB page who models it, read and write counts, and the busiest registers with the last value read and written and the place of the first access.

```
0x32800000  r=100000 w=0  [unmodelled]
    0x32800410 -                            r=100000[0] w=0  first at ... (0x4062aaf8)
```

Limits of the detector:
- A poll that sleeps between reads (`dly_tsk`) is not reported: the core idles in between. The run then ends by `--ms`; look for a register with many reads in `--mmio-report`.
- A wait that reads no register (a loop on `get_tim`, a flag set by an interrupt that never comes) is not reported either. The run ends by `--ms`, and the pc of the last line shows where.
- A register that really is read 100000 times in one busy stretch with one value would be reported wrongly. Raise `--poll-limit`.

A fault report gives the pc, the address involved, all registers and the words on the stack that point into code (innermost first). For a data abort the address is worked out from the faulting instruction, which is printed too.

## Time and interrupts

- The clock counts guest instructions: `mips` million per guest second. Cores run in turns of 20000 instructions (a quantum). A quantum is cut at the next scheduled event, so `at` callbacks and the tick are exact.
- A core in `wfi` is skipped. When every core waits, the clock jumps to the next event.
- An interrupt is taken between slices when CPSR.I is clear. While it is masked the core runs in short slices (16 instructions; single instructions after a `wfi`) until I clears.
- Nothing reads the host clock. The same sequence of `run` calls gives the same `state_hash`. Stopping and continuing at other points shifts slice boundaries, so the hash then differs although the firmware behaves the same.
- Guest time stands still inside a slice. An interrupt raised by a register write, or a timer started by one, takes effect at the end of the current slice: up to 0.2 ms late at 100 MIPS.

## Known quirks

Unicorn 2.1.4 (all handled in `emu/soc/cpu.py`, each marked `quirk:`):

| Quirk | Handling |
|---|---|
| Guest exceptions are never taken | SVC is entered from the interrupt hook, IRQ between slices. Aborts and undefined instructions stop the run with a fault report; the firmware's abort handlers do not run |
| The A9 model resets non-secure (SCR = 1), so the guest cannot clear CPSR.F | SCR = 0 is written before boot |
| `timeout=` slices corrupt execution | only `count=` is used |
| `wfi` ends `emu_start` with pc past the instruction | detected by looking at the instruction before pc; ARM and 16-bit Thumb encodings |
| `wfe` raises "invalid instruction" with pc past the instruction | treated as a yield: the core gives up the rest of its quantum |
| MPIDR reads 0x80000000 and cannot be written | on CPU1 the register is fixed up after the three reads that matter: 0x40300028, 0x40300180 and the CC kernel's "CPU id" SVC at 0x010074bc |
| VBAR reads 0 through the non-secure id | the secure id is read first |
| The fault address of an MMU abort is neither in DFAR nor shown to a memory hook | computed from the faulting instruction with capstone |
| A hook that stops the run fires again on resume | the first instruction of the next run skips its taps |
| Writing RAM does not invalidate translated code | `Machine.write` over code that already ran has no effect; patch before the first `run` (`--patch` does) |

Emulator limits:
- Symbols always come from `unpacked/` (`cmd_dc.txt`, `cmd_cc.txt`, `symbols.txt`), also with `--root` and `--fw`.
- The log comes from taps on `Log`, `Log2` and `printf` on the DC (the asserts print through `Log`). It is formatted on the host, and the firmware's own level filter is not applied, so it shows more than the UART will. CC output is not tapped.
- The RAM alias at 0xc0000000 covers the first 256 MB. The page table also maps 0x30000000 and 0x34000000 (16 MB each) as memory; nothing backs them, and an access is a fault.
- A busy-wait on the private timer (`ptimer_wait`, 0x403152e0) spins until the end of its quantum (measured before the real-wait change below). The firmware has only five such waits; the LED blink on the SD Writer path (`--set boot_pins=0`) is the slow one, about 20 s of host time per guest second.
- The 32-bit Thumb `wfi` encoding is not recognised (the firmware does not use it); it would act as a no-op.
- With two cores the order inside a quantum is fixed: CPU0 first, then CPU1.

## Notes for the parallel packages

All packages:
- The API in `docs/soc-plan.md` section 5 is implemented as written, with these additions: `Machine(..., stubs=None)`, `Machine.stop`, `Machine.add_log`, `Machine.sym`, `Machine.dev`, `Machine.bus`, `Machine.board`, `Cpu.tap` / `untap`, `Cpu.reg(name, value)` to write, `Cpu.report`, `Cpu.idles`, `irq(..., core=)`, `Device.core`, `Device.size`, `Device.fallback`, `ignore`.
- `Machine.__init__` takes `mips=None` (None = the board default 100). `Device.__init__` takes `machine`.
- CLI flags live in `emu/targets/soc.py` (owner: C0, changes through the integrator). Until a flag exists, read your option from `machine.board` and pass it with `--set key=value`: `--set uart=-`, `--set sdcard=DIR`, `--set png=out.png`, `--set keys="wait 500; SW_menu 1"`.
- To make an event stoppable (`--until frame`), log it: `machine.add_log("frame 1")`. `--until` matches log lines.
- Run the selftest with your files in place before you hand back. It uses `stubs=[]`, so stubs do not change it, but devices do: if you model 0x32800410, the selftest's poll check must change with it (tell the integrator).
- `--poll-limit 0` plus `--ms` lets a run continue through a known poll.

Package A (boot peripherals, UART):
- The firmware reads USIO registers bytewise (0x2c090050..0x2c09005c for the debug UART): use byte rows.
- With `--cores 2` the first poll is on CPU1: 0x2c090013 (USIO channel 1 status) at 0x4003ac88, at 81.6 ms.

Package B (storage):
- When 0x32800410 reads 0x2000 (reset complete), the firmware logs `NAND Flash Mount Success! : B Drive` and `: E Drive`, then faults reading 0x30004c20 at 0x4062acd0: the unbacked 0x30000000 window above. A stub at the driver's method boundary avoids it; if the window is needed as memory, ask the integrator to map it in `machine.py`.

Package C (external chips): nothing beyond the general notes.

Package D (CC core):
- `--cores 2` works: CPU1 leaves the `wfe` loop when `main` writes the release flag, enters the CC image, starts its own tick (its watchdog and GIC state are per core) and idles 11 times before the USIO poll above. The data abort at 0x40029fe4 from the plan did not occur in this run.
- SPI targets as programmed by the firmware: ids 50, 61, 93, 95, 129, 130, 133, 154, 155, 188, 200, 208, 209 and 216 go to CPU1, the rest to CPU0. SGIs are implemented (ICDSGIR, source core in ICCIAR bits 10..12).
- The block at 0xFFF50000 is the IPCU (`cc_ipcu.py`): eight mailboxes; mailbox 2 doubles as the inter-core lock.
- The plan's MPIDR fix-up address 0x010074f4 is 0x010074c4 in this build (the read is at 0x010074bc). The image copy at 0x402011fc is never executed and is overwritten at run time, so it has no fix-up.

Package E (display): a device that stores a whole range is one row list: `reg(0, "R", count=0x2000)`.

Package F (input): a stub cannot call a firmware function. For the fallback "call 0x40a57538(id, value) from idle", ask the integrator for a call helper in `cpu.py`, or inject through the UART receive queue as planned.

## CC core (package D)

Decision: the real CC image runs on CPU1 (`--cores 2`) and answers the DC. The CC is not faked; a 1-core run still stops where it did (the DC idles after its first `SendCommand` at 203 ms, because nobody answers).

Files: `emu/soc/devices/cc_ipcu.py` (the inter-core mailboxes), `emu/soc/devices/cc_periph.py` (two blocks only the CC waits on: I2C master 0x2C013000 and the A9 global timer), `emu/soc/cc.py` and `emu/soc/stubs/corecomm.py` (tap of the CC's log: lines start with `cc_Log`).

### How the cores notify each other

The block at 0xFFF50000 is an IPCU: eight mailboxes at +0x100 + 0x80·n, each with source, destination, mask, acknowledge and data words. A send interrupts the receiving unit on GIC line 48 + unit; the receiver reads its mailbox from MBADR. The DC is unit 0 (line 48), the CC unit 2 (line 50). The register layout and the rules marked `(inferred)` are in the docstring of `cc_ipcu.py`. The boot below needs no SGI. A message is an id and argument words in the mailbox data; where the bulk data lives (shared memory) was not traced.

Mailboxes as used in a boot (word 0 of the data is the message id):

| Mailbox | Direction | Content |
|---|---|---|
| 0 | DC → CC | data notifications, ids 0x2000..0x2800 |
| 1 | CC → DC | data notifications, ids 0x0100..0x0E00 |
| 2 | both | no messages: its source register is the hardware lock (0x40342190) |
| 3 | CC unit 13 → DC unit 12 | no data words, acknowledge mode 2; purpose not determined |
| 4 / 7 | DC → CC command / CC → DC reply | `CoreCommunicationService::SendCommand`; the reply repeats the id (0x7C00, 0x7304, 0x7100, 0x7E00) |
| 5 / 6 | CC → DC command / DC → CC reply | ids 0xA001..0xA00F |

### What a 2-core boot reaches

The first measurement (before the SD card, settings and key fixes) reached `UiService::Start` only at 4107 ms and then mode 148, the first-boot language screen. Since then:
- the SD card mounts at about 380 ms (tap in `files.py` on `SdMemoryDriver`);
- a default USER_DATA flash record has the three "already set up" flags (`flash.py`), so mode 148 is gone;
- the CC key matrix reads released (`cc_keys.py`), so the half-press switch no longer blanks the LCD.

The status screen now draws at about 0.7 s (see the table at the top of this file).

### Limits and open points

- Speed (measured before the real-wait change; now about 2.0 s, see the top): about 3.5 s of host time per guest second, because the CC rarely idles (about 70 idles per second). It busy-waits on reload timers 1 and 4 (0x40100638, called from 0x400CE1E4) and in `CMainApplication::WaitFlashCom` (0x40021B54, 4.6 ms each).
- Not from the CC: 2.3 s of the boot is the DC's wait for the card mount (454.6 to 2747.4 ms), and the frame is blocked by the JPEG decoder.
- The CC's 947 ms answer to command 0x7100 cannot be re-measured: today's boots send no 0x7100. The slow 0x7C00/0x7E00 answers (about 100 ms each) were an emulator park artifact, fixed ("Boot IPCU timeline" below).
- The CC's second log function 0x4002A3F0 (same arguments as `cc_Log`) printed `Accelerometer Init Error.` about every 127 ms while the level sensor read 0; the accelerometer stub answers now (see "CC inputs left" below).
- Keys reach the CC through `cc_keys.py` / `kp-keys.c` (matrix, ports, 0xD0004008, pins, e-dials).

### CC inputs left (static analysis, 2026-11-28)

Ranked by value. Both emulators answer the same way, nothing is done in one and missing in the other.

| Input | CC reads | Python / QEMU today | Visible effect of today's answer |
|---|---|---|---|
| 1. Accelerometer (electronic level) | I2C slave 0x1C on the F_I2C master 0x2C013000, every main-loop tick | done: `level.py` / `kp-stub-level.c` answer above the bus (below) | none left: no `Accelerometer Init Error.`, block 10 written at 12.5 Hz, the live-view level gauge follows the `level` knob |
| 2. PPU comm (AF side) | `AfPPUDriver::ExecuteComm` 0x40075C78 over SPI1 | `kp-stub-ppu.c`: returns 1, rx all zero | none: no `Comm Rx Count Error`; the AF rows read from PPU 0x110000 / 0x128000 stay zero, and AF.S / AF-C get their pixel data one level up instead (`kp-stub-afsensor.c` writes the scene at `FUN_4007aab8` / `AfPredictor::MeasureDefocus`, `docs/af-loop-model.md` 3.2 and 7). Filling the rows would need the raw-to-wave mapping (fixed-pattern and level-gap correction with adjust data) and only adds the SPI read time (6.1 level B) |
| 3. 0xD0004008 switch levels | `FUN_4003fac4(this, ch)` (its read is at 0x4003FB38): ch 0..4 = bits 4..0, active low | `kp-keys.c` `switch_reg`: 0x0E (main on, sws released, bits 2, 3 high, bit 4 low) | none: the firmware names the bits SW0 (main), SW1 (sws), SW2, SW3, RTC; the CC never reads bits 2..4 (below) |

Not one of the three: `Temperature AD-Code 0` (CC, `FUN_400422f0`, an A/D read) and the DC's `sr gyro data request timeout` (`FUN_404e0704`: `SricInformationService::RequestInformation`, 200 ms wait). The gyro is behind the SR IC (`sric.py` answers every packet with command 0x00), not the CC accelerometer.

#### 0xD0004008 switch levels: the five bits (2026-11-30, static)

The DC drives the same power-monitor block (driver id 0x128) and its debug shell command `SYS_prcreg` (0x4047858c) prints every bit by name: ch 4 / bit 0 `SW0`, ch 3 / bit 1 `SW1`, ch 2 / bit 2 `SW2`, ch 1 / bit 3 `SW3`, ch 0 / bit 4 `RTC`, for `SwitchOnStatus` (+0x04 bits 12..8, the wake cause: `FUN_40478320`), `SwitchOffStatus` (+0x04 bits 4..0, `FUN_40478378`), `SwitchHighStatus` (+0x08, the levels: `FUN_4047846c` raw, `FUN_404784d8` inverted like the CC's `FUN_4003fac4`) and `PowerOnSwitchCount` (+0x1C..+0x0C, `FUN_404783d0`; in practice backup words: ch 4 holds 0x3215, ch 3 0x1235).
- SW0 = main switch, SW1 = half press (the levels the CC uses). SW2 is a second wake switch: `FUN_4054ea8c` (DC power-on cause) logs `power monitor : sw0` / `sw1` / `sw2` / `rtc` / `other` and treats sw2 exactly like sw1; `PowerManagementService::Initialize` sets `+0x18` for a wake by SW1, SW2 or RTC with backup word 0x1235. RTC = woken by the RTC alarm. SW3 is never read except by `SYS_prcreg`.
- The CC reads only ch 3 and 4: every caller of `FUN_4003fac4` / `FUN_4003fa58` passes a constant 3 or 4, no table holds their addresses, and 0x4003FB60 is the CC image's only 0xD0004000 literal. On the DC, bits 2..4 matter only as wake causes (+0x04), never as levels.
- Which physical input SW2 and SW3 are (a remote, the grip, a USB plug?) is not in the firmware: it needs the camera (`SYS_prcreg` after a wake by each candidate) or a schematic. QEMU needs nothing new: `switch_reg` keeps SW2 / SW3 inactive, and the `wake` property picks any cause bit.

#### Accelerometer: what the CC does

The chip is a Freescale/NXP MMA8452Q (WHO_AM_I register 0x0D = 0x2A, address 0x1C; 12-bit, left-justified, ±2 g by default = 1024 counts per g).
- `ElectronicLevelService` object = `*(MainApplication+0x154)`. `FUN_400b7560(this)` is called from the CC main loop (`FUN_400226dc`, `FUN_40023cd0`, `FUN_40023e50`, `FUN_40025fb4`, `FUN_40026414`).
- `FUN_400b73cc`: if `this+0x18 == 0` (not set up) it calls vfunc 3 = `ElectronicLevelService::Initialize` 0x400b66a4 and `FUN_400b72dc`, else (rate-limited by `ACC waiting....`) it reads 7 bytes from register 0x00 (`FUN_400b7150`) and 1 byte from 0x22 (PULSE_SRC). A sample counts only when STATUS & 0x0F != 0, the three LSB low nibbles are 0, and PULSE_SRC bit 7 is clear. X, Y, Z (`>> 4`) go to `this+0x68/0x6a/0x6c`.
- `Initialize`: reads 0x0D; anything but 0x2A logs `Accelerometer Init Error.` and leaves `+0x18 = 0`, so it retries every tick. With 0x2A it writes 0x0F = 0x10, 0x21 = 0x15, 0x23/0x24 = 0x20, 0x25 = 0x16, 0x26 = 0x80, 0x27 = 0xF0, 0x2D = 0x08, 0x2E = 0x00, 0x2B = 0x02, 0x2A = 0x2D (12.5 Hz, low noise, active); any failed write also gives the error.
- After a good sample: `FUN_400b7024` (offsets `this+0x62..0x66`, a rotation with 1/1024 factors at `+0x48..0x5c`), `FUN_400b6f88` (filter), `FUN_400b6d14` (angles), `FUN_400b6b94` (orientation `+0x2a`, 1..6), `FUN_400b6afc` (roll `+0x2b`, pitch `+0x2c`, clamped to ±127), then `FUN_400b6a2c` copies 0x12 bytes (orientation, roll, pitch, `+0x2d`, `+0x30`, `+0x34`, raw X/Y/Z big-endian) to CC shared data block 10 (`FUN_400e280c`, table `DAT_400e2b28`) and notifies the DC (`FUN_400af758(corecomm, 10, 0)`). `FUN_400b7d64` and `FUN_400b8018` hand the same angles to other callers.
- The DC side and the offsets / rotation at `+0x48..0x66`: "Accelerometer: DC path and calibration" below.

Bus (from `FUN_40035478` / `FUN_40035824`, for a later bus-level model): BCR +0x00, BSR +0x04, +0x08, +0x0C (0x3FFF), +0x10 (0x7F), +0x14, DAR +0x18, +0x1C (bit 5 enable). A read: DAR = 0x38, BCR |= 0x91 (start), DAR = register, clear INT, DAR = 0x39, BCR |= 0xA1 (repeated start), then one clear-INT per byte and DAR read; stop clears BCR bit 4, then the CC spins until BSR bit 7 is 0. The second channel at 0x2C013400 (driver ids 0x33/0x32) was not followed.

#### Accelerometer: model (done)

Faked above the bus, as `emu/soc/stubs/i2c.py` does for the DC's chips: `emu/soc/stubs/level.py` (CPU1 taps, `--cores 2`) and `qemu/hw/misc/kp-stub-level.c` patch `FUN_400b654c(this, reg, u8 *out)`, `FUN_400b7150(this, reg, u8 *buf, n)` and `FUN_400b6350(this, reg, value)` (their only callers are `ElectronicLevelService`) to return 1 over one register file: 0x0D = 0x2A, STATUS 0x00 = 0x0F, 0x01..0x06 = X, Y, Z as `counts << 4` big-endian, PULSE_SRC 0x22 = 0, written registers read back, reads auto-increment. The bus model (`CcI2c` / `kp-i2c.c`) is untouched.
- Knob: Python `--set level=X,Y,Z`, QOM `/machine level` (string `"X,Y,Z"`), milli-g in the sensor's axes, read at every sample. Default `-707,-707,0`: orientation 1, roll 0, pitch 0.
- The sensor sits at 45 degrees: the rotation at `+0x48..0x5c` is (1024, 0, 1024, 0, 724, 724), the firmware default for a blank `E:\CpuAdj.bin` (below), so raw (1000, 0, 0) is post-rotation (724, 724, 0). Camera roll θ (Z = 0) is raw X = 707·(sin θ − cos θ), Y = −707·(sin θ + cos θ); +Z tilts pitch.
- Orientation (+0x2a): 1 = gravity −Y after the rotation, 2 = +Y, 3 = −X, 4 = +X, 5 / 6 = ±Z. 1 is landscape: `ElectronicLevelHorizonIndicatorParts::CorrectData` passes orientation 1 (and 5, 6) through unchanged, and `ImageHistoryWriter::SetOrientationInfo` maps the AH values 2 / 3 / 4 to EXIF 3 / 6 / 8. Roll and pitch are in half degrees (3 degrees = 6), clamped to ±127.
- Block 10 lives at 0x413009C0 (`DAT_400e2b28` entry 10, 0x20 bytes). The live-view gauge (top right, mode 3) is green and centred at the default, yellow 3 degrees right at roll 6, red beyond.
- Tests: `tests/test_soc_level.py` (block 10, roll ±20 and pitch −20 for 10 degree tilts), `tests/test_qemu_level.py` (block 10, the gauge on a screendump moves and comes back, still frame source), `tests/test_qemu_boot.py` asserts no `Accelerometer` line in either emulator.

#### Accelerometer: DC path and calibration (2026-11-30)

Static, and the DC reader confirmed in QEMU (gdb read watchpoint on block 10, breakpoints on the functions below, `lens=none`, live view, a 3 degree tilt):
- Block 10 layout (`FUN_400b6a2c`): byte 0 orientation (the DC also reads its bit 3 as a flag), 1 roll, 2 pitch, 3 `+0x2d`, 4..5 `+0x30`, 6..7 `+0x34`, 8..13 X, Y, Z big-endian **after** offset, rotation and filter (`+0x68..0x6c`, not the raw counts), 14..17 not written by this function.
- DC: the CC's data notification (`FUN_400af758(corecomm, 10, 0)`) is dispatched by `FUN_404eeaa4` (CoreCom data events, up to 9 queued ids at `this+0xcc`, one case per block id; block addresses from the DC table 0x40d9d9b8, the same blocks as the CC's `DAT_400e2b28`). Case 10 calls `FUN_408d83d0(AutoHorizontalInformationService, 0x413009C0)`: it copies **14 bytes** (0..13) into the next of its two buffers and notifies (event 0xa0800 reaches `FUN_404e7e20`, which sets a display refresh bit). Bytes 14..17 of the same store come from elsewhere: 14 from `SricInformationService` byte 9 (event 0xa2006), 15..17 from `CompositionAdjustSettingInformationService` (`AutoHorizontalInformationService::OnNotifyCommand`). That block 10 is the only DC reader besides the Developers screen `ElectricLevelCheck` (0x408d32ec, `ACC`, `V_ROLL`, `PTCH`) and the shell command `SW_levelinfo` (both read 0x12 bytes with `FUN_40466b54(dc, 10, 0, buf, 0x12)`).
- `AutoHorizontalInformationService::GetInformation(id)` (field table 0x40aa5298): 1 = byte 0 & 7 (orientation), 2 = byte 0 bit 3, 3 = roll, 4 = pitch, 5 = byte 3, 6..10 = big-endian shorts at 4..12, 11..13 = byte 14 bits 5..7, 14..16 = bytes 15..17.
- Live-view gauge (`ElectronicLevelHorizonIndicatorParts`, vtable slot 0x40e2d7f0): `FUN_408fdb1c` / `FUN_408fda6c` / `FUN_408fdb5c` -> `FUN_408fd9a8` re-reads orientation, roll and pitch (`FUN_4071785c`: ids 1, 3, 4 and the valid flag 2) and redraws when one changed; `FUN_408c3980` draws: vfunc +0x80 = `CorrectData(roll, pitch, orientation)` (orientation 2 negates roll, 3 uses pitch, 4 negated pitch, mirrored again when `FUN_4070e300` = 2), `FUN_408fdba0` hides the needle for orientation 5 / 6 and for a value of 80..100 or -100..-80 (40..50 degrees, between landscape and portrait), and `FUN_408fdc10` picks the colour id: 0x19 within +-tol (tol 0, 2 or 3 half degrees by `FUN_407179d0` / `FUN_4071b320`), 0x17 up to +-18 (9 degrees), 0x15 beyond. The vertical (pitch) bar is `ElectronicLevelVerticalIndicatorParts` (`FUN_408c2de8`, `CorrectData` 0x408c31e0).
- Calibration source: `FUN_400b72dc` (once, at set-up) takes `AdjustMemoryService` slot 1 (`FUN_40044e48(adj, 1)`, object of `FUN_400433ec`), the 0x30-byte record at **0x41360040** = `E:\CpuAdj.bin` offset 0x40 (`FUN_4031ae3c` loads CpuAdj.bin record 1 there; it is `KBnnnCPU.ADJ` / `KBnnn.ADJ` 0x18040). Valid when its first word is 0xa55a5aa5 (vfunc +0xc 0x40043414): then offsets X, Y, Z = shorts at +6, +8, +0xa and the three rotations (cos, sin) x 1024 = shorts at +0x24..+0x2e. Otherwise the defaults: offsets 0, rotations (1024, 0), (1024, 0), (724, 724). So the 45 degrees is the board mounting, hard-coded as the default and trimmed per camera at the factory: the firmware package's `CpuAdj.bin` is a 4-byte blank (the tests run on the defaults), while the owner's backup holds a valid record whose first two rotations are within half a degree of identity, the third within one degree of 45, plus offsets of a few tens of counts. With `--adjust` (the owner's backup) the knob's milli-g map to slightly different angles than the formula above.

## KAF lens ROM (CC lens object, static analysis)

The CC keeps the lens ROM at `this+0xe4` of its lens object. `FUN_400bae7c` (lens attach) reads it in three steps, all through `FUN_400ba864(this, first, count)` / `FUN_400ba9ec` (one serial byte each, `FUN_400ba7e0`):
1. `FUN_400bab20` (`KAF_ROM_READ`, stubbed): bytes 0x00..0x12. Byte 0 `& 7 == 0` gives lens state 8 (KAF).
2. If state 8 and byte 0x07 bit 5: `FUN_400ba930` reads 0x13..0x1f. Byte 0x14 bit 5 clear: state 0x18, done.
3. Else `FUN_400ba904` reads 0x20..0x2d, except for byte 0x13 in {0xf4 0xf3 0xee 0xe7 0xe1 0xec 0xe9 0xe6 0xe5 0xdf 0x39} (older series-7 lenses: DA 21/70 Ltd, DA 18-250, DA 55-300, DA 18-55 II and others), which get lens command 0x22 instead. `FUN_400ba7c8` sets byte 0x25 = 0x88 for 0xd5/0xd0 (DA 40 XS, HD DA 40 Ltd). State 0x1018, or 0x3018 if byte 0x23 bit 6. With bit 0x1000, `FUN_400ba5cc` fills a second 0x40-byte block at `this+0x114` (the lens page, below).

`FUN_400bd850` and `FUN_400bb794` read 0x00..0x2d in one go (re-read paths). `FUN_400bac2c` clears 0x13..0x2c on detach.

Fields (getter `FUN_400bb7f8(this, n)`, callers are the CC `AfLens` getters at 0x40065884..0x40066ec0):

| Byte | Use |
|---|---|
| 0x13 | lens model id, the low byte of exiftool `LensType` (24-70 SDM = 62, 16-85 DC = 200); quirk lists in `FUN_40065890`, `FUN_40066d3c` (0xd7) |
| 0x14 | bit 0 (`FUN_40066978`), bit 2 (`FUN_40066e18`), bit 3 (`FUN_40066e30`, many phase-AF callers), bit 5 = 0x20..0x2d present |
| 0x15..0x18 | a second AF parameter set, same packing as KAF bytes 4..6 (exiftool LC3 K value, LC4, LC5); `AfLens` pass 2 in `FUN_400663fc` (`+0x34`/`+0x3a`, pass 1 on bytes 4..6 gives `+0x32`/`+0x38`); 0x18 bits 6..7 pick an offset, bits 0..3 `FUN_40066e60` |
| 0x1f, 0x21 | raw; 0x21 goes to the lens with command 0x8922 (`FUN_400689a0`) |
| 0x23 | bit 3: the lens has a page (lens command 0xc0, below); bit 4 `FUN_40066e90`; bit 6: state 0x3018, used by `FUN_40068ea8` (lens-drive busy) |
| 0x29 | bits 0..3 signed (sign bit 3), bits 4..7 |
| 0x2b | bit 7 enables `AfLens +0x36/+0x3c` (`FUN_40065a38`), bits 0..6 a value |
| 0x2c | bit 0 (`FUN_40066d18`) |

MakerNote tag 0x207 (128 bytes) is the lens object from `this+0xd4`: byte 1 low nibble is the series (`this+0xd5`, read by `FUN_40065890`), bytes 16..61 are ROM 0x00..0x2d, 64..127 the `this+0x114` block (confirmed in QEMU 2026-11-30: a QEMU shot with `lens=file:` of a KP photo carries the photo's bytes 16..61 and 64..127; the DC writer itself was not traced). Two KP photos in `ext/` confirm ROM byte 0 at tag byte 16 and the id at byte 35. ROM 0x13..0x2d there:
- HD D FA 24-70 SDM WR: `3e 21 73 e4 8f 20 97 65 00 00 00 00 00 ef e4 3e 78 04 3c 00 10 7f 0f 00 bf 01 40`
- HD DA 16-85 DC WR: `c8 21 65 42 8c 10 b7 99 00 00 00 10 00 bf b3 c8 f8 00 90 00 30 7f 02 00 00 01 00`

Both are state 0x3018. For other lenses only the id is known (exiftool): DA 18-55 WR 0xda (series 7), DA* 16-50 SDM 0xf2, HD DA 20-40 DC 0xd1.

Lens commands 0x82xx (CC `FUN_400be4b0`, 0x80-group handshake): after the ROM read `FUN_400bf0cc` sends 0x8205 (reply at +6 of the lens-status block `this+0x4144`); only if bit 0 is set does it send 0x8223 (byte-swapped to `+0x415e`), then 0x820b if `+0x415e` bit 0 (reply at block +0x1a), 0x8225, 0x8227, 0x8229, 0x7211..0x7215. Screw-drive lenses stop at 0x8205. The DC repeats the chain (0x406c9d28, 0x406c87f8, 0x406c9c20). CC readers of the 0x820b byte: bit 0 `FUN_400bf87c` (not for ids 0xd2 DA 18-270 SDM, 0x3e D FA 24-70 SDM, 0x3f D FA 15-30 SDM, so these Tamron-built SDM lenses answer 0x820b), bit 2 `FUN_400bf8dc` (the DC's scan-engine bit), bit 7 `FUN_40068c3c`; bits 0 and 2 go to status +0xdc bits 6 and 2 (`FUN_400bfbe4`, `FUN_400bfb58`). None of it is in ROM 0x00..0x2d or the tag 0x207 bytes, so the two ROMs above do not say which `Wobbling` engine their lenses take.

Served now (step 1 of the proposal): `photo_lens_rom` returns tag bytes 16..61 (46 bytes; now followed by the page, see "Lens page" below), `kaf:HEX` takes 19 or 46 bytes (the rest zero) or 110, and a second hook at `FUN_400ba864` (`KAF_ROM_BYTES` 0x400BA864 in `kp-stub-keys.c`, `cc.stub` in `cc_keys.py`) copies `rom[first..first+count)` to `this+0xe4+first` for a `kaf` lens. The built-in test ROM is padded with zeros (byte 7 bit 5 clear, steps 2 and 3 never run, `lens=kaf` is unchanged). The lens object is static at 0x41049B38 (ROM at 0x41049C1C).

Test `tests/test_qemu_lens_rom.py`: the HD DA 16-85 ROM (byte 7 bit 5 set) boots to mode 1, ROM 0x13 = 0xc8 and 0x14 = 0x21 in RAM; the default `kaf` keeps both 0. What the CC does with it: the attach reads steps 2 and 3 without a log line or a hang, boot is as before (mode 1 at the same time), and a half press (`sws`, 1.5 s) logs only `AF_SENSOR_READ_ERROR` (seen at 206 ms in the default boot too) and no lens-motor traffic. The state 0x3018 lens-motor path (command 0x8922) was not reached or fixed (see the next two sections).

### Lens page (`this+0x114`, tag 0x207 bytes 64..127)

Read from the code (fw 1.31) and seen in QEMU with gdb on the CC (2026-11-30):
- `FUN_400ba5cc` (after the attach `FUN_400bae7c` and the re-read `FUN_400bd850`, state bit 0x1000 only) clears 0x32 bytes, then takes a built-in 0x40-byte table for some older lens ids (`FUN_400c37ac` switches on ROM 0x13: 0x3a, 0xc9..0xec except 0xe4 and 0xe6, indexed by `~ROM[0x21] & 0xf`; any other id, the 24-70 and 16-85 among them, gets nothing). If ROM 0x23 bit 3, it then reads the page from the lens: `FUN_400bda14(serial, 0x2a, 0)` sends lens command 0xc0, sub-command 3 and a page address `((ROM[0x28] - ROM[0x21]) << 6) & 0xffff` (two bytes if ROM 0x20 bit 7, else its bit 8 goes into the sub-command byte) and reads 0x2a bytes (0x2a is the count, not a command; the older note "command 0x2a" was wrong). Bytes 0..0x0f are always kept, 0x10..0x23 only if byte 0x10 bit 7, 0x24..0x29 only if byte 0x24 bit 7. The attach also reads 0x40 bytes straight into the block when `this+0x156` = 1 (`FUN_400bda14(serial, 0x40, 1)`), before `FUN_400ba5cc` clears and re-fills it.
- The two KP photos match: 42 bytes (0x2a), both "more" bits set, then zeros.
- CC readers (getter `FUN_400bb804`): `FUN_400bfd34` sets lens `+0xdc` (tag byte 8) bit 0 from page byte 0x10 bit 7 and bit 1 from 0x24 bit 7; `FUN_400bfe68` sets `+0xd6` (tag byte 2) bit 5 from page byte 0x0f bit 1 and bit 6 from bit 0 (only if ROM 0x23 bit 3; for the table lenses the table's own bits). The photos agree (tag byte 2 has 0x60, byte 8 bits 0..1). What those status bits switch on, and what the other page bytes mean (the DC gets them in the 128-byte lens block), is not known.

Served now: `kaf:HEX` takes 110 bytes (ROM 0x00..0x2d + the 64-byte page, tag bytes 16..61 and 64..127; `photo_lens_rom` returns these), and a tap at 0x400BDAB4 (`KAF_PAGE_BYTE` in `kp-stub-keys.c`, inside `FUN_400bda14`'s read loop) replaces each received byte with `page[index]` for a `kaf` lens. A 19- or 46-byte `kaf:HEX` leaves the page zero, which is what the unmodelled serial gave before (the block stayed zero), so nothing changes for the old specs; the default `kaf` lens (state 8) never reads the page. `tests/test_qemu_lens_rom.py` checks the block and the `+0xd6`/`+0xdc` bits with a synthetic page; an icount shot with `lens=file:` of a KP 16-85 photo writes the photo's tag bytes 16..61 and 64..127 (bytes 1..3 and 8, the status bits from the lens handshake, still differ).

### Lens-motor path (command 0x8922) in QEMU

Checked with gdb on the CC (icount, the 16-85 ROM, boot and a 1.5 s half press, 2026-11-30): 0x8922 is never sent, and the reason is earlier than the lens-motor code:
- `FUN_400689a0` sends 0x8922 (ROM byte 0x21 at +4) only when byte 6 of the lens-status block (the 0x8205 reply) has bit 6; `FUN_40068ea8` (lens-drive busy) is 1 for lens state 8/9 or when port-chip register 3 bit 3 is set, ROM 0x23 bit 6 is set and that 0x8205 bit 6 is clear.
- The 0x82xx chain (`FUN_400bf0cc`) only runs while port-chip register 3 bit 3 (lens power, written by `FUN_400bbf6c` through `DpuDriver::SetRegBit(3, 8)`) is set. `FUN_400bbf6c` sets it and then polls port-chip register 1 bit 7 for 0 (`FUN_4002d47c`) up to 0x15a0 times; the QEMU port chip answers port 1 bit 7 = 1 (only usb, xvavset and green are modelled there), so every power-up times out and `FUN_400bbf2c` switches the lens power off again. In the run: lens power on / timeout / off about every 100 ms, `FUN_400bf0cc` called but returning at the power check, lens commands only 0x8261 (re-read) and once 0x8926, `FUN_40068ea8` 0 with the 0x8205 byte 0.
- Those 100 ms of polling, again and again, kept the DC from the port chip in real time (18 `DPU Com Timeout`/`ERROR` lines in the first 4 s, mode 1 at 3.4 s, the launcher did not open). Since 2026-12-23 a hook on `FUN_400bbf6c` (`LENS_POWER_ON` in `kp-stub-keys.c`) ends the try at once with the same result, power off: no errors, mode 1 at 1.4 s.
- So for any lens QEMU behaves as a lens whose power never comes up: no 0x8205/0x8223/0x820b, no 0x8922. Modelling it needs (a) port 1 bit 7 low while register 3 bit 3 is set (the register-1 meaning "lens power good" is inferred from this one wait loop) and (b) lens replies to 0x8205 and the 0x82xx chain, which are not in the ROM or the photo tags, so their values are unknown (not modelled: no invented replies). With (a) alone the 0x8205 reply would read 0 and `FUN_40068ea8` would report a state-0x3018 lens as busy for good.

## CC AF sensor (M100)

File: `emu/soc/stubs/afsensor.py` (taps on CPU1, pin levels in `gpio.levels`); test `tests/test_soc_afsensor.py`. The start-up now logs `M100 Connect OK` and `M100 Communication OK. 1ms Timer Start.` (no lens about 448 ms, KAF lens about 820 ms) and the integrate / read-out loop runs without errors.

What the CC waits for, and how each wait is met:

| Wait | Code | Signal | Model |
|---|---|---|---|
| PWM off before start-up | `AfSensor::WaitAfCpControl` 0x4009966c, up to 1000 ms | the DC's answer to command 0xa0/0x0f: CoreComInstructionService +0x31, cleared by the CC's IPCU interrupt; the loop reads elapsed time on TMR6 | none needed once two TMR reads never return the same count (`timer32.py`): the elapsed helper 0x40048e6c takes equal counts as a full wrap, so the wait timed out at once (`AF_PWM_OFF_ERROR`) |
| sensor present | pull-up check 0x4005e118 | SP, P17 bit 2, must read 0 with the pull-up on | SP held low |
| command link | `FUN_4009b2e8` | commands `FE 01/00` (TINT) and `FD 01/00` (SP) over USIO ch3, read back on TINT (P5 bit 4) and SP | the tap on `AfSensorSio` (and its TimeLimit / NoLatch variants) decodes register / value (bytes inverted) and sets the pin to bit 0 |
| integration end | `FUN_400a2ab4` starts, `FUN_400a301c` waits ~31 ms for `+0x81` to clear | ADEND (P0 bit 4) on INT1 = EXIU ch 28, GIC 216: `OnInterrupt` takes the rising edge (EXIU LEVEL/EDGE bit 28 set) and re-arms for the falling one, which ends the integration | ADEND rises 0.2 ms after the start; 0.8 ms after the rising edge was taken it falls (each edge one INT1 pulse). Two pulses in one slice would merge into one delivery, so the fall waits for the tap on `OnInterrupt` |
| A/D end | `AfSensorReadout::WaitAdEnd(ch)` 0x400a250c, 30 ms | ADEND: ch 1 high, ch 0 low | shortcut: ADEND set to the wanted level when the wait starts |

Faked or unknown: the pixel data (the DMA buffers stay zero), integration and conversion times, the other sensor registers (written, not modelled), what TINT and SP do on the real sensor besides the read-back.

Half press with `--set lens=kaf` (`--keys "wait 1200; +sws; wait 600; -sws"`): AF.S runs without errors. `AfControl::OutFocusProcessInPredictorNg` and `AfPulse::ConvertPulseIntoDefocus` run, then `AfMotor::AfBacklashDriveSequence` and `AfMotor::SetStartPwmDrive` (about 9000 calls in 600 ms): the body AF motor is driven and the CC waits for its encoder pulses (`AfMotor::OnInterrupt`), which nothing sends. Focus OK needs (inferred) sensor data with a phase difference that converges, and motor encoder pulses that move the lens.

Side effects of the strictly moving TMR (`timer32.py`): CC waits on elapsed time now last their real time. With no lens this moves the boot: the CC sends CC → DC command 0xA001 at 460 ms, while a DC task waits 200 ms on flag 0x4c (`twai_flg` at `CameraInstructionService::vfunc_4+0x6a0`); the DC answers at 661 ms, mode 1 comes at 822 ms instead of 486 ms and frame 1 at 1056 ms instead of 706 ms (all times in this paragraph measured before the real-wait change). Gone in today's boots (see "Boot IPCU timeline" below). With the KAF lens the boot was unchanged (frame 1 at 640 ms), and the CC answers a mode-dial turn in about 300 ms, as without a lens (it was about 350 ms with the AF errors). DC command 0x7100 is not sent in today's boots; 0x7304 is answered 390–430 ms after it is sent, with or without the AF model.

Real waits on reload timers (`timer32.py`, `Machine.park`): a core that reads a reload timer's UF bit `SPIN_LIMIT` (16) times without it being set is parked until the real underflow, and an interrupt wakes it early. Waits keep their real length (before, the timer was skipped ahead after 1000 reads and the wait was cut short). Runs are about 26% faster in host time; the boot takes longer in guest time (mode 1 at 1271 ms instead of 822 ms with no lens).

Boot IPCU timeline, re-measured 2026-11-28 (scratch taps on the IPCU SEND registers and on the functions below; `soc run --cores 2 --until frame`, deterministic):
- No lens: `StartupMode` 834 ms, mode 259 at 839, mode 1 at 863, frame 1 at 1268 ms. `lens=kaf`: mode 259 at 671, mode 1 at 695, frame 1 at 1018 ms. The table at the top had older numbers (1506 ms). After the park fix below: no lens and KAF both mode 1 at 414 ms, frame 1 at 652 ms, no `DPU Com Timeout`.
- The 200 ms wait on flag 0x4c is gone. Its site is `FUN_406cfab0` (the symbolizer named it `vfunc_4+0x6a0` after the nearest symbol): it sends DC → CC data 0x2600 on mailbox 0 and waits up to 200 ms (`EventFlag::WaitAnd_2(this+0x58, 1, 0, 200)`). All 11 waits of the no-lens boot end within 0.4 ms (12 with KAF, at most 5.3 ms). CC → DC 0xA001 now comes at 1148 ms, after mode 1, and is answered in 0.2 ms.
- No DC command 0x7100 and no 0x7304 in either boot: the DC → CC commands are 0x7C00 (DPU register access, 9 up to frame 1) and 0x7E00. The CC handles 0x71 in `FUN_400b1a68`, from the same dispatcher as below.
- What slows the no-lens boot now: 4 of the 9 0x7C00 commands (at 320, 437, 550, 841 ms; 3 with KAF) are answered only after about 101 ms, and 0x7E00 at 945 ms after 100.6 ms. The DC (`FUN_406d16c8`) waits 100 ms for the reply, logs `DPU Com Timeout` and sends again. The CC reads the command within 0.4 ms and its dispatcher `FUN_400b1ce4` (case 0x7c: `FUN_400b0ea8`, `DpuDriver::SetRegBit` / `ClearRegBit`) runs at once, but the reply goes through `FUN_400af758` -> `FUN_400af08c`: while the CC's previous send is not acknowledged (`this+0xb4`, here the mailbox 1 data notification sent 0.1 ms before) it starts a 100 ms one-shot and polls `+0xb4` and the timer (`FUN_4003e90c`). The DC acknowledges at 329.4 ms and the CC's IPCU interrupt (`FUN_400af680`, case 1) clears `+0xb4` at 329.6 ms, but the poll call stays parked until 421.4 ms: after an interrupt the next UF read parks again (`timer32.py`: `spins` stays at the limit), so the loop does not get back to its `+0xb4` check until a later wake (here the DC's resend). Fixed 2026-11-28: a status read before the park's planned end (the core was woken by an interrupt) restarts `spins`, so the loop polls normally and sees `+0xb4` clear; the 4 `DPU Com Timeout`s of the no-lens boot (3 with KAF) are gone, mode 1 moved from 863 to 414 ms (KAF 695 to 414), frame 1 from 1268 to 652 ms (KAF 1018 to 652). It was an emulator artifact: QEMU (real timers, no park) logs no `DPU Com Timeout` and reaches mode 1 at DC tick 327 (MTTCG, 2026-11-28). About 450 ms of the no-lens boot (and about 280 ms with KAF) was this wait.
- The real KP's boot timing is not in the docs, so frame 1 cannot be compared with the camera.

## Live-view source (`emu/soc/framesource.py`)

`--set liveview=SPEC` or the viewer's "Live view source" row (dropdown, Refresh, path field, file upload) picks the picture
live view shows; switching takes effect from the next frame. Sources: the test picture (`logo:`), cameras
(`/sys/class/video4linux/video*/name`, only nodes ffmpeg can open as video, so a camera's metadata node is dropped),
image and video files in `media_dir`, or any path typed in. `kpemu.py soc run --set liveview=list` prints them.

- `FrameSource(spec).frame(w, h)` returns the latest frame as planar YUV (Y, Cb, Cr) or `None`; it never blocks. Cameras and
  videos run one `ffmpeg` that scales to every size asked for (a new size restarts it: a camera opens only once); a thread
  per pipe keeps the newest frame. Videos loop in real time. A missing file raises `ValueError`; a busy camera or a dead
  ffmpeg shows in `.error` (log line, `/state`, red text in the page). Images go through `magick` once per size.
- `liveview.py` writes the latest frame into the ring buffers on every VSYNC (30 Hz guest) while the source is a camera or
  video, and once for an image. Which of the four ring buffers the firmware processes next is not known, so all four of
  Ch0 and Ch1 get the frame (about 4x 2.4 MB per frame for 2000x800).
- Shutter: with a camera or video source and no `--set photo=`, the photo is the source's latest live-view frame stretched
  to 6016x4000; `photo=` still wins, and an image source leaves the photo at `photo` (default `logo:`).
- Viewer: `GET /sources` (current spec, error, choices), `POST /source {"spec": ...}` (400 on a bad spec),
  `POST /upload?name=clip.mp4` (raw body saved in `media_dir`, a temporary directory if unset).
- With a 720p video, `soc view` ran live view at the full guest 30 Hz (the emulator is about 6x slower than real time there,
  so about 5 frames per wall second). Tests: `tests/test_framesource.py`, `tests/test_soc_liveview_video.py`.
