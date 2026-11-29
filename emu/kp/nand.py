"""The raw NAND file of QEMU's kp-nandc (`-global kp-nandc.file=`) read from the host, and the boot ROM model on it.

NAND file: `blocks` x 64 pages x (2048 data + 64 spare) bytes, erased = 0xff; a block is bad when spare byte 0
of its page 0 is 0 (qemu/hw/misc/kp-nandc.c keeps the same layout).

rom_nand_boot: our model of the boot ROM that starts the camera from NAND. The ROM itself was never seen.

What it does here, as far as docs/sdwriter.md can tell: read block 0 page 0 (the `FUJITSU!` header), read the
block table of the "sdram code" from page 2, read those blocks back to back, and decode the RELC stream in
them into 0x40000000, where the normal boot starts. The sram code and its table (page 1) are not used: after
a user update that table points at zeros and the RX113 image, and the camera still boots.
Unknown: how the real ROM finds the stream, what it checks (nothing here, like the SD Writer), and what it
does with the DRAM and NAND settings in page 0.
The C twin is qemu/hw/misc/kp-romboot.c.
"""
import os
import struct
import tempfile

from tools import pfw

PAGE, SPARE, PAGES = 2048, 64, 64
RAW = PAGE + SPARE

LUT_SIZE_AT = 0x10  # page 0: NAND.PAR word 2, the entries of a block table (pages = ceil(2 * entries / page size))


class NandFlash:
    """The flash chip: pages by (block, page), backed by a host file that is created on the first write."""

    def __init__(self, path=None, blocks=1024, bad=()):
        self.path, self.blocks, self.bad = path or None, blocks, set(bad)
        self.fd = None
        if self.path and os.path.exists(self.path) or self.bad:
            self.open()

    def open(self):
        if self.fd is None:
            if self.path is None:
                self.fd, self.path = tempfile.mkstemp(prefix="kpemu-nand-")
            else:
                self.fd = os.open(self.path, os.O_RDWR | os.O_CREAT, 0o644)
            size = os.fstat(self.fd).st_size
            if size == 0:
                for _ in range(self.blocks):
                    os.write(self.fd, b"\xff" * RAW * PAGES)
            else:
                self.blocks = size // (RAW * PAGES)
            for block in self.bad:
                os.pwrite(self.fd, b"\0", (block * PAGES) * RAW + PAGE)

    def __del__(self):
        if self.fd is not None:
            os.close(self.fd)

    def read(self, block, page, count, spare=False) -> bytes:
        """`count` pages from (block, page) on, across block ends: their data areas, or their spare areas."""
        first, out = block * PAGES + page, bytearray()
        for i in range(first, first + count):
            at = i * RAW + PAGE * spare
            size = SPARE if spare else PAGE
            out += os.pread(self.fd, size, at) if self.fd is not None and i < self.blocks * PAGES else b"\xff" * size
        return bytes(out)

    def is_bad(self, block) -> bool:
        return self.read(block, 0, 1, spare=True)[0] == 0

    def erase(self, block) -> bool:
        self.open()
        if block >= self.blocks or self.is_bad(block):
            return False
        os.pwrite(self.fd, b"\xff" * RAW * PAGES, block * PAGES * RAW)
        return True

    def program(self, block, page, data, spare=False) -> bool:
        """Write whole data areas (or spare areas) of consecutive pages. shortcut: overwrites; real NAND only clears bits."""
        self.open()
        size = SPARE if spare else PAGE
        if block >= self.blocks or page + len(data) // size > PAGES or self.is_bad(block):
            return False
        for i in range(len(data) // size):
            os.pwrite(self.fd, data[i * size:(i + 1) * size], ((block * PAGES + page + i) * RAW) + PAGE * spare)
        return True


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
