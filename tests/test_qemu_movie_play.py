"""Movie playback on the QEMU `kp` machine: records a clip whose picture carries a frame number (12 black or white bars, a
red band on top) and the microphone model's tone, opens it in playback and presses play (up), pause and play again. The
firmware's own player (PlaybackMovService) runs against the codec model, which decodes (kp-stub-h264.c). Every LCD picture is
matched with the frames of the MOV: they must come in order and at the clip's rate, stand still in the pause, and end in the
still view as it was before; the sound the audio model got must be the MOV's own. Then the same clip once more in real time
(MTTCG) without a pause; there the host's load decides the rate and how often the test can look, so only the order is checked.
Skips without a QEMU build or ffmpeg."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]

import emu.targets.qemu as qemu  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from test_qemu_movie import check, record  # noqa: E402

BAD = r"Assertion failed|not decoded|not drawn|bad stream|h264: .*(grey|overflow)|no default audio|audiodev"
W, H, BITS, SAMPLES = 320, 180, 12, 60
CLIP_MS = 3000
GOP_SOUND = 96096   # bytes: 15 frames of 29.97 fps in 48 kHz stereo s16


def source(path):
    """A video of 4096 frames: frame n shows the bits of n as bars, under a red band."""
    ff = subprocess.Popen(["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{W}x{H}", "-r", "30", "-i", "-",
                           "-vf", "format=yuv420p,drawbox=0:0:iw:ih/4:red:fill", "-c:v", "libx264", "-preset", "ultrafast", "-qp", "10", path],
                          stdin=subprocess.PIPE)
    for n in range(1 << BITS):
        ff.stdin.write(bytes(255 * (n >> x * BITS // W & 1) for x in range(W)) * H)
    ff.stdin.close()
    assert ff.wait() == 0


def signature(row):
    """Black or white at SAMPLES places of a row of grey values."""
    return [row[(2 * i + 1) * len(row) // (2 * SAMPLES)] > 128 for i in range(SAMPLES)]


def movie_frames(mov):
    row = 720
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", mov, "-vf", f"crop=iw:ih/4:0:ih/2,scale={row}:1:flags=area", "-pix_fmt", "gray",
                          "-f", "rawvideo", "-"], capture_output=True, check=True).stdout
    frames = [signature(raw[i:i + row]) for i in range(0, len(raw), row)]
    assert len({tuple(f) for f in frames}) == len(frames), "the clip has two equal frames: no order to check"
    return frames


class Lcd:
    def __init__(self, q, frames, tmp):
        self.q, self.frames, self.png = q, frames, Path(tmp) / "lcd.png"
        self.still = self.picture()   # the clip's thumbnail: a live-view frame near the start, not always one of the clip

    def picture(self):
        w, h, pixels, _ = self.q.screendump(self.png)
        assert (w, h) == (720, 480), (w, h)
        step = len(pixels) // (w * h)                                       # 4: QEMU's PNG has a filler byte
        r, g, b = pixels[step * (80 * w + w // 2):][:3]
        assert r > 180 and g < 60 and b < 60, f"the band is {(r, g, b)}, not red"
        return pixels, signature(pixels[step * 240 * w + 1:step * 241 * w:step])

    def shot(self):
        """(guest ms, index of the clip's frame on the LCD, None for the still view)"""
        ms = self.q.guest_ms()
        sig = self.picture()[1]
        if sig == self.still[1]:
            return ms, None
        wrong, at = min((sum(a != b for a, b in zip(sig, f)), i) for i, f in enumerate(self.frames))
        assert wrong <= 2, f"the LCD shows no frame of the clip (nearest {at}, {wrong} of {SAMPLES} samples differ)"
        return ms, at

    def follow(self, done):
        """Sample the LCD about once per frame until done(); [(guest ms, frame index)]"""
        seen, end = [], self.q.guest_ms() + 15_000
        while not done(seen):
            assert self.q.guest_ms() < end, f"playback hangs: {seen[-5:]}\n{self.q.text()[-1500:]}"
            ms, at = self.shot()
            if at is not None:
                seen.append((ms, at))
            self.q.run(5)
        return seen


def rate(seen):
    """Frames per second between the first and the last change of the picture."""
    change = [b for a, b in zip(seen, seen[1:]) if a[1] != b[1]]
    return (change[-1][1] - change[0][1]) * 1000 / (change[-1][0] - change[0][0])


def check_sound(sound, pcm, resumed):
    """The clip's sound, sample for sample. After a pause the player starts its GOP again and silences the frames it has shown
    already (FUN_40603D64), so with `resumed` one GOP may begin with silence."""
    assert len(sound) == len(pcm), f"{len(sound)} bytes of sound of {len(pcm)}"
    cut = 0
    for at in range(0, len(pcm), GOP_SOUND):
        got, want = sound[at:at + GOP_SOUND], pcm[at:at + GOP_SOUND]
        if got != want:
            silent = len(got) - len(got.lstrip(b"\0")) & ~3
            assert got[silent:] == want[silent:], f"the sound at {at / 192000:.2f} s is not the clip's"
            cut += 1
    assert cut <= resumed, f"{cut} GOPs begin with silence"


def play(sd, mode, frames, pause):
    with tempfile.TemporaryDirectory(prefix="kp-play-") as tmp:
        wav = Path(tmp) / "sound.wav"
        qemu.AUDIO = ["-audiodev", f"wav,id=kp,path={wav},out.frequency=48000"]
        with Session(sdcard=sd, mode=mode) as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)                                         # the CC scans keys from about 1.5 s of guest time
            q.press("disp", 200)
            assert q.wait(r"New Mode Id 190$", 5_000), q.text()[-1500:]
            q.run(1500)
            lcd = Lcd(q, frames, tmp)
            at = len(q.log)

            def logged(pattern, skip=at):
                return [line for _, line in q.log[skip:] if re.search(pattern, line)]

            q.press("up", 100)
            assert q.wait(r"New Mode Id 204$", 5_000, at), q.text()[-1500:]
            parts = []
            if pause:
                parts.append(lcd.follow(lambda s: s and s[-1][1] >= len(frames) // 3))
                q.press("up", 100)
                q.run(1200)                                                 # the player finishes its GOP of 15 frames, or the next one, first
                quiet = len(q.log)
                held = [lcd.shot()[1]]
                for _ in range(5):
                    q.run(200)
                    held.append(lcd.shot()[1])
                assert len(set(held)) == 1 and parts[0][-1][1] <= held[0] < len(frames) - 15, f"pause: {held} after {parts[0][-1]}"
                assert not logged(r"\[AUDIO\] play", quiet), "sound started in the pause"
                q.press("up", 100)
            parts.append(lcd.follow(lambda s: logged(r"New Mode Id 190$")))
            q.run(1000)
            assert logged("h264: decoder closed, "), "the decoder was left open"
            assert lcd.picture() == lcd.still, "the still view is not back"
            text = "\n".join(logged(""))
        sound = wav.read_bytes()[44:]                                       # QEMU leaves the sizes in the header 0
    assert not re.search(BAD, text), re.search(BAD, text).group(0)
    order = [i for part in parts for _, i in part]
    assert order == sorted(order), f"frames out of order: {order}"
    assert order[-1] >= len(frames) - (3 if mode == "icount" else 15), f"the last frame seen is {order[-1]} of {len(frames)}"
    return parts, len(set(order)), sound


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-movie-play-") as td:
        sd, clip = Path(td) / "sd", Path(td) / "count.mkv"
        sd.mkdir()
        source(clip)
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:
            q.qom_set("/machine/kp-framesrc", "source", str(clip))
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)
            q.hold("movie")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(500)
            log = record(q, CLIP_MS)
        mov, = sd.rglob("*.MOV")
        n = check(mov, log.replace("DROP FRAME", ""), red=False)                # a busy host can lose the recording a frame
        frames = movie_frames(mov)
        assert len(frames) == n
        pcm = subprocess.run(["ffmpeg", "-v", "error", "-i", mov, "-map", "0:a", "-f", "s16le", "-"], capture_output=True, check=True).stdout
        for mode, pause in ("icount", True), ("mttcg", False):
            parts, shown, sound = play(sd, mode, frames, pause)
            fps = [rate(p) for p in parts]
            print(f"{mode}: {shown} of {n} frames seen, {', '.join(f'{f:.1f}' for f in fps)} fps, {len(sound) / 192000:.2f} s of sound")
            check_sound(sound, pcm, resumed=pause)
            if mode == "icount":
                assert all(28 < f < 32 for f in fps), fps
                jump = max(b[1] - a[1] for p in parts for a, b in zip(p, p[1:]))
                assert jump <= 2, f"{jump - 1} frames in a row did not reach the LCD"
    print(f"ok: {n} frames play in order at 30 fps, pause holds, the sound is the clip's, back to the still view")


if __name__ == "__main__":
    main()
