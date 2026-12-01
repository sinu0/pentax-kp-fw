"""`kpemu.py qemu view`: the browser viewer (emu/kp/viewer.py: its page and endpoints) on a running QEMU.

    kpemu.py qemu view [--port 8765] [--dial P|Av|..] [--sfd N] [--lens none|ka|kaf|file:PHOTO] [--single] [--root DIR] [--adjust DIR|none]
                       [--machine NAME] [--qemu-arg ARG ...]

QEMU runs in real time (MTTCG) with the display off (`--window`: QEMU's own GTK window). Frames do not go through QMP:
kp-disp copies each changed LCD picture (at most once per vsync) into a shared file (`-global kp-disp.shm=`), a thread
here JPEG-encodes new ones with a persistent ffmpeg and /stream.mjpg sends them to the page (up to 60 per second, nothing
while the picture is still). /frame.png is a `screendump` made on request. Keys and dials are `qom-set`s on /machine/kp-keys (kp-keys.c), the
mode dial and smart function dial in `/state` are `qom-get`s, the log is the debug UART on a pipe. Guest time is
host time (real-time mode). The live-view source dropdown talks to /machine/kp-framesrc (kp-framesrc.c): `source`,
`error` and `sources` are qom-get/qom-set, uploads go to the device's media-dir (`--media-dir`, a temporary folder
by default). A machine without that device keeps the choice in the viewer only.
`--machine kp-devtest` runs the two devices alone, without firmware.
"""
import argparse
import heapq
import json
import mmap
import os
import queue
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from emu.adjust import BACKUP, adj_file, firmware_root
from emu.kp.keys import DIAL_POSITIONS, lens_arg, parse_dial
from emu.kp.viewer import Viewer
from emu.targets import qemu as q

KEYS = "/machine/kp-keys"
FRAMESRC = "/machine/kp-framesrc"
POLL_S = 0.1   # dial state per second: 10
HDR = 32       # kp-disp.c: "KPFB", width, height, stride, u64 sequence (odd while written), then BGRA pixels


class JpegStream:
    """The LCD frames kp-disp writes into the shared file, as JPEGs. `wait(last)` blocks for the next one."""

    def __init__(self, path, quit_event):
        self.f = open(path, "r+b")
        self.mem = mmap.mmap(self.f.fileno(), 0, access=mmap.ACCESS_READ)
        self.quit, self.n, self.jpeg, self.cond, self.size, self.ff = quit_event, 0, b"", threading.Condition(), None, None
        threading.Thread(target=self._feed, daemon=True).start()

    def wait(self, last, timeout=1):
        with self.cond:
            self.cond.wait_for(lambda: self.n != last or self.quit.is_set(), timeout)
            return self.n, self.jpeg

    def _read(self, seen):
        """(sequence, width, height, pixels) of a new complete frame, else None; the sequence is re-read after the copy."""
        if self.mem[:4] != b"KPFB":
            return None
        seq = struct.unpack_from("<Q", self.mem, 16)[0]
        if seq == seen or seq & 1:
            return None
        w, h = struct.unpack_from("<II", self.mem, 4)
        pixels = self.mem[HDR:HDR + w * h * 4]
        return (seq, w, h, pixels) if struct.unpack_from("<Q", self.mem, 16)[0] == seq else None

    def _encoder(self, w, h):
        if self.ff:
            self.ff.stdin.close()
            self.ff.wait()
        # -fps_mode passthrough: one JPEG per frame in, however irregular; mjpeg q 3 is about JPEG quality 85;
        # -threads 1: frame threads hold back the last frames, a still picture would never come out
        self.ff = subprocess.Popen(["ffmpeg", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "bgra", "-video_size", f"{w}x{h}",
                                    "-framerate", "60", "-i", "-", "-c:v", "mjpeg", "-q:v", "3", "-pix_fmt", "yuvj420p",
                                    "-fps_mode", "passthrough", "-threads", "1", "-flush_packets", "1", "-f", "image2pipe", "-"],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.size = (w, h)
        threading.Thread(target=self._collect, args=(self.ff,), daemon=True).start()

    def _collect(self, ff):
        buf = b""
        while chunk := ff.stdout.read1(1 << 16):
            buf += chunk
            while (end := buf.find(b"\xff\xd9")) >= 0:   # EOI: byte stuffing keeps FF D9 out of the scan data
                with self.cond:
                    self.jpeg, self.n = buf[:end + 2], self.n + 1
                    self.cond.notify_all()
                buf = buf[end + 2:]

    def _feed(self):
        seen = 0
        while not self.quit.is_set():
            frame = self._read(seen)
            if not frame:
                time.sleep(0.004)
                continue
            seen, w, h, pixels = frame
            try:
                if self.size != (w, h):
                    self._encoder(w, h)
                self.ff.stdin.write(pixels)
                self.ff.stdin.flush()
            except OSError:
                self.size = None   # ffmpeg died: start a new one with the next frame
        if self.ff:
            self.ff.kill()


class QemuViewer(Viewer):
    exit_with_qemu = False  # --exit-with-qemu

    def __init__(self, qmp, proc, lines, png_path, media_dir, shm_path):
        super().__init__(png_path)
        self.stream, self.shot_n = JpegStream(shm_path, self.quit), -1
        self.qmp, self.proc, self.lines, self.media = qmp, proc, lines, Path(media_dir)
        self.shot_lock = threading.Lock()
        self.qmp_lock = threading.Lock()  # the HTTP threads read the live-view source too
        self.has_source = "kp-framesrc" in [e["name"] for e in self._call("qom-list", path="/machine")]
        names = self._get("key-names").split(",")
        self.bits = {name: 1 << i for i, name in enumerate(names)}
        self.down = self._get("keys")
        self.timers, self.t0, self.log = [], time.monotonic(), []
        self.dial, self.sfd = self._get("dial"), self._get("sfd")
        self.dial_names = {code: name for name, code in DIAL_POSITIONS}

    def frame_png(self):
        """A `screendump` (holds QEMU's lock for ~140 ms), made only when a new frame arrived since the last one."""
        with self.shot_lock:  # HTTP threads share png_path: one dumps while another would read it half-written
            if self.stream.n != self.shot_n:
                n = self.stream.n
                if self._call("screendump", filename=str(self.png_path), format="png") == {}:
                    self.png, self.shot_n = self.png_path.read_bytes(), n
            return self.png

    def _call(self, command, **args):
        if self.proc.poll() is not None:
            return None  # QEMU ended: its QMP socket is gone (a BrokenPipe traceback per page poll otherwise)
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

    def _stop(self, reason):
        self.stop_reason = reason
        print(f"stop: {reason}", flush=True)
        if self.exit_with_qemu:
            threading.Thread(target=self.server.shutdown, daemon=True).start()  # serve() returns

    def _run(self):
        try:
            self._loop()
        except (OSError, ValueError) as e:  # QMP dead or timed out (ConnectionError is an OSError), or a half reply
            self._stop(f"QMP error: {e!r}")

    def _loop(self):
        next_frame = 0
        while not self.quit.is_set():
            self._apply_events()
            while self.timers and self.timers[0][0] <= self._now():
                heapq.heappop(self.timers)[2]()
            if time.monotonic() >= next_frame:
                next_frame = time.monotonic() + POLL_S
                if self.proc.poll() is not None:
                    self._stop(f"exit: QEMU ended with code {self.proc.returncode}")
                    return
                self.frames = self.stream.n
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
    ap.add_argument("--lens", default="none", help="lens contacts at start: none, ka, kaf or file:PHOTO (default none)")
    ap.add_argument("--single", action="store_true", help="single-thread TCG instead of MTTCG")
    ap.add_argument("--root", default=str(q.ROOT / "unpacked"), help="unpacked firmware: main.bin (default: unpacked)")
    ap.add_argument("--adjust", default=None, metavar="DIR|none", help="factory calibration on E: from a CAMERA=>SD backup "
                    "(default: camera-backup when it holds KBnnn.ADJ; none: the blank templates)")
    ap.add_argument("--machine", default="kp", help="QEMU machine (default kp; kp-devtest has only the UI devices)")
    ap.add_argument("--media-dir", help="folder of live-view videos and pictures, also where uploads go (default: a temporary one)")
    ap.add_argument("--sdcard", help="SD card: a folder (photos land in it) or a FAT image, as `kpemu.py qemu run --sdcard`")
    ap.add_argument("--window", action="store_true", help="also show QEMU's own window (-display gtk), keys map as in the page")
    ap.add_argument("--exit-with-qemu", action="store_true", help="stop when QEMU ends (./kp emu-link: a dead link must not "
                    "look alive), instead of serving the page with the stop reason")
    ap.add_argument("--qemu-arg", action="append", default=[], metavar="ARG", help="extra QEMU argument; repeatable")
    opts = ap.parse_args(argv)
    # kill / a closed terminal unwind like Ctrl-C: the finally below stops QEMU and the temp dir is removed (506 were left in /tmp)
    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, lambda *_: sys.exit(0))
    if not q.QEMU.exists():
        raise SystemExit(f"{q.QEMU} is missing: run tools/qemu/build.sh")
    if opts.adjust is None:
        opts.adjust = adj_file(BACKUP) and BACKUP
    root = firmware_root(None if opts.adjust == "none" else opts.adjust, opts.root)
    kernel = ["-kernel", str(root / "main.bin")] if opts.machine == "kp" else []
    with tempfile.TemporaryDirectory(prefix="kpemu-view-") as tmp:
        sock = Path(tmp) / "qmp"
        q.check_sock_path(sock)
        with socket.socket() as probe:  # a busy port is better found before QEMU boots than after
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)  # as the HTTP server: TIME_WAIT is not busy
            try:
                probe.bind(("127.0.0.1", opts.port))
            except OSError as e:
                raise SystemExit(f"port {opts.port} is busy ({e}); another ./kp view or emu-link?")
        media = opts.media_dir or str(Path(tmp) / "media")
        # -S: the dial, sfd and lens are set before the first instruction
        cmd = [str(q.QEMU), "-M", opts.machine, *kernel, "-display", q.display(opts.window), "-monitor", "none", "-serial", "stdio", "-S",
               "-global", f"kp-framesrc.media-dir={media}", "-global", f"kp-disp.shm={Path(tmp) / 'frame.shm'}",
               "-qmp", f"unix:{sock},server=on,wait=off",
               "-accel", "tcg,thread=single" if opts.single else "tcg,thread=multi", *q.card_args(opts.sdcard, tmp), *opts.qemu_arg]
        # TMPDIR: kp-stub-files' kpemu-files-* dir goes with this temp dir when QEMU is killed (as in qemu.py)
        proc = q.spawn(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env={**os.environ, "TMPDIR": tmp})
        lines = queue.Queue()
        threading.Thread(target=lambda: [lines.put(raw) for raw in proc.stdout] and lines.put(None), daemon=True).start()
        try:
            qmp = q.Qmp(sock, proc, lines)
            if "kp-keys" not in [e["name"] for e in qmp.call("qom-list", path="/machine")]:
                raise SystemExit(f"-M {opts.machine} has no kp-keys: the board must call kp_keys_create and kp_disp_create "
                                 "(qemu/hw/misc/kp-ui.h)")
            for prop, value in (("dial", parse_dial(opts.dial)), ("sfd", opts.sfd), ("lens", lens_arg(opts.lens))):
                reply = qmp.call("qom-set", path=KEYS, property=prop, value=value)
                if reply != {}:
                    raise SystemExit(f"--{prop} {value}: {reply.get('desc', reply)}")
            qmp.call("cont")
            viewer = QemuViewer(qmp, proc, lines, Path(tmp) / "frame.png", media, Path(tmp) / "frame.shm")
            viewer.exit_with_qemu = opts.exit_with_qemu
            rc = viewer.serve(opts.port, ready=lambda server: setattr(viewer, "server", server))
            return 1 if viewer.stop_reason else rc
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
