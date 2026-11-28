"""Playback acceptance: capture a photo to the emulated SD card, then press disp to enter playback mode 190 (~25 s wall)."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import frame, keys
from emu.soc.machine import Machine

with tempfile.TemporaryDirectory() as tmp:
    sd = Path(tmp) / "sd"
    png = Path(tmp) / "pb.png"

    # 1. Capture a photo to the SD card
    m1 = Machine(cores=2, board={
        "sdcard": str(sd),
    })
    reason = m1.run(ms=3000, until=r"New Mode Id 1$")  # the GUI is up; the key script's clock starts here
    assert not reason.startswith("fault"), reason
    keys.run(m1, "wait 200; +sws; +swr; wait 350; -swr; -sws")
    reason = m1.run(ms=3500, until=r"files: open C:\\DCIM\\.*IMGP0001\.JPG")
    assert not reason.startswith("fault"), reason
    m1.run(ms=300)
    jpgs = sorted(sd.rglob("*.JPG"))
    assert len(jpgs) == 1, jpgs

    # 2. Boot with that SD card and press Playback (disp)
    m2 = Machine(cores=2, board={
        "sdcard": str(sd),
        "png": str(png),
    })
    assert not m2.run(ms=3000, until=r"New Mode Id 1$").startswith("fault")
    keys.run(m2, "wait 800; disp")  # mode 1 comes at ~870 ms, the CC reads keys from ~1500 ms (emu/soc/keys.py)
    reason = m2.run(ms=1900)
    assert reason.startswith("time:"), reason
    assert any(l.endswith("New Mode Id 190") for l in m2.log), [l for l in m2.log if "New Mode" in l]
    assert not any("IsSuccessDecodeJpeg" in l for l in m2.log), "JPEG decode failed in playback"
    assert any("resized 6016x4000 (4:2:2)" in l for l in m2.log), "full-res playback decode did not run"
    w, h, _rgba, colours = frame.render(m2.dev["disp"], m2.read)
    assert (w, h) == (720, 480) and colours > 5000, (w, h, colours)
    assert png.is_file() and png.stat().st_size > 0
    print(f"soc playback ok: mode 190 displayed {jpgs[0].name} ({w}x{h}, {colours} colours)")
