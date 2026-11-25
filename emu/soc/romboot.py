"""rom_nand_boot: OUR MODEL of the boot ROM that starts the camera from NAND. The ROM itself was never seen.

What it does here, as far as docs/sdwriter.md can tell: read block 0 page 0 (the `FUJITSU!` header), read the
block table of the "sdram code" from page 2, read those blocks back to back, and decode the RELC stream in
them into 0x40000000, where the normal boot starts. The sram code and its table (page 1) are not used: after
a user update that table points at zeros and the RX113 image, and the camera still boots.
Unknown: how the real ROM finds the stream, what it checks (nothing here, like the SD Writer), and what it
does with the DRAM and NAND settings in page 0.
"""
import struct

from emu.soc.devices.nandc import PAGE, PAGES
from tools import pfw

LUT_SIZE_AT = 0x10  # page 0: NAND.PAR word 2, the entries of a block table (pages = ceil(2 * entries / page size))


class RomBootError(Exception):
    pass


def rom_nand_boot(flash) -> bytes:
    """The decoded main image the boot ROM would put at 0x40000000, read from `flash` (a `NandFlash`)."""
    header = flash.read(0, 0, 1)
    if header[:8] != b"FUJITSU!":
        raise RomBootError("block 0 page 0 has no FUJITSU! header")
    entries = struct.unpack_from("<I", header, LUT_SIZE_AT)[0]
    table = flash.read(0, 2, -(-2 * entries // PAGE))
    blocks = []
    for (block,) in struct.iter_unpack("<H", table):
        if block == 0xFFFF:
            break
        blocks.append(block)
    if not blocks:
        raise RomBootError("the sdram block table (block 0 page 2) is empty")
    stream = b"".join(flash.read(block, 0, PAGES) for block in blocks)
    try:
        image, _ = pfw.decompress(stream, 0)
    except (ValueError, IndexError, struct.error) as e:
        raise RomBootError(f"the stream in {len(blocks)} blocks does not decode: {e}") from e
    if not image:
        raise RomBootError("the stream decodes to nothing")
    return image
