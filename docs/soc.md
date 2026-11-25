# Level-2 system emulator (fw 1.31)

Boots the camera firmware from its reset vector: MMU setup, scatterload, `main`, the REALOS kernel, the 1 ms tick, tasks and the idle loop all run as on the camera. Hardware is modelled by small device files; what is not worth modelling is faked at function level by stub files. Plan and platform facts: `docs/soc-plan.md`. Register notes: `docs/mmio.md`.

State after package C0 (the core): the DC image boots to the NAND driver and stops there with a poll report, because nothing answers for the NAND yet.

| Guest time | Event |
|---|---|
| 61.4 ms | kernel started, first tick |
| 62.4 ms | log `BoardVer : 04`, `System is started` |
| 64.2 ms | log `BasicFactory is started` |
| 73.6 ms | first idle (`wfi`) |
| 85.4 ms | stop: poll on 0x32800410 (NAND controller status) |

## Run

```sh
.venv/bin/python -I tools/kpemu.py soc selftest
.venv/bin/python -I tools/kpemu.py soc run [options]
```

| Option | Meaning |
|---|---|
| `--root DIR` | unpacked firmware: `DIR/main.bin` and `DIR/res/`. Default `unpacked` |
| `--fw FILE` | packed firmware file; unpacked with `tools/pfw.py` into a temporary directory first, so the emulator boots what the packer produced |
| `--cores N` | 1 = DC only (default), 2 = DC and CC |
| `--ms N` | guest time limit, default 10000 |
| `--until X` | stop at `idle`, at an address (`0x40313a3c`), or when a new log line matches the regex X |
| `--mips N` | million guest instructions per guest second, default 100 |
| `--board-ver N` | board version straps, default 4 (the value of a production camera is not known) |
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

Speed on the development machine, per 1000 ms of guest time at the default 100 MIPS: 0.55 s when the guest computes (about 180 million instructions per second), 0.07 s when it idles, about 7 s when it spins in a register poll (MMIO callbacks cost about 0.5 µs each).

## Layout

| File | Content |
|---|---|
| `emu/targets/soc.py` | the CLI and the selftest |
| `emu/soc/machine.py` | `Machine`: RAM, clock, events, core scheduling, stop conditions, log tap, `state_hash` |
| `emu/soc/cpu.py` | `Cpu`: one Unicorn instance, exception entry, `wfi`/`wfe`, stubs and taps, fault report, every Unicorn workaround |
| `emu/soc/device.py` | `Device`, `reg`, device loading, the MMIO bus with its statistics and poll detector |
| `emu/soc/devices/*.py` | one file per device |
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
- A busy-wait on the private timer (`ptimer_wait`, 0x403152e0) spins until the end of its quantum. The firmware has only five such waits; the LED blink on the SD Writer path (`--set boot_pins=0`) is the slow one, about 20 s of host time per guest second.
- The 32-bit Thumb `wfi` encoding is not recognised (the firmware does not use it); it would act as a no-op.
- With two cores the order inside a quantum is fixed: CPU0 first, then CPU1.

## Temporary constants

`emu/soc/devices/__init__.py` holds the class `Temp`, a fallback device with the eight register values the boot needs before package A's device files exist (GPIO boot pins and board straps, MXIC ready, NAND glue acknowledge, SD host present state and clock). A fallback row is used only while no real device claims its address, so each real device file replaces its rows without a conflict. Pages served by it show `[TEMP]` in `--mmio-report`. Package A deletes the class when its devices cover all eight.

## Notes for the parallel packages

All packages:
- The API in `docs/soc-plan.md` section 5 is implemented as written, with these additions: `Machine(..., stubs=None)`, `Machine.stop`, `Machine.add_log`, `Machine.sym`, `Machine.dev`, `Machine.bus`, `Machine.board`, `Cpu.tap` / `untap`, `Cpu.reg(name, value)` to write, `Cpu.report`, `Cpu.idles`, `irq(..., core=)`, `Device.core`, `Device.size`, `Device.fallback`, `ignore`.
- `Machine.__init__` takes `mips=None` (None = the board default 100). `Device.__init__` takes `machine`.
- CLI flags live in `emu/targets/soc.py` (owner: C0, changes through the integrator). Until a flag exists, read your option from `machine.board` and pass it with `--set key=value`: `--set uart=-`, `--set sdcard=DIR`, `--set png=out.png`, `--set keys="wait 500; SW_menu 1"`.
- To make an event stoppable (`--until frame`), log it: `machine.add_log("frame 1")`. `--until` matches log lines.
- Run the selftest with your files in place before you hand back. It uses `stubs=[]`, so stubs do not change it, but devices do: if you model 0x32800410, the selftest's poll check must change with it (tell the integrator).
- `--poll-limit 0` plus `--ms` lets a run continue through a known poll.

Package A (boot peripherals, UART):
- Remove `Temp` as described above. `bootprobe.py`'s `Gpio` reads unconnected inputs as 1; `Temp` returns 0 for every pin except the boot pins and straps. `machine.board["board_ver"]` and `["boot_pins"]` are the inputs the GPIO model must honour.
- The firmware reads USIO registers bytewise (0x2c090050..0x2c09005c for the debug UART): use byte rows.
- With `--cores 2` the first poll is on CPU1: 0x2c090013 (USIO channel 1 status) at 0x4003ac88, at 81.6 ms.

Package B (storage):
- When 0x32800410 reads 0x2000 (reset complete), the firmware logs `NAND Flash Mount Success! : B Drive` and `: E Drive`, then faults reading 0x30004c20 at 0x4062acd0: the unbacked 0x30000000 window above. A stub at the driver's method boundary avoids it; if the window is needed as memory, ask the integrator to map it in `machine.py`.

Package C (external chips): nothing beyond the general notes.

Package D (CC core):
- `--cores 2` works: CPU1 leaves the `wfe` loop when `main` writes the release flag, enters the CC image, starts its own tick (its watchdog and GIC state are per core) and idles 11 times before the USIO poll above. The data abort at 0x40029fe4 from the plan did not occur in this run.
- SPI targets as programmed by the firmware: ids 50, 61, 93, 95, 129, 130, 133, 154, 155, 188, 200, 208, 209 and 216 go to CPU1, the rest to CPU0. SGIs are implemented (ICDSGIR, source core in ICCIAR bits 10..12).
- The hardware lock (`hwsem.py`) lets a claim stick only while the lock is free; the status at +0x900 is plain storage.
- The plan's MPIDR fix-up address 0x010074f4 is 0x010074c4 in this build (the read is at 0x010074bc). The image copy at 0x402011fc is never executed and is overwritten at run time, so it has no fix-up.

Package E (display): a device that stores a whole range is one row list: `reg(0, "R", count=0x2000)`.

Package F (input): a stub cannot call a firmware function. For the fallback "call 0x40a57538(id, value) from idle", ask the integrator for a call helper in `cpu.py`, or inject through the UART receive queue as planned.
