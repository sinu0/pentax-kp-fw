"""Q5: `-machine kp,boot-nand=on` end to end: the SD Writer on QEMU writes a NAND image (as tests/test_qemu_sdwriter.py (b)),
QEMU's boot ROM model loads main from it (kp-romboot) and the firmware reaches "New Mode Id 1" and the status screen,
through `kpemu.py qemu run --screendump`. Skips without a QEMU build.
With the camera's own block 0 (`camera-backup/DUMP/NAND_B0.BIN`, never in the repo) it also boots that block 0 in front of
the stock boot stream, laid out as its page 2 block table says (docs/recovery-plan.md "The real block 0").
"""
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tests"))

import backend  # noqa: E402
from emu.kp.nand import PAGE, PAGES, NandFlash  # noqa: E402
from tools import pfw  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]
BLOCKS = 256
DUMP_B0 = ROOT / "camera-backup/DUMP/NAND_B0.BIN"


def boot_dump_block0(tmp, fw):
    """The camera's block 0 as dumped (data areas only) plus the stock stream in the blocks its sdram table names."""
    b0 = DUMP_B0.read_bytes()
    nand = str(Path(tmp) / "dump.nand")
    flash = NandFlash(nand, blocks=BLOCKS)
    assert flash.program(0, 0, b0[:PAGES * PAGE])
    entries = struct.unpack_from("<I", b0, 0x10)[0]
    table = [blk for (blk,) in struct.iter_unpack("<H", b0[2 * PAGE:3 * PAGE])][:entries]
    stream, size = fw[pfw.CODE_START:pfw.CODE_START + pfw.STREAM_SLOT], PAGES * PAGE
    assert entries * size == len(stream) and 0xFFFF not in table, (entries, table)
    for chunk, blk in enumerate(table):
        assert flash.program(blk, 0, stream[chunk * size:(chunk + 1) * size])
    assert backend.boot_nand(nand, BLOCKS, r"New Mode Id 1$", 30000), "no New Mode Id 1 after a boot from the dumped block 0"


def main():
    if not QEMU.exists():
        print("skip")
        return
    fw = (ROOT / "download/fwdc232b.bin").read_bytes()
    files = pfw.sdwriter_files(fw)
    with tempfile.TemporaryDirectory() as tmp:
        text, nand = backend.sdwriter(tmp, "card", files, blocks=BLOCKS)
        assert "complete!" in text and "Error occur" not in text, text[-1500:]
        shot = Path(tmp) / "boot.png"
        out = subprocess.run([*KPEMU, "qemu", "run", "--ms", "30000", "--until", r"New Mode Id 1$", "--after", "1500",
                              "--screendump", str(shot), "--qemu-arg=-machine", "--qemu-arg=kp,boot-nand=on",
                              "--qemu-arg=-global", f"--qemu-arg=kp-nandc.file={nand}",
                              "--qemu-arg=-global", f"--qemu-arg=kp-nandc.blocks={BLOCKS}"],
                             capture_output=True, text=True, timeout=120).stdout
        assert "stop: log:" in out, out[-1500:]
        assert shot.stat().st_size > 5000, "status screen not drawn"  # a black frame is about 1 KB; the pixel-exact check is test_qemu_status.py
        if DUMP_B0.exists():
            boot_dump_block0(tmp, fw)
            print("ok: the camera's dumped block 0 + stock stream -> QEMU boot-nand -> New Mode Id 1")
    print("ok: SD Writer NAND image -> QEMU boot-nand -> New Mode Id 1 and a status screen")


if __name__ == "__main__":
    main()
