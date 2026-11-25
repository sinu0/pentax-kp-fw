"""framesource: list_sources works with or without cameras; a looping video gives changing frames; errors do not raise (~5 s)."""
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import framesource

with tempfile.TemporaryDirectory() as tmp:
    video = Path(tmp) / "clip.mp4"
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=160x120:rate=15", "-t", "1", str(video)], check=True)
    (Path(tmp) / "notes.txt").write_text("not media")

    sources = framesource.list_sources(tmp)
    assert sources[0]["kind"] == "test" and {"spec": str(video), "label": "clip.mp4", "kind": "video"} in sources, sources
    assert all(s["kind"] != "image" and s["label"] != "notes.txt" for s in sources)
    for s in sources:
        assert s["kind"] != "camera" or s["spec"].startswith("/dev/video"), s

    src = framesource.FrameSource(str(video))
    deadline = time.monotonic() + 15
    first = None
    while first is None and time.monotonic() < deadline:
        first = src.frame(64, 48)
        time.sleep(0.05)
    assert first and len(first) == 64 * 48 * 3 // 2, src.error
    time.sleep(0.5)
    second = src.frame(64, 48)
    assert second != first, "video frames do not change"
    assert src.latest()[:3] == (64, 48, "4:2:0")
    src.close()
    assert src.frame(64, 48) is None

    still = framesource.FrameSource("logo:")
    data = still.frame(32, 32)
    assert len(data) == 32 * 32 * 3 // 2 and still.frame(32, 32) is data  # converted once, same object after
    for bad in ("/nonexistent/x.mp4", "/dev/video999"):
        try:
            framesource.FrameSource(bad)
            raise AssertionError(bad)
        except ValueError:
            pass
print(f"framesource ok: {len(sources)} sources")
