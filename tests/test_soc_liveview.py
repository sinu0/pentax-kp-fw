"""Live view acceptance: flipping the live lever raises the mirror, streams 4:2:0 frames to the LCD, and exits cleanly (~12 s wall)."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import frame, keys
from emu.soc.machine import Machine

with tempfile.TemporaryDirectory() as tmp:
    png = Path(tmp) / "lv.png"
    m = Machine(cores=2, board={
        "png": str(png),
    })
    assert not m.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")  # the GUI is up; the key script starts here
    keys.run(m, "wait 200; +live; wait 1100; -live")
    # Boot -> ShootingGuideMode (mode 2, then LiveViewMode 3 after ~3 s) -> live frame rendered -> exit back to StatusDisplayMode (mode 1)
    reason = m.run(ms=1300)
    assert reason.startswith("time:"), reason
    assert any("New Mode Id 2" in l for l in m.log), "ShootingGuideMode (2), the way into live view, not entered"
    assert any("liveview: filled" in l for l in m.log), "liveview buffers not filled"
    assert not any("VSYNC ERROR" in l or "WaitForProcess() NG" in l for l in m.log), [l for l in m.log if "LVS" in l]
    w, h, _rgba, colours = frame.render(m.dev["disp"], m.read)
    assert (w, h) == (720, 480) and colours > 1000, (w, h, colours)
    assert png.is_file() and png.stat().st_size > 0

    # Release live lever -> mirror returns down and camera returns to mode 1
    reason = m.run(ms=800)
    assert reason.startswith("time:"), reason
    modes = [l for l in m.log if "New Mode Id " in l]
    assert modes[-1].endswith("New Mode Id 1"), modes
    print(f"soc liveview ok: {w}x{h}, {colours} colours in LV, clean exit to mode 1")
