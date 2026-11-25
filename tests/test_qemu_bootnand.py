"""Q5: `-machine kp,boot-nand=on` end to end: the Python SD Writer run writes a NAND image (as tests/test_soc_sdwriter.py (b)),
QEMU's boot ROM model loads main from it (kp-romboot) and the firmware reaches "New Mode Id 1" and the status screen.
Skips without a QEMU build. About 2 minutes (the Python SD Writer run).
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.soc.machine import Machine  # noqa: E402
from tools import pfw  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]
BLOCKS = 256
SHUTDOWN = 0x40000B24


def main():
    if not QEMU.exists():
        print("skip")
        return
    files = pfw.sdwriter_files((ROOT / "download/fwdc232b.bin").read_bytes())
    with tempfile.TemporaryDirectory() as tmp:
        card = Path(tmp) / "card"
        card.mkdir()
        for name, blob in files.items():
            (card / name).write_bytes(blob)
        nand = Path(tmp) / "k.nand"
        m = Machine(mips=10, board={"boot_pins": 0, "nand": str(nand), "nand_blocks": BLOCKS, "sdcard": str(card)})
        m.bus.poll_limit = 0
        assert m.run(ms=60000, until=SHUTDOWN).startswith("pc:")
        assert "complete!" in bytes(m.dev["usio"].tx).decode("latin-1")
        shot = Path(tmp) / "boot.png"
        out = subprocess.run([*KPEMU, "qemu", "run", "--ms", "30000", "--until", r"New Mode Id 1$", "--after", "1500",
                              "--screendump", str(shot), "--qemu-arg=-machine", "--qemu-arg=kp,boot-nand=on",
                              "--qemu-arg=-global", f"--qemu-arg=kp-nandc.file={nand}",
                              "--qemu-arg=-global", f"--qemu-arg=kp-nandc.blocks={BLOCKS}"],
                             capture_output=True, text=True, timeout=120).stdout
        assert "stop: log:" in out, out[-1500:]
        assert shot.stat().st_size > 5000, "status screen not drawn"  # a black frame is about 1 KB; the pixel-exact check is test_qemu_status.py
    print("ok: SD Writer NAND image -> QEMU boot-nand -> New Mode Id 1 and a status screen")


if __name__ == "__main__":
    main()
