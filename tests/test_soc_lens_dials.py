"""Lens model (--set lens=kaf) and runtime dial rotation (mode dial, fd, rd, sfd, sd) acceptance test (~15 s wall)."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc.machine import Machine

with tempfile.TemporaryDirectory() as tmp:
    png = Path(tmp) / "frame.png"
    # 1. Boot with KAF digital lens in M mode: verify no mode 120 focal-length prompt, then turn fd +3 / rd -3
    m = Machine(cores=2, board={
        "lens": "kaf",
        "dial": "M",
        "png": str(png),
    })
    reason = m.run(ms=900)
    assert reason.startswith("time:"), reason
    modes = [l for l in m.log if "New Mode Id " in l]
    assert any(l.endswith("New Mode Id 1") for l in modes) and not any(l.endswith("New Mode Id 120") for l in modes), modes
    assert m.dev["cc_keys"].dial_name == "M"
    before = png.read_bytes()

    # Turn front & rear e-dials at run time (changes shutter speed 1/125 -> 1/180 and aperture F8.0 -> F5.6)
    m.dev["cc_keys"].turn("fd", 3)
    m.dev["cc_keys"].turn("rd", -3)
    reason = m.run(ms=400)
    assert reason.startswith("time:"), reason
    after = png.read_bytes()
    assert after != before, "e-dial rotation did not update the status screen"

    # 2. Runtime mode-dial + sfd + 3rd dial rotation (lens=none so CC scans quickly)
    png2 = Path(tmp) / "dial.png"
    m2 = Machine(cores=2, board={
        "dial": "P",
        "keys": "wait 1000; dial Av; wait 300; dial Tv; wait 300; sfd 2; sd +2",
        "png": str(png2),
    })
    reason = m2.run(ms=1800)
    assert reason.startswith("time:"), reason
    assert m2.dev["cc_keys"].dial_name == "Tv"
    assert m2.dev["cc_keys"].sfd_pos == 2
    assert m2.dev["disp"].frames >= 4, m2.dev["disp"].frames
    print(f"soc lens+dials ok: KAF M-mode e-dial updated frame, runtime dial P->Av->Tv ({m2.dev['disp'].frames} frames)")
