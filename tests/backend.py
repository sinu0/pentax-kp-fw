"""One handle on a booted camera for scenario tests, on either emulator (docs/qemu-plan.md, Q6).

    KP_BACKEND=python (default) or qemu

    with backend.session(lens="kaf", dial="M") as cam:
        cam.run(until=r"New Mode Id 1$")     # raises if the pattern does not come
        cam.run(ms=800)                       # let it settle
        cam.turn("fd", 3); cam.dial("P"); cam.sfd(2); cam.press("MENU")
        cam.frame()                           # (width, height, rgba bytes)
        cam.log                               # UART lines so far

Time: `ms` is guest time on python and host time on qemu (which runs at 1.01 host s per guest s). The QEMU session
is the same `-M kp` the viewer starts, driven by qom-set on /machine/kp-keys.
"""
import contextlib
import os
import queue
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.soc.devices.cc_keys import lens_arg, parse_dial  # noqa: E402
from emu.targets import qemu as q  # noqa: E402

BACKEND = os.environ.get("KP_BACKEND", "python")
KEYS = "/machine/kp-keys"


class Python:
    def __init__(self, lens, dial, sfd):
        from emu.soc.machine import Machine
        board = {k: v for k, v in (("lens", lens), ("dial", dial), ("sfd", sfd)) if v is not None}
        self.m = Machine(cores=2, board=board)

    @property
    def log(self):
        return self.m.log

    def run(self, ms=None, until=None):
        reason = self.m.run(ms=ms or 30_000, until=until)
        if until:
            assert reason.startswith("log:"), f"{until!r} did not come: {reason}"
        else:
            assert reason.startswith("time:"), reason

    def dial(self, pos):
        self.m.dev["cc_keys"].set_dial(pos)

    def sfd(self, pos):
        self.m.dev["cc_keys"].set_sfd(pos)

    def turn(self, name, steps):
        self.m.dev["cc_keys"].turn(name, steps)

    def press(self, name):
        from emu.soc import keys
        keys.press(self.m, name)

    def frame(self):
        from emu.soc import frame
        w, h, rgba, _ = frame.render(self.m.dev["disp"], self.m.read)
        return w, h, rgba


class Qemu:
    def __init__(self, tmp, lens, dial, sfd):
        if not q.QEMU.exists():
            raise SystemExit("skip: no QEMU build (tools/qemu/build.sh)")
        self.tmp = Path(tmp)
        cmd = [str(q.QEMU), "-M", "kp", "-kernel", str(ROOT / "unpacked/main.bin"), "-display", "none", "-monitor", "none",
               "-serial", "stdio", "-S", "-qmp", f"unix:{self.tmp / 'qmp'},server=on,wait=off", "-accel", "tcg,thread=multi"]
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.lines, self.log = queue.Queue(), []
        threading.Thread(target=lambda: [self.lines.put(raw.decode("latin-1").rstrip()) for raw in self.proc.stdout], daemon=True).start()
        self.qmp = q.Qmp(self.tmp / "qmp")
        for prop, value in (("lens", lens and lens_arg(lens)), ("dial", dial and parse_dial(dial)), ("sfd", sfd)):
            if value is not None:
                self.set(prop, value)
        self.qmp.call("cont")
        self.n = 0

    def set(self, prop, value):
        assert self.qmp.call("qom-set", path=KEYS, property=prop, value=value) == {}, f"{prop}={value}"

    def _drain(self):
        while not self.lines.empty():
            self.log.append(self.lines.get())

    def run(self, ms=None, until=None):
        end = time.monotonic() + (ms or 30_000) / 1000
        while time.monotonic() < end:
            time.sleep(0.02)
            self._drain()
            if until and any(re.search(until, line) for line in self.log):
                return
        assert not until, f"{until!r} did not come in {ms or 30_000} ms"

    def dial(self, pos):
        self.set("dial", parse_dial(pos))

    def sfd(self, pos):
        self.set("sfd", pos)

    def turn(self, name, steps):
        self.set("turn-" + name, steps)

    def press(self, name):
        bit = 1 << self.qmp.call("qom-get", path=KEYS, property="key-names").split(",").index(name)
        held = self.qmp.call("qom-get", path=KEYS, property="keys")  # the camera starts with `main` down
        self.set("keys", held | bit)
        time.sleep(0.1)
        self.set("keys", held)

    def frame(self):
        self.n += 1
        shot = self.tmp / f"frame{self.n}.png"
        assert self.qmp.call("screendump", filename=str(shot), format="png") == {}
        w, h, pixels, palette = png.read(shot)
        return w, h, b"".join(bytes(palette[i]) for i in pixels) if palette else pixels


@contextlib.contextmanager
def session(lens=None, dial=None, sfd=None):
    """A booted-from-reset camera on the chosen backend; lens none|ka|kaf, dial P|Av|M|..., sfd 0..7."""
    if BACKEND == "python":
        yield Python(lens, dial, sfd)
    elif BACKEND == "qemu":
        with tempfile.TemporaryDirectory() as tmp:
            cam = Qemu(tmp, lens, dial, sfd)
            try:
                yield cam
            finally:
                cam.proc.kill()
                cam.proc.wait()
    else:
        raise SystemExit(f"KP_BACKEND={BACKEND!r}: use python or qemu")


def sdwriter(tmp, name, files=None, bad="", blocks=256, settle_ms=0):
    """Run the SD Writer (boot pins 0) on a card holding `files` and a raw NAND model of `blocks` blocks, `bad` ("1,3") marked
    bad, to its first "complete!" or error, then `settle_ms` more. Returns (UART text, NAND file path)."""
    tmp = Path(tmp)
    nand = str(tmp / f"{name}.nand")
    card = None
    if files:
        card = tmp / name
        card.mkdir()
        for fname, blob in files.items():
            (card / fname).write_bytes(blob)
    if BACKEND == "python":
        from emu.soc.machine import Machine
        board = {"boot_pins": 0, "nand": nand, "nand_blocks": blocks, "nand_bad": bad}
        if card:
            board["sdcard"] = str(card)
        m = Machine(mips=10, board=board)
        m.bus.poll_limit = 0
        reason = m.run(ms=60000, until=0x40000B24)  # ShutDown
        assert reason.startswith("pc:"), reason
        m.run(ms=settle_ms)
        return bytes(m.dev["usio"].tx).decode("latin-1"), nand
    args = ["-global", "kp-gpio.boot-pins=0", "-global", f"kp-nandc.file={nand}", "-global", f"kp-nandc.blocks={blocks}"]
    if bad:
        args += ["-global", f"kp-nandc.bad={bad}"]
    out = _qemu_run(r"complete!|Error occur", args, sdcard=card, after=1000 + settle_ms)
    return out, nand


def boot_nand(nand, blocks, until, ms):
    """Boot the firmware from the NAND file as the boot ROM would; True when the UART line `until` comes within `ms` of guest
    (python) or host (qemu) time, False when the machine stops or runs out of time first."""
    if BACKEND == "python":
        from emu.soc.machine import Machine
        return Machine(cores=2, board={"nand": nand, "boot": "nand"}).run(ms=ms, until=until).startswith("log:")
    args = ["-machine", "kp,boot-nand=on", "-global", f"kp-nandc.file={nand}", "-global", f"kp-nandc.blocks={blocks}"]
    return "stop: log:" in _qemu_run(until, args, ms=ms, raw=True)


def _qemu_run(until, args, sdcard=None, after=0, ms=90_000, raw=False):
    """`kpemu.py qemu run` with extra QEMU arguments; the UART lines (stub lines dropped) or, with raw, the whole output."""
    cmd = [sys.executable, "-I", str(ROOT / "tools/kpemu.py"), "qemu", "run", "--ms", str(ms), "--until", until,
           "--after", str(after)]
    if sdcard:
        cmd += ["--sdcard", str(sdcard)]
    cmd += [f"--qemu-arg={a}" for a in args]
    out = subprocess.run(cmd, capture_output=True, text=True, timeout=ms / 1000 + 60).stdout
    return out if raw else "\n".join(line[11:] for line in out.splitlines() if line[11:18] != "qemu: ")
