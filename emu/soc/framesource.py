"""Live-view picture sources, independent of the emulator: cameras, image files, video files, a test picture.

    list_sources(media_dir=None) -> [{"spec", "label", "kind"}]   kind: camera | video | image | test
    src = FrameSource(spec)       spec: /dev/videoN, a video or image file, or an ImageMagick name (`logo:`)
    src.frame(w, h)               latest frame as planar YUV (Y, Cb, Cr; 4:2:0 or 4:2:2), or None before the first one
    src.error                     last problem ("camera busy", ...) or None; frame() itself never raises or blocks
    src.close()

Cameras and videos run one `ffmpeg` that scales to every size asked for so far (one output pipe per size; a new
size restarts it, since a camera can be opened only once); a thread per pipe keeps the newest frame. Videos loop
at their own frame rate. Images (any `magick` input, RAW included) are converted once per size.
`frame()` returns the same bytes object until a newer frame arrives, so callers can compare with `is`.
No emulator import here: the same ffmpeg pipe can be reused by a QEMU device.
"""
import os
import shutil
import subprocess
import threading
from pathlib import Path

VIDEO_EXT = {".mp4", ".mkv", ".mov", ".avi", ".webm", ".m4v", ".mpg", ".mpeg", ".gif"}
IMAGE_EXT = {".jpg", ".jpeg", ".png", ".bmp", ".webp", ".tif", ".tiff", ".pef", ".dng"}
PIX_FMT = {"4:2:0": "yuv420p", "4:2:2": "yuv422p"}
ROWS = {"4:2:0": 2, "4:2:2": 1}
TEST_PICTURE = "logo:"


def _is_capture(dev):
    """A camera's metadata node cannot be opened as video; ffmpeg's format listing tells."""
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        return False
    done = subprocess.run([ffmpeg, "-hide_banner", "-f", "v4l2", "-list_formats", "all", "-i", dev],
                          capture_output=True, text=True, timeout=10)
    return "Compressed:" in done.stderr or "Raw " in done.stderr


def list_sources(media_dir=None):
    out = [{"spec": TEST_PICTURE, "label": "Test picture", "kind": "test"}]
    for node in sorted(Path("/sys/class/video4linux").glob("video*"), key=lambda p: int(p.name[5:] or 0)):
        dev = f"/dev/{node.name}"
        try:
            name = (node / "name").read_text().strip()
            if os.access(dev, os.R_OK) and _is_capture(dev):
                out.append({"spec": dev, "label": f"{name} ({dev})", "kind": "camera"})
        except (OSError, subprocess.SubprocessError):
            pass
    if media_dir and Path(media_dir).is_dir():
        for f in sorted(Path(media_dir).iterdir()):
            ext = f.suffix.lower()
            if f.is_file() and ext in VIDEO_EXT | IMAGE_EXT:
                out.append({"spec": str(f), "label": f.name, "kind": "video" if ext in VIDEO_EXT else "image"})
    return out


class FrameSource:
    def __init__(self, spec):
        if not isinstance(spec, str) or not spec:
            raise ValueError("source must be a non-empty string")
        self.spec, self.error = spec, None
        path = Path(self.spec)
        self.camera = self.spec.startswith("/dev/video")
        self.live = self.camera or path.suffix.lower() in VIDEO_EXT
        if (self.live or path.suffix) and not path.exists():
            raise ValueError(f"{self.spec}: no such file or device")
        if self.live and not shutil.which("ffmpeg"):
            raise ValueError("ffmpeg is not installed")
        self._lock = threading.Lock()
        self._frames = {}   # (w, h, sampling) -> latest bytes
        self._sizes = []    # sizes the running ffmpeg writes
        self._proc, self._gen, self._closed = None, 0, False

    def frame(self, w, h, sampling="4:2:0"):
        key = (w, h, sampling)
        with self._lock:
            if self._closed:
                return None
            if self.live and key not in self._sizes:
                self._sizes.append(key)
                self._restart()
            elif not self.live and key not in self._frames:
                self._frames[key] = self._still(*key)
            return self._frames.get(key)

    def latest(self):
        """(w, h, sampling, data) of the biggest live frame so far, for a one-off full-size grab; None if none."""
        with self._lock:
            have = [(k, v) for k, v in self._frames.items() if v]
            if not have:
                return None
            key, data = max(have, key=lambda kv: kv[0][0] * kv[0][1])
            return (*key, data)

    def close(self):
        with self._lock:
            self._closed = True
            self._stop()

    def _still(self, w, h, sampling):
        exe = shutil.which("magick")
        done = exe and subprocess.run([exe, self.spec, "-auto-orient", "-resize", f"{w}x{h}!", "-colorspace", "sRGB",
                                       "-sampling-factor", sampling, "-interlace", "plane", "-depth", "8", "yuv:-"],
                                      capture_output=True)
        data = done and not done.returncode and done.stdout
        if not data or len(data) != w * h + 2 * (w // 2) * (h // ROWS[sampling]):
            self.error = f"{self.spec}: cannot read picture (magick missing or failed)"
            return None
        return data

    def _stop(self):
        self._gen += 1
        if self._proc:
            self._proc.kill()
            self._proc.wait()
            self._proc = None

    def _restart(self):
        self._stop()
        cmd = ["ffmpeg", "-loglevel", "error", "-nostdin"]
        cmd += ["-f", "v4l2", "-i", self.spec] if self.camera else ["-stream_loop", "-1", "-i", self.spec]
        pipes = []
        for w, h, sampling in self._sizes:
            r, wr = os.pipe()
            pipes.append((r, wr, (w, h, sampling)))
            cmd += ["-map", "0:v:0", "-vf", f"scale={w}:{h}" + ("" if self.camera else ",realtime"), "-pix_fmt", PIX_FMT[sampling], "-flush_packets", "1", "-f", "rawvideo", f"pipe:{wr}"]
        self.error = None
        try:
            self._proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                          pass_fds=[wr for _, wr, _ in pipes])
        except OSError as e:
            self.error = f"ffmpeg: {e}"
            self._proc = None
        for r, wr, key in pipes:
            os.close(wr)
            if self._proc:
                threading.Thread(target=self._read, args=(self._gen, self._proc, r, key), daemon=True).start()
            else:
                os.close(r)

    def _read(self, gen, proc, fd, key):
        w, h, sampling = key
        size = w * h + 2 * (w // 2) * (h // ROWS[sampling])
        with os.fdopen(fd, "rb", buffering=0) as pipe:
            while True:
                data = bytearray()
                while len(data) < size:
                    chunk = pipe.read(size - len(data))
                    if not chunk:
                        break
                    data += chunk
                if len(data) < size:
                    break
                with self._lock:
                    if gen != self._gen:
                        return
                    self._frames[key] = bytes(data)
        proc.wait()
        with self._lock:
            if gen == self._gen and not self.error:
                err = (proc.stderr.read() or b"").decode(errors="replace").strip().splitlines()
                self.error = f"{self.spec}: " + (err[-1] if err else "ffmpeg ended") + (" (camera busy?)" if self.camera else "")


def select(board, spec):
    """Make `spec` the live-view source of a machine's board (raises ValueError); the old one is closed."""
    new = FrameSource(spec)
    old, board["frame_source"] = board.get("frame_source"), new
    board["liveview"] = new.spec
    if old:
        old.close()
    return new


def current(board):
    """The board's source: `liveview`, else `photo`, else the test picture; created on first use."""
    if "frame_source" not in board:
        try:
            select(board, str(board.get("liveview") or board.get("photo", TEST_PICTURE)))
        except ValueError as e:
            board["frame_source"] = FrameSource(TEST_PICTURE)
            board["frame_source"].error = str(e)
    return board["frame_source"]


def to_planes(data, w, h, pitch, sampling="4:2:0"):
    """Planar Y, Cb, Cr -> (luma with `pitch`, chroma Cb Cr interleaved with `pitch`), the layout of the ring buffers."""
    cw, ch = w // 2, h // ROWS[sampling]
    luma, chroma = bytearray(pitch * h), bytearray(pitch * ch)
    cb, cr = w * h, w * h + cw * ch
    for row in range(h):
        luma[row * pitch:row * pitch + w] = data[row * w:(row + 1) * w]
    for row in range(ch):
        chroma[row * pitch:row * pitch + 2 * cw:2] = data[cb + row * cw:cb + (row + 1) * cw]
        chroma[row * pitch + 1:row * pitch + 2 * cw:2] = data[cr + row * cw:cr + (row + 1) * cw]
    return bytes(luma), bytes(chroma)
