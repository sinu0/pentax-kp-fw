"""Boot to "New Mode Id 1" and draw the status screen (720x480, not blank). KP_BACKEND=python (default) or qemu.
The pixel-exact comparison of the two emulators is tests/test_qemu_status.py."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import backend

for lens in ("none", "kaf"):
    with backend.session(lens=lens) as cam:
        cam.run(until=r"New Mode Id 1$")
        cam.run(ms=1500)
        w, h, rgba = cam.frame()
        assert (w, h) == (720, 480), (w, h)
        assert len(set(rgba[::4 * 997])) > 3, "the status screen is blank"
        assert any(l.endswith("New Mode Id 1") for l in cam.log)
print(f"status screen ok on {backend.BACKEND}")
