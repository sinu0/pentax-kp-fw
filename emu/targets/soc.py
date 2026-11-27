"""Level-2 full-system emulator: boot the firmware from the reset vector (docs/soc.md).

    kpemu.py soc run [--root DIR | --fw FILE] [--adjust DIR] [--cores N] [--ms N] [--until X] [--mips N]
                     [--board-ver N] [--set KEY=VALUE] [--patch ADDR:HEX] [--stubs a,b]
                     [--break ADDR] [--poll-limit N] [--mmio-report] [--quiet]
                     [--trace OUT.tsv [--trace-window A:B]]   function entries (emu/soc/trace.py)
    kpemu.py soc view [--port N] [soc run options]     live viewer in a local web page (emu/soc/viewer.py)
    kpemu.py soc selftest
"""
import argparse
import contextlib
import io
import tempfile
import time
from pathlib import Path

from emu.adjust import firmware_root
from emu.core import ROOT
from emu.soc.machine import SYSTEM_TIME, Machine


def number(s):
    return int(s, 0)


def run(argv, view=False):
    ap = argparse.ArgumentParser(prog="kpemu.py soc run", description="Boot the firmware and run until a stop condition.")
    ap.add_argument("--root", default=str(ROOT / "unpacked"), help="unpacked firmware: main.bin and res/ (default: unpacked)")
    ap.add_argument("--fw", help="packed firmware file; unpacked to a temporary directory first")
    ap.add_argument("--adjust", metavar="DIR", help="factory calibration on E: from a Developers Menu 2 CAMERA=>SD backup (KBnnn.ADJ), e.g. camera-backup")
    ap.add_argument("--cores", type=int, default=1, help="1 = DC only, 2 = DC and CC")
    ap.add_argument("--ms", type=float, default=10_000, help="guest time limit in ms (default 10000)")
    ap.add_argument("--until", help='"idle", an address, or a regex matched against new log lines')
    ap.add_argument("--mips", type=int, help="million guest instructions per guest second (default 100)")
    ap.add_argument("--board-ver", type=number, help="board version straps, 0..15 (default 4)")
    ap.add_argument("--set", dest="settings", action="append", default=[], metavar="KEY=VALUE",
                    help="set machine.board[KEY]: options of devices and stubs that have no flag of their own; repeatable")
    for flag, what in (("uart", 'debug UART output: "-" for stdout or a file for raw bytes'),
                       ("sdcard", "host directory (FAT32 image of its root files for the SD Writer) or image file served as the SD card (drive C:)"),
                       ("flash", "host file backing the flash-memory records; keeps them between runs"),
                       ("nand", "host file of the raw NAND model (docs/sdwriter.md); --set boot=nand boots from it"),
                       ("png", "write each new display frame to this PNG; with no frame, the final screen is saved"),
                       ("keys", 'key script for the camera buttons (2 cores), e.g. "wait 1000; menu; wait 300; down; ok"')):
        ap.add_argument(f"--{flag}", help=f"{what}; same as --set {flag}=...")
    ap.add_argument("--patch", action="append", default=[], metavar="ADDR:HEX", help="poke bytes after loading; repeatable")
    ap.add_argument("--stubs", help='comma-separated stub files to install, or "none" (default: all in emu/soc/stubs/)')
    ap.add_argument("--break", dest="breaks", action="append", type=number, default=[], metavar="ADDR",
                    help="stop when a core reaches ADDR and print its registers; repeatable")
    ap.add_argument("--poll-limit", type=int, help="same-value reads of one register that count as a stuck poll; 0 = never stop")
    ap.add_argument("--mmio-report", action="store_true", help="print every MMIO page touched and its busiest registers")
    ap.add_argument("--quiet", action="store_true", help="do not print the firmware's log lines")
    ap.add_argument("--trace", metavar="OUT.tsv", help="write the known functions each core entered, first time and hits (emu/soc/trace.py)")
    ap.add_argument("--trace-window", metavar="A:B", help="with --trace: also write OUT.seq.txt, the entry order from A to B ms")
    if view:
        ap.prog, ap.description = "kpemu.py soc view", "Run the firmware continuously; show the LCD and take keys in a web page."
        ap.add_argument("--port", type=int, default=8765, help="port on 127.0.0.1 (default 8765)")
        ap.set_defaults(cores=2)
    opts = ap.parse_args(argv)

    with tempfile.TemporaryDirectory() as tmp:
        root = opts.root
        if opts.fw:
            from tools import pfw
            with contextlib.redirect_stdout(io.StringIO()):  # it lists every resource
                pfw.unpack(Path(opts.fw), Path(tmp))
            root = tmp
        root = firmware_root(opts.adjust, root)
        board = {} if opts.board_ver is None else {"board_ver": opts.board_ver}
        for setting in opts.settings:
            key, _, value = setting.partition("=")
            with contextlib.suppress(ValueError):  # a number when it parses as one, else the text
                value = int(value, 0)
            board[key] = value
        board.update({k: v for k in ("uart", "sdcard", "flash", "nand", "png", "keys") if (v := getattr(opts, k)) is not None})
        if view:
            board.setdefault("png", str(Path(tmp) / "frame.png"))  # the display writes each new frame there
        if board.get("liveview") == "list":
            from emu.soc import framesource
            for c in framesource.list_sources(board.get("media_dir")):
                print(f"{c['spec']}\t{c['kind']}\t{c['label']}")
            return 0
        stubs = None if opts.stubs is None else [s for s in opts.stubs.split(",") if s not in ("", "none")]
        m = Machine(root=root, cores=opts.cores, mips=opts.mips, board=board, stubs=stubs)
        for patch in opts.patch:
            addr, _, data = patch.partition(":")
            m.write(int(addr, 0), bytes.fromhex(data))
        for addr in opts.breaks:
            for cpu in m.cpus:
                cpu.tap(addr, lambda cpu: m.stop(cpu.report(f"break: cpu{cpu.index}")))
        if opts.poll_limit is not None:
            m.bus.poll_limit = opts.poll_limit
        m.echo = not opts.quiet
        tracer = None
        if opts.trace:
            from emu.soc.trace import Trace
            tracer = Trace(m, opts.trace_window and tuple(float(x) for x in opts.trace_window.split(":")))
        if view:
            from emu.soc.viewer import Viewer
            return Viewer(m, board["png"]).serve(opts.port)
        until = r"^frame \d+:" if opts.until == "frame" else opts.until  # disp.py logs "frame N: ..."
        if until and until != "idle":
            with contextlib.suppress(ValueError):
                until = int(until, 0)
        start = time.monotonic()
        reason = m.run(ms=opts.ms, until=until)
        wall = time.monotonic() - start
        if tracer:
            tracer.write(opts.trace)
        if opts.png and not any(line.startswith("frame ") for line in m.log):
            from emu.soc import frame
            frame.save(m, opts.png)
            print(f"no frame was logged (display stopped or blanked); saved the current screen to {opts.png}")
    print(f"stop: {reason}")
    print(f"guest time {m.now_ms:.1f} ms, system time {int.from_bytes(m.read(SYSTEM_TIME, 8), 'little')} ms, "
          f"wall {wall:.2f} s; stubs: {', '.join(m.stubs) or 'none'}")
    for cpu in m.cpus:
        print(f"cpu{cpu.index}: pc {m.sym(cpu.pc)}, {'idle in wfi' if cpu.halted else 'running'}, {cpu.idles} idles")
    if opts.mmio_report:
        print(m.bus.report())
    wanted = {None: "", "idle": "idle:"}.get(until, "pc:" if isinstance(until, int) else "log:")
    return 0 if reason.startswith(wanted) and not reason.startswith("fault") else 1  # with --until: 0 only when it was reached


# Selftest program, ARM, loaded at TEST_BASE: exception vectors, two handlers, then the test body.
# In: r0 = TEST_BASE, r3 = GIC distributor, r7 = GIC CPU interface. Out: r4 = SVCs handled,
# r5 = IRQs handled, r6 = last IRQ id, r9/r11 = 1 after the SVC / the IRQ returned, r10 = CPSR
# after `cpsie f`, r12 = what the stubbed function returned.
TEST_BASE, TEST_ENTRY, TEST_STUBBED, TEST_IRQ = 0x50000000, 0x38, 0x90, 40
TEST_CODE = [
    0xEAFFFFFE, 0xEAFFFFFE, 0xEA000004, 0xEAFFFFFE,  # 00 vectors: only svc (-> 20) and irq (-> 28) are used
    0xEAFFFFFE, 0xEAFFFFFE, 0xEA000002, 0xEAFFFFFE,
    0xE2844001, 0xE1B0F00E,                          # 20 svc: add r4, r4, #1; movs pc, lr
    0xE597600C, 0xE5876010, 0xE2855001, 0xE25EF004,  # 28 irq: r6 = ICCIAR; ICCEOIR = r6; add r5, r5, #1; subs pc, lr, #4
    0xEE0C0F10,                                      # 38 VBAR = r0
    0xE3A01001, 0xE5831000,                          # 3c ICDDCR = 1
    0xE3A02C01, 0xE5832104, 0xE5C31828,              # 44 ICDISER1 = 1 << 8 (id 40); ICDIPTR[40] = core 0
    0xE3A020F8, 0xE5872004, 0xE5871000,              # 50 ICCPMR = 0xf8; ICCICR = 1
    0xEF000042, 0xE3A09001,                          # 5c svc 0x42; mov r9, #1
    0xF1080040, 0xE10FA000, 0xF1080080,              # 64 cpsie f; mrs r10, cpsr; cpsie i
    0xE3550000, 0x0AFFFFFD, 0xE3A0B001,              # 70 wait: cmp r5, #0; beq wait; mov r11, #1
    0xE3A00005, 0xEB000002, 0xE1A0C000,              # 7c mov r0, #5; bl 90; mov r12, r0
    0xE320F003, 0xEAFFFFFD,                          # 88 idle: wfi; b idle
    0xEAFFFFFE,                                      # 90 stubbed function: never runs
]
CC_IMAGE = range(0x40020000, 0x40300000)


def selftest(_argv):
    failed = []

    def check(ok, what):
        print(("ok    " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failed.append(what)

    def system_time(m):
        return int.from_bytes(m.read(SYSTEM_TIME, 8), "little")

    # 1. CPU and interrupt plumbing on synthetic code (the firmware is loaded but does not run)
    m = Machine(stubs=[])
    cpu = m.cpus[0]
    m.write(TEST_BASE, b"".join(word.to_bytes(4, "little") for word in TEST_CODE))
    for name, value in (("r0", TEST_BASE), ("r3", m.dev["gic_dist"].base), ("r7", m.dev["gic_cpu"].base),
                        ("pc", TEST_BASE + TEST_ENTRY)):
        cpu.reg(name, value)
    cpu.stub(TEST_BASE + TEST_STUBBED, lambda cpu: 2 * cpu.arg(0) + 1)
    m.at(1, lambda: (m.irq(TEST_IRQ), m.irq(TEST_IRQ, 0)))  # a pulse
    reason = m.run(ms=10, until="idle")
    check(cpu.reg("r4") == 1 and cpu.reg("r9") == 1, "svc enters the guest's handler and returns")
    check((cpu.reg("r5"), cpu.reg("r6"), cpu.reg("r11")) == (1, TEST_IRQ, 1),
          "an IRQ raised by a clock event is taken and returned from")
    check(not cpu.reg("r10") & 0x40, "cpsie f clears CPSR.F")
    check(cpu.reg("r12") == 11, "a stub replaces a function and reads its argument")
    check(reason.startswith("idle") and 1.0 <= m.now_ms < 1.5, f"run stops at idle right after the 1 ms event ({reason})")

    # 2. the DC boot, twice
    hashes = []
    for attempt in ("first", "second"):
        m = Machine(stubs=[])
        reason = m.run(ms=2000, until="BasicFactory is started")
        if attempt == "first":
            check(reason.startswith("log:"), f"the DC boot logs `BasicFactory is started` (at {m.now_ms:.1f} ms; {len(m.log)} log lines)")
        reason = m.run(ms=2000)
        if attempt == "first":
            check(reason.startswith("poll:") and "0x32800410" in reason,
                  "with the NAND unmodelled the run stops with a poll report on 0x32800410")
            print("      " + reason)
        hashes.append(m.state_hash())
    check(hashes[0] == hashes[1], f"two runs give the same state_hash ({hashes[0][:12]})")

    # 3. the tick keeps time. Measured from the first log line (the kernel starts its tick after
    #    6 million boot instructions) and at 10 MIPS: the guest spins in the NAND poll, 7 s of host time at 100.
    m = Machine(stubs=[], mips=10)
    m.bus.poll_limit = 0
    m.run(ms=5000, until="BasicFactory is started")
    before = system_time(m)
    m.run(ms=1000)
    gained = system_time(m) - before
    check(990 <= gained <= 1001, f"1000 ms of guest time add {gained} ms of system time")
    check(m.cpus[0].idles > 0, f"the DC entered idle ({m.cpus[0].idles} times)")

    # 4. the second core
    m = Machine(stubs=[], cores=2)
    m.bus.poll_limit = 0
    m.run(ms=100)
    cc = m.cpus[1]
    check(cc.pc in CC_IMAGE and cc.idles > 0, f"with --cores 2, CPU1 runs the CC image and idles on its own tick ({cc.idles} idles)")

    print(f"{len(failed)} failed" if failed else "selftest passed")
    return 1 if failed else 0


def main(argv):
    commands = {"run": run, "view": lambda argv: run(argv, view=True), "selftest": selftest}
    if not argv or argv[0] not in commands:
        print(__doc__.strip())
        return 0 if argv[:1] in (["-h"], ["--help"]) else 2
    return commands[argv[0]](argv[1:])
