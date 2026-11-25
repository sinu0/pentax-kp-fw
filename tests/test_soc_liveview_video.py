"""Live view fed by a video file: the LCD frames change from one VSYNC to the next (~15 s wall)."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import frame, keys
from emu.soc.machine import Machine

with tempfile.TemporaryDirectory() as tmp:
    video = Path(tmp) / "clip.mp4"
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=320x240:rate=30", "-t", "2", str(video)], check=True)
    m = Machine(cores=2, board={"png": str(Path(tmp) / "lv.png"), "liveview": str(video)})
    assert not m.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")
    keys.run(m, "wait 200; +live")
    assert not m.run(ms=2500, until=r"New Mode Id 3$").startswith("fault")
    shots = []
    for _ in range(4):
        m.run(ms=250)
        shots.append(bytes(frame.render(m.dev["disp"], m.read)[2]))
    assert len(set(shots)) > 1, "live view picture did not change"
    assert any("liveview: filled" in l for l in m.log)
    assert not any("VSYNC ERROR" in l for l in m.log)
    m.board["frame_source"].close()
    print(f"soc liveview video ok: {len(set(shots))} different frames of {len(shots)}")
