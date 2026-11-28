"""Full slot table in the RAM loader (QEMU): a test-only loader built with -DMAX_SLOTS=1 (temp dir, the shipped
loader_ram.bin is untouched) boots a card that loads two relocatable modules. The second one (MENU) must be refused
with `slots full`, the camera must still reach the status screen, and no module block may overlap the loader's first
copy at 0x48F00000. Run: .venv/bin/python -I tests/test_qemu_kphb_slots.py. Skips without a QEMU build."""
import re
import shutil
import sys
import tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "mods/assets/kphb"))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402
import build  # noqa: E402

if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
with tempfile.TemporaryDirectory(prefix="kp-slots-") as td:
    variant = build.build_ram_loader(defs=["-DMAX_SLOTS=1"], out=Path(td) / "loader_slots1.bin")
    root, sd = kp_app.prepare("launcher", Path(td))
    shutil.copy2(variant, sd / "KPHB/LOADER.BIN")
    with Session(sdcard=sd, root=root, lens="kaf") as q:
        assert q.wait(r"\[KPHB\] \S*MENU\.KPHB: slots full", 30_000), q.text()[-1500:]
        q.run(3000)
        txt = q.text()
        assert "[CRASH]" not in txt, txt[-2000:]
        assert "[MENU] resident" not in txt, "the refused MENU ran"
        assert re.search(r"New Mode Id 1$", txt, re.M), "no status screen"
        bases = [int(m[1], 16) for m in re.finditer(r"\[KPHB\] loaded \S+ \d+\+\d+ B at 0x([0-9a-f]{8})", txt)]
        assert bases, txt[-1500:]
        assert not any(0x48F00000 - 0x20000 < b < 0x48F04000 for b in bases), bases
        print("  loaded at", [hex(b) for b in bases])
print("qemu kphb slots ok: a slot table of 1 loads AGENT, refuses MENU with `slots full`, camera runs on, no block at the loader")
