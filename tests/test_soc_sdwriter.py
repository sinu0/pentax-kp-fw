"""Acceptance, recovery plan stage 1: the SD Writer against a card model and a raw NAND model, then a boot from that NAND.

(a) no card: error 0x8, ShutDown, never the NAND writer; (b) files from tools/pfw.py sdwriter: "complete!", NAND holds
block 0 and the stream; (c) the emulator boots from that NAND to the status screen; (d) a damaged DATA.BIN is accepted
by the SD Writer and only the boot fails; (e) bad blocks are skipped. About 2 minutes.
"""
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path
sys.path.insert(0, str(ROOT / "tests"))
import backend  # tests/backend.py: KP_BACKEND=python (default) or qemu
from emu.soc import romboot
from emu.soc.devices.nandc import PAGES, NandFlash
from tools import pfw

NAND_WRITER = "wirte sram code"  # the NAND writer's first line (FUN_400012c8)
BLOCKS = 256
python = backend.BACKEND == "python"
BOOT, BOOT_MS = r"New Mode Id 1$", 3000 if python else 20_000  # guest ms on both (qemu: the first 8 s real time, the rest turbo)
STREAM = pfw.STREAM_SLOT
MAIN = (ROOT / "unpacked/main.bin").read_bytes()
FILES = pfw.sdwriter_files((ROOT / "download/fwdc232b.bin").read_bytes())


def writer(tmp, name, files=None, bad="", settle_ms=0):
    """The SD Writer to its first "complete!" or error (backend.sdwriter); returns its UART text and the NAND file."""
    return backend.sdwriter(tmp, name, files, bad, BLOCKS, settle_ms)


def words(par, count):
    return [int(line, 0) for line in par.decode().split("\r\n")[:count] if line.startswith("0x")]


def table(flash, page):
    out = []
    for (block,) in struct.iter_unpack("<H", flash.read(0, page, 1)):
        if block == 0xFFFF:
            break
        out.append(block)
    return out


def check_nand(path, files, sram_blocks, stream_blocks):
    """Block 0 and the code blocks hold what docs/sdwriter.md says."""
    flash = NandFlash(path)
    nand, sdram = words(files["NAND.PAR"], 33), words(files["SDRAM.PAR"], 36)
    page0 = flash.read(0, 0, 1)
    want = b"FUJITSU!" + struct.pack("<12I", *nand[:12]) + struct.pack("<36I", *sdram) + bytes(16)
    want += struct.pack("<16I", *nand[12:28])  # NAND.PAR lines 13..28; 29 and 30 are strings
    assert page0 == want.ljust(2048, b"\0"), "block 0 page 0 (boot header)"
    assert table(flash, 1) == sram_blocks and table(flash, 2) == stream_blocks, (table(flash, 1), table(flash, 2)[:4])
    assert flash.read(0, 3, 61) == b"\xff" * 2048 * 61, "block 0 pages 3.. stay erased"
    data = files["DATA.BIN"]
    code = {"sram": (sram_blocks, data[STREAM:]), "sdram": (stream_blocks, data[:STREAM])}
    for blocks, blob in code.values():
        for i, block in enumerate(blocks):
            chunk = blob[i * 0x20000:(i + 1) * 0x20000]
            assert flash.read(block, 0, PAGES)[:len(chunk)] == chunk, f"block {block}"
    return flash


with tempfile.TemporaryDirectory() as tmp:
    # (a) no card: the default stays "no card"
    text, _ = writer(tmp, "a", settle_ms=60000 if python else 15000)  # it hangs after ShutDown (docs/sdwriter.md)
    assert "Error occur! Index = 0x8" in text and NAND_WRITER not in text, text
    print("ok (a) no card: error 0x8, ShutDown, the NAND writer is never entered")

    # (b) with a card: complete, and the model NAND holds the stream at the decoded blocks
    text, nand = writer(tmp, "b", FILES)
    assert "complete!" in text and "Error occur" not in text and text.count(NAND_WRITER) == 1, text
    flash = check_nand(nand, FILES, [1], list(range(2, 130)))
    assert romboot.rom_nand_boot(flash) == MAIN, "the boot ROM model must decode the stream we wrote to main.bin"
    print("ok (b) complete!; block 0, both tables and 129 blocks as documented; the stream decodes to main.bin")

    # (c) boot from that NAND to the status screen
    assert backend.boot_nand(nand, BLOCKS, BOOT, BOOT_MS), "no status screen after the boot from NAND"
    print("ok (c) boot from NAND: New Mode Id 1")

    # (d) a damaged DATA.BIN: the SD Writer has no check and says complete; the boot model has none either, and the
    #     damage shows only when the decoder stops or the firmware crashes
    bad = dict(FILES, **{"DATA.BIN": FILES["DATA.BIN"][:0x30000] + b"\xff" * 0x100 + FILES["DATA.BIN"][0x30100:]})
    text, nand_d = writer(tmp, "d", bad)
    assert "complete!" in text and "Error occur" not in text, "the SD Writer accepts a damaged DATA.BIN"
    assert romboot.rom_nand_boot(NandFlash(nand_d)) != MAIN  # this damage still decodes, to a different image
    assert not backend.boot_nand(nand_d, BLOCKS, BOOT, BOOT_MS), "the firmware booted from a damaged image"
    print("ok (d) damaged DATA.BIN: SD Writer says complete, boot model decodes a different image, the firmware crashes")
    shutil.copy(nand, Path(tmp) / "flip.nand")  # the same damage made in another place breaks the decoder itself
    flip = NandFlash(str(Path(tmp) / "flip.nand"))
    block = table(flip, 2)[0]
    data = bytearray(flip.read(block, 0, PAGES))
    data[0x10000:0x10100] = b"\xff" * 0x100
    assert flip.erase(block) and flip.program(block, 0, bytes(data))
    try:
        romboot.rom_nand_boot(flip)
        raise AssertionError("the damaged stream decoded")
    except romboot.RomBootError as e:
        print("ok (d) damage in another place: the boot model stops:", e)

    # (e) bad blocks 1 and 3: skipped, marks and contents kept, the stream still decodes
    text, nand_e = writer(tmp, "e", FILES, bad="1,3")
    assert "complete!" in text and "Error occur" not in text, text
    flash = check_nand(nand_e, FILES, [2], list(range(4, 132)))  # the stream starts after the sram block 2; block 3 is bad
    assert flash.is_bad(1) and flash.is_bad(3) and flash.read(3, 0, PAGES) == b"\xff" * 0x20000, "bad blocks stay untouched"
    assert romboot.rom_nand_boot(flash) == MAIN
    print("ok (e) bad blocks 1 and 3 skipped: sram code in block 2, stream in blocks 4..131")

print("soc sdwriter ok")
