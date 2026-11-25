"""`kpemu.py qemu view`: the browser viewer (emu/soc/viewer.py, the same page and endpoints) on a running QEMU.

    kpemu.py qemu view [--port 8765] [--dial P|Av|..] [--sfd N] [--lens none|ka|kaf] [--single] [--root DIR]
                       [--machine NAME] [--qemu-arg ARG ...]

QEMU runs in real time (MTTCG) with the display off. The viewer talks to it through QMP only: frames are
`screendump`s of the LCD console (kp-disp), keys and dials are `qom-set`s on /machine/kp-keys (kp-keys.c), the
mode dial and smart function dial in `/state` are `qom-get`s, the log is the debug UART on a pipe. Guest time is
host time (real-time mode). The live-view source dropdown talks to /machine/kp-framesrc (kp-framesrc.c): `source`,
`error` and `sources` are qom-get/qom-set, uploads go to the device's media-dir (`--media-dir`, a temporary folder
by default). A machine without that device keeps the choice in the viewer only.
`--machine kp-devtest` runs the two devices alone, without firmware.
"""
import argparse
import heapq
import json
import queue
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from emu.soc.devices.cc_keys import DIAL_POSITIONS, LENS_MODES, parse_dial
from emu.soc.viewer import Viewer
from emu.targets import qemu as q

KEYS = "/machine/kp-keys"
FRAMESRC = "/machine/kp-framesrc"
POLL_S = 0.1   # frames and dial state per second: 10


class QemuViewer(Viewer):
    def __init__(self, qmp, proc, lines, png_path, media_dir):
        super().__init__(None, png_path, board={})
        self.qmp, self.proc, self.lines, self.media = qmp, proc, lines, Path(media_dir)
        self.qmp_lock = threading.Lock()   # the HTTP threads read the live-view source too
        self.has_source = "kp-framesrc" in [e["name"] for e in self._call("qom-list", path="/machine")]
        names = self._get("key-names").split(",")
        self.bits = {name: 1 << i for i, name in enumerate(names)}
        self.down = self._get("keys")
        self.timers, self.t0, self.log = [], time.monotonic(), []
        self.dial, self.sfd = self._get("dial"), self._get("sfd")
        self.dial_names = {code: name for name, code in DIAL_POSITIONS}

    def _call(self, command, **args):
        with self.qmp_lock:
            return self.qmp.call(command, **args)

    def _get(self, prop, path=KEYS):
        return self._call("qom-get", path=path, property=prop)

    def source_state(self):
        if not self.has_source:
            return super().source_state()
        return self._get("source", FRAMESRC), self._get("error", FRAMESRC) or None

    def select_source(self, spec):
        if not self.has_source:
            return super().select_source(spec)
        if not isinstance(spec, str):
            raise TypeError("spec must be a string")
        reply = self._call("qom-set", path=FRAMESRC, property="source", value=spec)
        if reply != {}:
            raise ValueError(reply.get("desc", reply))
        return spec

    def sources(self):
        if not self.has_source:
            return super().sources()
        spec, error = self.source_state()
        return {"current": spec, "error": error, "sources": json.loads(self._get("sources", FRAMESRC))}

    def media_folder(self):
        self.media.mkdir(parents=True, exist_ok=True)
        return self.media

    def _set(self, prop, value):
        reply = self._call("qom-set", path=KEYS, property=prop, value=value)
        if reply != {}:
            print(f"qom-set {prop}={value}: {reply}", flush=True)

    def _now(self):
        return (time.monotonic() - self.t0) * 1000

    def _later(self, ms, fn):
        heapq.heappush(self.timers, (self._now() + ms, id(fn), fn))

    def _hold(self, name, down):
        self.down = self.down | self.bits[name] if down else self.down & ~self.bits[name]
        self._set("keys", self.down)

    def _dial(self, code):
        self._set("dial", code)

    def _sfd(self, pos):
        self._set("sfd", pos)

    def _turn(self, name, steps):
        self._set("turn-" + name, steps)

    def _dial_name(self):
        return self.dial_names.get(self.dial, str(self.dial))

    def _sfd_pos(self):
        return self.sfd

    def _last_log(self):
        return self.log[-1] if self.log else ""

    def _run(self):
        next_frame = 0
        while not self.quit.is_set():
            self._apply_events()
            while self.timers and self.timers[0][0] <= self._now():
                heapq.heappop(self.timers)[2]()
            if time.monotonic() >= next_frame:
                next_frame = time.monotonic() + POLL_S
                if self.proc.poll() is not None:
                    self.stop_reason = f"exit: QEMU ended with code {self.proc.returncode}"
                    print(f"stop: {self.stop_reason}", flush=True)
                    return
                shot = self._call("screendump", filename=str(self.png_path), format="png")
                png = self.png_path.read_bytes() if shot == {} else self.png
                if png != self.png:
                    self.png, self.frames = png, self.frames + 1
                self.dial, self.sfd = self._get("dial"), self._get("sfd")
                while not self.lines.empty():
                    line = self.lines.get()
                    if line is not None:
                        self.log.append(line.decode("latin-1").rstrip())
            time.sleep(0.01)


def main(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py qemu view", description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--dial", default="P", help="mode dial at start (default P)")
    ap.add_argument("--sfd", type=int, default=7, help="smart function dial at start, 0..7 (default 7)")
    ap.add_argument("--lens", default="none", choices=LENS_MODES, help="lens contacts at start (default none)")
    ap.add_argument("--single", action="store_true", help="single-thread TCG instead of MTTCG")
    ap.add_argument("--root", default=str(q.ROOT / "unpacked"), help="unpacked firmware: main.bin (default: unpacked)")
    ap.add_argument("--machine", default="kp", help="QEMU machine (default kp; kp-devtest has only the UI devices)")
    ap.add_argument("--media-dir", help="folder of live-view videos and pictures, also where uploads go (default: a temporary one)")
    ap.add_argument("--sdcard", help="SD card: a folder (photos land in it) or a FAT image, as `kpemu.py qemu run --sdcard`")
    ap.add_argument("--qemu-arg", action="append", default=[], metavar="ARG", help="extra QEMU argument; repeatable")
    opts = ap.parse_args(argv)
    if not q.QEMU.exists():
        raise SystemExit(f"{q.QEMU} is missing: run tools/qemu/build.sh")
    kernel = ["-kernel", str(Path(opts.root) / "main.bin")] if opts.machine == "kp" else []
    with tempfile.TemporaryDirectory(prefix="kpemu-view-") as tmp:
        sock = Path(tmp) / "qmp"
        media = opts.media_dir or str(Path(tmp) / "media")
        # -S: the dial, sfd and lens are set before the first instruction
        cmd = [str(q.QEMU), "-M", opts.machine, *kernel, "-display", "none", "-monitor", "none", "-serial", "stdio", "-S",
               "-global", f"kp-framesrc.media-dir={media}",
               "-qmp", f"unix:{sock},server=on,wait=off",
               "-accel", "tcg,thread=single" if opts.single else "tcg,thread=multi", *q.card_args(opts.sdcard, tmp), *opts.qemu_arg]
        proc = q.spawn(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(raw) for raw in proc.stdout] and lines.put(None), daemon=True).start()
        try:
            qmp = q.Qmp(sock)
            if "kp-keys" not in [e["name"] for e in qmp.call("qom-list", path="/machine")]:
                raise SystemExit(f"-M {opts.machine} has no kp-keys: the board must call kp_keys_create and kp_disp_create "
                                 "(qemu/hw/misc/kp-ui.h)")
            for prop, value in (("dial", parse_dial(opts.dial)), ("sfd", opts.sfd), ("lens", opts.lens)):
                reply = qmp.call("qom-set", path=KEYS, property=prop, value=value)
                if reply != {}:
                    raise SystemExit(f"--{prop} {value}: {reply.get('desc', reply)}")
            qmp.call("cont")
            return QemuViewer(qmp, proc, lines, Path(tmp) / "frame.png", media).serve(opts.port)
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
