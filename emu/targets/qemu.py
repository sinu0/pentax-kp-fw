"""Level-2 emulator on QEMU: boot the firmware on the `kp` machine in C (docs/qemu-plan.md).

    kpemu.py qemu run [--ms N] [--until REGEX [--after MS]] [--single] [--root DIR] [--adjust DIR] [--regs] [--lens L] [--dial D] [--sfd N]
                      [--screendump FILE.png] [--qemu-arg ARG ...]
    kpemu.py qemu view [--port N] [--dial POS] [--sfd N] [--lens L] ...     browser viewer (emu/targets/qemu_view.py)

Starts ext/qemu/build/qemu-system-arm (tools/qemu/build.sh) with main.bin as -kernel, the debug UART
on a pipe, QEMU's stderr (stub log lines) as `qemu: ` lines and QMP on a socket. Stops at the first UART line that matches REGEX or after N ms of host
time, freezes the machine with QMP, prints the log (host ms, line) and the stop reason, and quits it.
MTTCG (one host thread per core) is the default; --single runs `-accel tcg,thread=single`.
"""
import argparse
import bisect
import contextlib
import json
import os
import queue
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from emu.adjust import firmware_root
from emu.core import ROOT, load_symbols
from emu.kp.keys import lens_arg, parse_dial

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))  # KP_QEMU: another build
AUDIODEV = os.environ.get("KP_AUDIODEV", "none")  # -audiodev driver for the play stub (kp-stub-audio.c): none = silent; pipewire, pa, alsa to hear it
AUDIO = ["-audiodev", f"{AUDIODEV},id=kp"]


def _die_with_parent():
    if sys.platform != "linux":  # prctl is Linux-only (macOS: no parent-death signal)
        return
    import ctypes
    ctypes.CDLL(None).prctl(1, 9)  # PR_SET_PDEATHSIG, SIGKILL: QEMU never outlives its launcher, even after kill -9


def spawn(cmd, **kw):
    """Popen for QEMU: the kernel kills it when the launching thread's process dies (a leaked QEMU spins at 100% CPU)."""
    return subprocess.Popen(cmd, preexec_fn=_die_with_parent, **kw)


def check_sock_path(path):
    """A unix socket path over ~107 bytes makes QEMU (or bind) fail with a message that hides the cause."""
    n = len(os.fsencode(str(path)))
    if n > 107:
        raise SystemExit(f"unix socket path is too long ({n} bytes, the limit is ~107): {path}\n"
                         "set KP_EMU_LINK_DIR / TMPDIR to a short directory")


class Qmp:
    def __init__(self, path, proc=None, lines=None):
        """`proc`: the QEMU process (stop waiting when it exits); `lines`: its output queue (shown in that error)."""
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):  # the socket appears when QEMU has started
            try:
                self.sock.connect(str(path))
                break
            except OSError:
                if proc and proc.poll() is not None:
                    time.sleep(0.2)  # the reader threads put QEMU's last lines in `lines`
                    out = []
                    while lines is not None and not lines.empty():
                        raw = lines.get()
                        out.append(raw.decode("latin-1").rstrip() if raw else "")
                    raise SystemExit(f"QEMU exited with code {proc.returncode} before its QMP socket came up:\n" + "\n".join(out))
                time.sleep(0.05)
        else:
            raise SystemExit("QMP socket did not come up")
        self.file = self.sock.makefile("rw")
        self.file.readline()  # greeting
        self.sock.settimeout(30)  # a dead or stuck QEMU must not hang the caller (a screendump on a loaded host takes seconds)
        self.call("qmp_capabilities")

    def call(self, command, **args):
        self.file.write(json.dumps({"execute": command, "arguments": args}) + "\n")
        self.file.flush()
        while True:
            line = self.file.readline()
            if not line:
                raise ConnectionError("QEMU closed QMP")
            reply = json.loads(line)
            if "return" in reply or "error" in reply:
                return reply.get("return", reply.get("error"))

    def hmp(self, line):
        return self.call("human-monitor-command", **{"command-line": line})


def display(window):
    """The -display argument: QEMU's own GTK window, or none."""
    return "gtk,zoom-to-fit=on" if window else "none"


def card_args(sdcard, tmp):
    """QEMU arguments for `--sdcard DIR|IMG`: the SD card on the SDHCI (a FAT32 image of the files in DIR, built by
    emu/kp/fatimage.py, or IMG itself, writable) and, for a DIR, the machine property that makes the firmware's file
    stub serve DIR as drive C: in place, so files the firmware writes
    land in DIR. shortcut: with an IMG the stub's C: is an empty temporary directory; read the image back with mtools."""
    if not sdcard:
        return []
    path = Path(sdcard).resolve()
    if path.is_dir():
        from emu.kp import fatimage
        image = Path(tmp) / "card.img"
        data = fatimage.build(path)
        image.write_bytes(data)
        # QEMU wants a power of two (the filesystem keeps its size); over 2 GiB (sparse) makes it an SDHC card (OCR CCS),
        # which the SD Writer's driver insists on, as in the Python model
        os.truncate(image, max(4 << 30, 1 << (len(data) - 1).bit_length()))
        machine = ["-machine", f"kp,sdcard={path}"]
    else:
        image, machine = path, []
    return [*machine, "-drive", f"if=none,id=sd0,format=raw,file={image}", "-device", "sd-card,drive=sd0"]


def symbolize(text, names, addrs):
    """Add the nearest symbol after every R15= (pc) in a register dump."""
    def one(m):
        addr = int(m.group(1), 16)
        i = bisect.bisect_right(addrs, addr) - 1
        return m.group(0) if i < 0 or addr - addrs[i] >= 0x1000 else f"{m.group(0)} <{names[addrs[i]]}+0x{addr - addrs[i]:x}>"
    return re.sub(r"\bR15=([0-9a-f]{8})", one, text)


CT = "\x1b[1;4m[CT]"
ESCAPES = re.compile(r"^(?:\x1b\[[0-9;]*m)+")


def join_ct(carry, line):
    """The CC prints its [CT] lines on the UART directly, so one can land inside a DC line: `...New Mode Id ` +
    `[CT] ... Error.` on one line and `74` on the next. Returns (the line to log, the part to put before the next
    line): the [CT] line alone, and the DC line whole once its rest comes."""
    if carry:
        line = carry + ESCAPES.sub("", line)
    at = line.find(CT, 1)
    if at > 0 and ESCAPES.sub("", line[:at]):
        return line[at:], line[:at]
    return line, ""


assert join_ct("", "\x1b[m[DP] 1 [GuiApp  ] New Mode Id " + CT + " 2 [CCMain  ] Error.") == \
    (CT + " 2 [CCMain  ] Error.", "\x1b[m[DP] 1 [GuiApp  ] New Mode Id ")
assert join_ct("\x1b[m[DP] 1 [GuiApp  ] New Mode Id ", "\x1b[1m74") == ("\x1b[m[DP] 1 [GuiApp  ] New Mode Id 74", "")
assert join_ct("", "\x1b[1m" + CT + " 2 [CCMain  ] Error.") == ("\x1b[1m" + CT + " 2 [CCMain  ] Error.", "")


class Session:
    """A running QEMU for the tests: `with Session(sdcard=..., photo=..., mode=...) as q`, then q.wait(regex, ms),
    q.press("swr"), q.hold("live"), q.run(ms), q.screendump(path), q.qom_set(path, prop, value). The UART and the
    stubs' stderr lines collect in q.log (host ms, text; stub lines start with `qemu: `). Time is host time
    (MTTCG: guest time too; mode "icount" runs `-icount shift=0,sleep=off` with one thread, slower than real time).
    Turbo: q.run(ms, turbo=True) and q.wait(..., turbo=True) run guest time `turbo` times faster than host time
    (qom-set /machine turbo; Session(turbo=K), default $KP_TURBO, else 1), so firmware timeouts pass K times sooner;
    the CPUs are not faster, so only waits where the firmware idles may ask for it (a boot at K >= 8 trips the CC's
    timeouts). With icount, K rounds down to a power of two (ns per instruction times K)."""

    def __init__(self, sdcard=None, photo=None, mode="mttcg", root=ROOT / "unpacked", lens="none", args=(), turbo=None, adjust=None):
        self.sdcard, self.photo, self.mode, self.lens, self.args = sdcard, photo, mode, lens, list(args)
        self.root = firmware_root(adjust or os.environ.get("KP_ADJUST"), root)  # a CAMERA=>SD backup for drive E: (emu/adjust.py); default $KP_ADJUST
        self.log, self.proc, self.qmp = [], None, None
        self.turbo = int(os.environ.get("KP_TURBO", 1)) if turbo is None else turbo
        self.scale = 1 if mode == "mttcg" else 6  # host ms per guest ms, about (icount: 4 to 5, and magick runs on top)

    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory()
        try:
            return self._start()
        except BaseException:
            self.__exit__()  # no paused QEMU or temp dir left behind
            raise

    def _start(self):
        sock = Path(self.tmp.name) / "qmp"
        check_sock_path(sock)
        accel = {"mttcg": ["-accel", "tcg,thread=multi"], "single": ["-accel", "tcg,thread=single"],
                 "icount": ["-accel", "tcg,thread=single", "-icount", "shift=0,sleep=off"]}[self.mode]
        machine = "kp" + (f",photo={self.photo}" if self.photo else "")
        cmd = [str(QEMU), "-M", machine, "-kernel", str(self.root / "main.bin"), "-display", "none", "-monitor", "none", *AUDIO,
               "-serial", "stdio", "-S", "-qmp", f"unix:{sock},server=on,wait=off", *accel, *card_args(self.sdcard, self.tmp.name), *self.args]
        # TMPDIR: kp-stub-files makes its kpemu-files-* dir there; a QEMU that is killed skips its own cleanup, this dir's goes
        self.proc = spawn(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={**os.environ, "TMPDIR": self.tmp.name})
        self.lines, self.seen, self.carry = queue.Queue(), 0, ""
        threading.Thread(target=lambda: [self.lines.put(raw) for raw in self.proc.stdout], daemon=True).start()
        threading.Thread(target=lambda: [self.lines.put(b"qemu: " + raw) for raw in self.proc.stderr], daemon=True).start()
        self.qmp = Qmp(sock, self.proc, self.lines)
        self.t0 = time.monotonic()
        self.names = self.qom_get("/machine/kp-keys", "key-names").split(",")
        self.keys = self.qom_get("/machine/kp-keys", "keys")
        self.qom_set("/machine/kp-keys", "lens", lens_arg(self.lens))
        self.qmp.call("cont")
        return self

    def __exit__(self, *exc):
        try:
            if self.proc and self.proc.poll() is None:
                try:
                    self.qmp.call("quit")
                    self.proc.wait(timeout=10)
                except Exception:  # quit hung, QMP gone (or not up yet) or wait timed out: killed below
                    pass
        finally:
            if self.proc and self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait()
            self.tmp.cleanup()

    def _drain(self, timeout):
        """Move one line from the pipe into the log; False when none came within `timeout` s."""
        try:
            raw = self.lines.get(timeout=max(timeout, 0))
        except queue.Empty:
            return False
        if raw is not None:
            now, text = (time.monotonic() - self.t0) * 1000, raw.decode("latin-1").rstrip()
            if not text.startswith("qemu: "):
                text, self.carry = join_ct(self.carry, text)
            if text:
                self.log.append((now, text))
        return True

    def guest_ms(self):
        return self.qom_get("/machine/kp-keys", "guest-ms")

    @contextlib.contextmanager
    def _turbo(self, on):
        """Guest time `self.turbo` times faster inside the block (`on`), then real time again."""
        if not on or self.turbo == 1 or self.proc.poll() is not None:
            yield
            return
        self.qom_set("/machine", "turbo", self.turbo)
        try:
            yield
        finally:
            if self.proc.poll() is None:
                self.qom_set("/machine", "turbo", 1)

    def run(self, ms, turbo=False):
        """Let `ms` of guest time pass, collecting the log. The guest clock stands still while a stub works on the host
        (magick), so scripts that must keep the guest's order of events (a key release 300 ms after the press) use this,
        not host time. turbo: see the class."""
        with self._turbo(turbo):
            end = self.guest_ms() + ms
            deadline = time.monotonic() + ms * self.scale / 1000 + 60   # the host limit counts only what the stubs add
            while self.guest_ms() < end and time.monotonic() < deadline:
                self._drain(0.01)

    def wait(self, pattern, ms=10_000, skip=0, turbo=False, stub=False):
        """Collect the log until a line (not a `qemu: ` one, unless `stub`) after the first `skip` lines matches the regex; the match,
        or None after `ms` of guest time (see run). Guest time, not host time: a busy host (tests side by side, magick
        in a stub) slows the guest down, and a host-time limit then gave up while the guest was still on its way."""
        with self._turbo(turbo):
            return self._wait(pattern, ms, skip, stub)

    def _wait(self, pattern, ms, skip, stub):
        regex, at = re.compile(pattern), skip
        end, deadline = self.guest_ms() + ms, time.monotonic() + ms * self.scale / 1000 + 60
        while True:
            while at < len(self.log):
                if (stub or not self.log[at][1].startswith("qemu: ")) and regex.search(self.log[at][1]):
                    return self.log[at][1]
                at += 1
            if self.proc.poll() is not None or self.guest_ms() >= end or time.monotonic() >= deadline:
                return None
            self._drain(0.01)

    def wait_jpeg(self, root, ms=10_000):
        """Let guest time pass (see run) until a .JPG under `root` ends with the EOI marker, i.e. a shot is written out
        (no log line marks it); False after `ms`."""
        end = self.guest_ms() + ms
        while self.guest_ms() < end:
            if any(p.read_bytes()[-2:] == b"\xff\xd9" for p in Path(root).rglob("*.JPG")):
                return True
            self.run(50)
        return False

    def text(self):
        """The log without the CC's idle chatter (Temperature) and the files stub's reads."""
        return "\n".join(line for _, line in self.log if not re.search(r"Temperature|files: open [A-E]:", line))

    def hold(self, name, down=True):
        bit = 1 << self.names.index(name)
        self.keys = self.keys | bit if down else self.keys & ~bit
        self.qom_set("/machine/kp-keys", "keys", self.keys)

    def press(self, name, ms=100):  # ms of guest time
        self.hold(name)
        self.run(ms)
        self.hold(name, False)

    def qom_get(self, path, prop):
        return self.qmp.call("qom-get", path=path, property=prop)

    def qom_set(self, path, prop, value):
        reply = self.qmp.call("qom-set", path=path, property=prop, value=value)
        assert reply == {}, f"qom-set {prop}={value}: {reply}"

    def screendump(self, path):
        """Save the LCD as a PNG; returns (width, height, RGB bytes, number of different colours)."""
        self.qmp.call("screendump", filename=str(Path(path).resolve()), format="png")
        from emu import png
        w, h, pixels, palette = png.read(path)
        if palette:
            pixels = b"".join(bytes(palette[i]) for i in pixels)
        step = len(pixels) // (w * h)
        return w, h, pixels, len({pixels[i:i + step] for i in range(0, len(pixels), step)})


def run(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py qemu run", description="Boot the firmware on QEMU and run until a stop condition.")
    ap.add_argument("--ms", type=float, default=10_000, help="host time limit in ms (default 10000)")
    ap.add_argument("--until", help="stop at the first UART line that matches this regex")
    ap.add_argument("--after", type=float, default=0, metavar="MS", help="with --until: run MS more host ms after the match")
    ap.add_argument("--single", action="store_true", help="single-thread TCG (-accel tcg,thread=single) instead of MTTCG")
    ap.add_argument("--root", default=str(ROOT / "unpacked"), help="unpacked firmware: main.bin (default: unpacked)")
    ap.add_argument("--adjust", metavar="DIR", help="factory calibration on E: from a Developers Menu 2 CAMERA=>SD backup (KBnnn.ADJ), e.g. camera-backup")
    ap.add_argument("--regs", action="store_true", help="print both cores' registers when the run ends")
    ap.add_argument("--lens", help="lens contacts: none, ka, kaf or file:PHOTO (ROM from its MakerNote tag 0x207; default none)")
    ap.add_argument("--dial", help="mode dial: P, Av, M, ... (default P)")
    ap.add_argument("--sfd", type=int, help="smart function dial, 0..7 (default 7)")
    ap.add_argument("--sdcard", metavar="DIR|IMG", help="SD card: a host directory (served as drive C: in place, and a FAT32 image of its root files on the SDHCI) or an image file")
    ap.add_argument("--photo", metavar="PICTURE", help="the picture a shot develops (any picture magick reads; default: logo:)")
    ap.add_argument("--screendump", metavar="FILE", help="when the run ends, save the LCD as a PNG")
    ap.add_argument("--window", action="store_true", help="show QEMU's own window (-display gtk,zoom-to-fit=on); keys map through kp-keys")
    ap.add_argument("--qemu-arg", action="append", default=[], metavar="ARG", help="extra QEMU argument; repeatable")
    opts = ap.parse_args(argv)
    if not QEMU.exists():
        raise SystemExit(f"{QEMU} is missing: run tools/qemu/build.sh")
    pattern = re.compile(opts.until) if opts.until else None

    for sig in (signal.SIGTERM, signal.SIGHUP):  # unwind like Ctrl-C: QEMU is killed and the temp dir removed
        signal.signal(sig, lambda *_: sys.exit(0))
    with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
        sock = Path(tmp) / "qmp"
        check_sock_path(sock)
        machine = "kp" + (f",photo={opts.photo}" if opts.photo else "")
        cmd = [str(QEMU), "-M", machine, "-kernel", str(firmware_root(opts.adjust, opts.root) / "main.bin"), "-display", display(opts.window), "-monitor", "none", *AUDIO,
               "-serial", "stdio", "-S", "-qmp", f"unix:{sock},server=on,wait=off",
               "-accel", "tcg,thread=single" if opts.single else "tcg,thread=multi", *card_args(opts.sdcard, tmp), *opts.qemu_arg]
        proc = spawn(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={**os.environ, "TMPDIR": tmp})
        stack.callback(lambda: proc.poll() is None and (proc.kill(), proc.wait()))  # also on an error or a signal
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(raw) for raw in proc.stdout] and lines.put(None), daemon=True).start()
        # QEMU's own messages and the stubs' log lines (kp_log) on stderr, apart so they never split a UART line
        threading.Thread(target=lambda: [lines.put(b"qemu: " + raw) for raw in proc.stderr], daemon=True).start()
        qmp = Qmp(sock, proc, lines)
        # -S: the keys device is set before the first instruction
        for prop, value in (("lens", opts.lens and lens_arg(opts.lens)), ("dial", opts.dial and parse_dial(opts.dial)), ("sfd", opts.sfd)):
            if value is not None:
                reply = qmp.call("qom-set", path="/machine/kp-keys", property=prop, value=value)
                if reply != {}:
                    raise SystemExit(f"--{prop} {value}: {reply.get('desc', reply)}")
        qmp.call("cont")
        t0 = time.monotonic()
        log, reason, limit, carry = [], f"time: {opts.ms:g} ms of host time passed", opts.ms / 1000, ""
        while (left := limit - (time.monotonic() - t0)) > 0:
            try:
                raw = lines.get(timeout=left)
            except queue.Empty:
                break
            if raw is None:
                reason = f"exit: QEMU ended with code {proc.wait()}"
                break
            text = raw.decode("latin-1").rstrip()
            log.append(((time.monotonic() - t0) * 1000, text))   # as it came; --until sees DC lines whole (join_ct)
            whole, carry = ("", carry) if text.startswith("qemu: ") else join_ct(carry, text)
            if pattern and whole and pattern.search(whole):
                reason, pattern = f"log: {whole}", None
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
