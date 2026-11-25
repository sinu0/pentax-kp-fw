"""Q4: a normal (no live view) shutter press takes the photo from the chosen frame source: with a lavfi colour-bars video as
/machine/kp-framesrc source and lens=kaf (half press focuses, full press shoots) the JPEG on the card looks like the bars,
not like the built-in test picture. Skips without a QEMU build, ffmpeg or magick."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402


def small(args, tmp):
    """The picture as 16x9 raw RGB, via ffmpeg."""
    out = subprocess.run(["ffmpeg", "-loglevel", "error", *args, "-vf", "scale=16:9", "-frames:v", "1", "-pix_fmt", "rgb24",
                          "-f", "rawvideo", "-"], check=True, capture_output=True, cwd=tmp).stdout
    assert len(out) == 16 * 9 * 3
    return out


def distance(a, b):
    return sum(abs(x - y) for x, y in zip(a, b)) / len(a)


def photo(source, sd):
    with Session(lens="kaf", sdcard=sd) as q:
        assert q.wait(r"New Mode Id 1$", 20_000), q.text()[-1500:]
        if source:
            q.qom_set("/machine/kp-framesrc", "source", str(source))
        q.run(1700)
        q.hold("sws")
        q.run(1500)   # focusing
        q.hold("swr")
        q.run(300)
        q.hold("swr", False)
        q.hold("sws", False)
        assert q.wait(r"New Mode Id 4$", 30_000), q.text()[-1500:]
        q.run(1500)
        return q.text()


def main():
    if not QEMU.exists() or not all(shutil.which(t) for t in ("ffmpeg", "magick")):
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        clip = tmp / "bars.mp4"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "smptebars=size=640x360:rate=30", "-t", "1",
                        str(clip)], check=True)
        results = {}
        for name, source in (("bars", clip), ("default", None)):
            sd = tmp / name
            sd.mkdir()
            text = photo(source, sd)
            jpgs = sorted(sd.rglob("*.JPG"))
            assert len(jpgs) == 1, (jpgs, text[-1500:])
            results[name] = small(["-i", str(jpgs[0])], tmp)
        ref = small(["-i", str(clip)], tmp)
        near, far = distance(results["bars"], ref), distance(results["default"], ref)
        assert near < 25 and near < far / 2, f"JPEG vs source {near:.1f}, test picture vs source {far:.1f}"
        print(f"qemu capture source ok: distance to the source {near:.1f} (test picture {far:.1f})")


if __name__ == "__main__":
    main()
