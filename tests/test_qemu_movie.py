"""Movie recording on the QEMU `kp` machine, end to end: lever on movie, full press, record, full press again. The firmware's own movie pipeline
(MovieService, MOV writer) runs against the H.264 codec model (kp-stub-h264.c) and must leave a MOV like the camera's
own files: H.264 High, 1920x1080 at 30000/1001, a key frame every 15 frames, full range, and 48 kHz stereo sound. It checks
that every frame decodes, the picture is the live-view source, the sound is the microphone model's unbroken 1 kHz tone
(kp-stub-audio.c), the sound is as long as the picture, and that the camera can record a second clip afterwards.
Skips without a QEMU build or ffmpeg."""
import array
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

BAD = r"Card Full|Index Of Bank ERROR|DROP FRAME|STREAM INDEX COUNT|OverFlow|h264: (queue overflow|x264)|\[MovieSvc\].*Assertion"


def closed(q, at):
    return any("h264: encoder closed" in line for _, line in q.log[at:])


def start(q):
    """A short full press; back when the codec runs. Where the log of the clip begins."""
    at = len(q.log)
    q.press("swr", 150)
    t0 = q.guest_ms()
    while not any("h264: start:" in line for _, line in q.log[at:]):
        assert q.guest_ms() - t0 < 5000, f"the recording did not start\n{q.text()[-1500:]}"
        q.run(50)
    return at


def record(q, ms, tick=lambda: None):
    """Full press, `ms` of guest time, full press; back when the file is finished. The log from the start on. The presses
    are short: a stop press still held when the file is done starts the next recording. `tick` is called every 100 ms of the
    clip and while it is being finished."""
    at = start(q)
    for left in range(ms, 0, -100):
        q.run(min(100, left))
        tick()
    assert not closed(q, at), "the recording stopped by itself"
    q.press("swr", 150)
    t0 = q.guest_ms()
    while not closed(q, at):
        assert q.guest_ms() - t0 < 5000, f"the recording did not stop\n{q.text()[-1500:]}"
        q.run(50)
        tick()
    q.run(1000)                                                             # the writer finishes the file
    return "\n".join(line for _, line in q.log[at:])


def probe(mov):
    r = subprocess.run(["ffprobe", "-v", "error", "-show_streams", "-show_packets", "-of", "json", mov], capture_output=True, text=True, check=True)
    j = json.loads(r.stdout)
    video, audio = (next(s for s in j["streams"] if s["codec_type"] == t) for t in ("video", "audio"))
    return video, audio, [p for p in j["packets"] if p["stream_index"] == video["index"]]


def check(mov, log, size=(1920, 1080), rate="30000/1001", gop=15, red=True):
    assert not re.search(BAD, log), re.search(BAD, log).group(0)
    video, audio, packets = probe(mov)
    want = {"codec_name": "h264", "profile": "High", "level": 40, "width": size[0], "height": size[1], "r_frame_rate": rate,
            "color_range": "pc", "has_b_frames": 0}
    assert {k: video[k] for k in want} == want, video
    n = int(video["nb_frames"])
    assert n == len(packets) == int(re.search(r"encoder closed, (\d+) frames", log).group(1)), (n, len(packets))
    assert [i for i, p in enumerate(packets) if "K" in p["flags"]] == list(range(0, n, gop)), "key frames"
    assert (audio["codec_name"], audio["sample_rate"], audio["channels"]) == ("pcm_s16le", "48000", 2), audio
    assert abs(float(audio["duration"]) - float(video["duration"])) < 0.035, (audio["duration"], video["duration"])
    r = subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", mov, "-f", "null", "-"], capture_output=True, text=True)
    assert r.returncode == 0 and not r.stderr, r.stderr
    rgb = subprocess.run(["ffmpeg", "-v", "error", "-i", mov, "-frames:v", "1", "-vf", "scale=16:9:flags=area", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"],
                         capture_output=True, check=True).stdout
    r_, g, b = rgb[3 * 4 * 16:][:3]                                       # row 4, column 0: the test picture's left bar is red
    assert not red or r_ > 180 and g < 80 and b < 80, f"left bar {(r_, g, b)}, not red"
    pcm = array.array("h", subprocess.run(["ffmpeg", "-v", "error", "-i", mov, "-map", "0:a", "-f", "s16le", "-"], capture_output=True, check=True).stdout)
    left = pcm[::2]
    jumps = [i for i in range(48, len(left)) if left[i] != left[i - 48]]    # 1 kHz at 48 kHz: the same every 48 samples
    assert max(left) > 4000 and not jumps, f"sound: peak {max(left)}, {len(jumps)} breaks in the tone, first at {jumps[:3]}"
    return n


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-movie-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:   # the movie sequence counts frames; keep the order
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)                                     # the CC scans keys from about 1.5 s of guest time
            q.hold("movie")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(500)
            logs = [record(q, ms) for ms in (1000, 200)]
        movs = sorted(sd.rglob("*.MOV"))
        assert len(movs) == 2, movs
        frames = [check(m, log) for m, log in zip(movs, logs)]
    assert frames[0] >= 30 > frames[1] >= 1, frames                         # 1 s and 0.2 s; the firmware stops at whole GOPs of 15
    print(f"ok: clips of {frames} frames, 1080p30 High@4.0, every frame decodes, key frame every 15, sound unbroken")


if __name__ == "__main__":
    main()
