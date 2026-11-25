"""Level-2 emulator on QEMU: boot the firmware on the `kp` machine in C (docs/qemu-plan.md).

    kpemu.py qemu run [--ms N] [--until REGEX [--after MS]] [--single] [--root DIR] [--regs] [--lens L] [--dial D] [--sfd N]
                      [--screendump FILE.png] [--qemu-arg ARG ...]
    kpemu.py qemu view [--port N] [--dial POS] [--sfd N] [--lens L] ...     browser viewer (emu/targets/qemu_view.py)

Starts ext/qemu/build/qemu-system-arm (tools/qemu/build.sh) with main.bin as -kernel, the debug UART
on a pipe, QEMU's stderr (stub log lines) as `qemu: ` lines and QMP on a socket. Stops at the first UART line that matches REGEX or after N ms of host
time, freezes the machine with QMP, prints the log (host ms, line) and the stop reason, and quits it.
MTTCG (one host thread per core) is the default; --single runs `-accel tcg,thread=single`.
"""
import argparse
import bisect
import json
import os
import queue
import re
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from emu.core import ROOT, load_symbols

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))  # KP_QEMU: another build


class Qmp:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):  # the socket appears when QEMU has started
            try:
                self.sock.connect(str(path))
                break
            except OSError:
                time.sleep(0.05)
        else:
            raise SystemExit("QMP socket did not come up")
        self.file = self.sock.makefile("rw")
        self.file.readline()  # greeting
        self.call("qmp_capabilities")

    def call(self, command, **args):
        self.file.write(json.dumps({"execute": command, "arguments": args}) + "\n")
        self.file.flush()
        while True:
            reply = json.loads(self.file.readline())
            if "return" in reply or "error" in reply:
                return reply.get("return", reply.get("error"))

    def hmp(self, line):
        return self.call("human-monitor-command", **{"command-line": line})


def symbolize(text, names, addrs):
    """Add the nearest symbol after every R15= (pc) in a register dump."""
    def one(m):
        addr = int(m.group(1), 16)
        i = bisect.bisect_right(addrs, addr) - 1
        return m.group(0) if i < 0 or addr - addrs[i] >= 0x1000 else f"{m.group(0)} <{names[addrs[i]]}+0x{addr - addrs[i]:x}>"
    return re.sub(r"\bR15=([0-9a-f]{8})", one, text)


def run(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py qemu run", description="Boot the firmware on QEMU and run until a stop condition.")
    ap.add_argument("--ms", type=float, default=10_000, help="host time limit in ms (default 10000)")
    ap.add_argument("--until", help="stop at the first UART line that matches this regex")
    ap.add_argument("--after", type=float, default=0, metavar="MS", help="with --until: run MS more host ms after the match")
    ap.add_argument("--single", action="store_true", help="single-thread TCG (-accel tcg,thread=single) instead of MTTCG")
    ap.add_argument("--root", default=str(ROOT / "unpacked"), help="unpacked firmware: main.bin (default: unpacked)")
    ap.add_argument("--regs", action="store_true", help="print both cores' registers when the run ends")
    ap.add_argument("--lens", choices=["none", "ka", "kaf"], help="lens contacts (kp-keys property; default none)")
    ap.add_argument("--dial", help="mode dial: P, Av, M, ... (default P)")
    ap.add_argument("--sfd", type=int, help="smart function dial, 0..7 (default 7)")
    ap.add_argument("--screendump", metavar="FILE", help="when the run ends, save the LCD as a PNG")
    ap.add_argument("--qemu-arg", action="append", default=[], metavar="ARG", help="extra QEMU argument; repeatable")
    opts = ap.parse_args(argv)
    if not QEMU.exists():
        raise SystemExit(f"{QEMU} is missing: run tools/qemu/build.sh")
    pattern = re.compile(opts.until) if opts.until else None

    with tempfile.TemporaryDirectory() as tmp:
        sock = Path(tmp) / "qmp"
        cmd = [str(QEMU), "-M", "kp", "-kernel", str(Path(opts.root) / "main.bin"), "-display", "none", "-monitor", "none",
               "-serial", "stdio", "-S", "-qmp", f"unix:{sock},server=on,wait=off",
               "-accel", "tcg,thread=single" if opts.single else "tcg,thread=multi", *opts.qemu_arg]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(raw) for raw in proc.stdout] and lines.put(None), daemon=True).start()
        # QEMU's own messages and the stubs' log lines (kp_log) on stderr, apart so they never split a UART line
        threading.Thread(target=lambda: [lines.put(b"qemu: " + raw) for raw in proc.stderr], daemon=True).start()
        qmp = Qmp(sock)
        from emu.soc.devices.cc_keys import parse_dial  # -S: the keys device is set before the first instruction
        for prop, value in (("lens", opts.lens), ("dial", opts.dial and parse_dial(opts.dial)), ("sfd", opts.sfd)):
            if value is not None:
                reply = qmp.call("qom-set", path="/machine/kp-keys", property=prop, value=value)
                if reply != {}:
                    raise SystemExit(f"--{prop} {value}: {reply.get('desc', reply)}")
        qmp.call("cont")
        t0 = time.monotonic()
        log, reason, limit = [], f"time: {opts.ms:g} ms of host time passed", opts.ms / 1000
        while (left := limit - (time.monotonic() - t0)) > 0:
            try:
                raw = lines.get(timeout=left)
            except queue.Empty:
                break
            if raw is None:
                reason = f"exit: QEMU ended with code {proc.wait()}"
                break
            text = raw.decode("latin-1").rstrip()
            log.append(((time.monotonic() - t0) * 1000, text))
            if pattern and not text.startswith("qemu: ") and pattern.search(text):
                reason, pattern = f"log: {text}", None
                if not opts.after:
                    break
                limit = time.monotonic() - t0 + opts.after / 1000
        regs = ""
        if proc.poll() is None:
            qmp.call("stop")
            if opts.screendump:
                qmp.call("screendump", filename=str(Path(opts.screendump).resolve()), format="png")
            if opts.regs:
                regs = qmp.hmp("info registers -a")
            qmp.call("quit")
        proc.wait(timeout=10)
        while not lines.empty():  # what was still in the pipe
            raw = lines.get()
            if raw is not None:
                log.append(((time.monotonic() - t0) * 1000, raw.decode("latin-1").rstrip()))

    for ms, text in log:
        print(f"{ms:9.1f}  {text}")
    if regs:
        _, names = load_symbols()
        regs = "\n".join(l for l in regs.splitlines() if l.startswith(("CPU#", "R", "PSR")))  # drop the VFP registers
        print(symbolize(regs, names, sorted(names)))
    print(f"stop: {reason}")
    return 0


def main(argv):
    if argv[:1] == ["run"]:
        return run(argv[1:])
    if argv[:1] == ["view"]:
        from emu.targets import qemu_view
        return qemu_view.main(argv[1:])
    print(__doc__.strip())
    return 0 if argv[:1] in (["-h"], ["--help"]) else 2
