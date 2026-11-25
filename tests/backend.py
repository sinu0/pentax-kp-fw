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
from emu.soc.devices.cc_keys import parse_dial  # noqa: E402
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
        for prop, value in (("lens", lens), ("dial", dial and parse_dial(dial)), ("sfd", sfd)):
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
