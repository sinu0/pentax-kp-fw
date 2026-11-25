"""Raw NAND flash and the Denali-style controller at 0x32800000 / command port 0x32000000.

Only as far as the SD Writer's own driver needs it (docs/sdwriter.md); `CNandFlashDriver` and its library are
stubs (stubs/nand.py), and its raw read (0x4062D5F8) reads the same flash model through `NandFlash`.

Flash: one host file of `blocks` x 64 pages x (2048 data + 64 spare) bytes, erased = 0xff.
    --set nand=FILE          the file (default: a temporary one, created on the first write)
    --set nand_blocks=N      blocks of a new file (default 1024); an existing file sets its own size
    --set nand_bad=1,5       blocks marked bad (spare byte 0 of page 0 = 0) when the file is opened
A bad block fails every erase and program, as a worn-out block does.

Command port (Denali indexed access): a write to +0x00 sets the address word `0x08000000 | block << 6 | page`,
a write to +0x10 sends a command or data word for that address:
    0x01                      erase the block
    0x41 / 0x42               later DMA reads and writes touch the spare area / the data area
    0x01802000 | 0x100 | n    DMA of n pages (0x100: write), followed by two words: RAM address, upper address
Interrupt status at 0x32800410 (write 1 to clear): bit 2 DMA done, bit 0 DMA failed, bit 8 erase done, bit 5 erase
failed, bit 13 reset done (set when the glue block's reset register is written, `top.py`; only with `--set nand` or `boot_pins=0`).
Geometry: 0x32800150 pages per block, 0x170 page size, 0x180 spare size.
Spare area of a page written by DMA is whatever the guest sends; no ECC is generated.
"""
import os
import tempfile

from emu.soc.device import Device, ignore, reg

PAGE, SPARE, PAGES = 2048, 64, 64
RAW = PAGE + SPARE
BLOCK_SHIFT = 6
CTRL = 0x800000  # controller registers, relative to the command port
DMA_FLAGS, DMA_WRITE = 0x01802000, 0x100
DONE_DMA, FAIL_DMA, DONE_ERASE, FAIL_ERASE, DONE_RESET = 1 << 2, 1 << 0, 1 << 8, 1 << 5, 1 << 13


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


def flash_from_board(board) -> NandFlash:
    bad = [int(x) for x in str(board.get("nand_bad", "")).split(",") if x]
    return NandFlash(board.get("nand"), int(board.get("nand_blocks", 1024)), bad)


class NandController(Device):
    name, base = "nand", 0x32000000

    def __init__(self, machine):
        super().__init__(machine)
        b = machine.board
        self.flash = machine.flash
        self.address, self.words, self.spare = 0, [], False
        # Reset-done is only raised in a run that uses the model: the un-stubbed firmware library (soc selftest) keeps polling it.
        self.active = "nand" in b or b.get("boot_pins", 1) == 0

    def set_address(self, off, value):
        self.address = value

    def status(self, bits):
        self.v[CTRL + 0x410] |= bits

    def clear_status(self, off, value):
        self.v[off] &= ~value

    def reset_done(self):
        if self.active:
            self.status(DONE_RESET)

    def command(self, off, value):
        a = self.address & 0x07FFFFFF
        block, page = a >> BLOCK_SHIFT, a & (PAGES - 1)
        if self.words:  # the two words after a DMA command
            self.words.append(value)
            if len(self.words) == 3:
                self.dma(block, page, *self.words[:2])
                self.words = []
        elif value == 0x01:
            self.status(DONE_ERASE | (0 if self.flash.erase(block) else FAIL_ERASE))
        elif value in (0x41, 0x42):
            self.spare = value == 0x41
        elif value & DMA_FLAGS == DMA_FLAGS:
            self.words = [value]
        else:
            self.machine.add_log(f"nand: unknown command 0x{value:x} at address 0x{self.address:x}")

    def dma(self, block, page, command, ram):
        count, size = command & 0xFF, SPARE if self.spare else PAGE
        if command & DMA_WRITE:
            ok = self.flash.program(block, page, self.machine.read(ram, count * size), self.spare)
        else:
            self.machine.write(ram, self.flash.read(block, page, count, self.spare))
            ok = True
        self.status(DONE_DMA | (0 if ok else FAIL_DMA))

    REGS = [*reg(0x00, "INDEX_ADDR", write=set_address), *reg(0x10, "INDEX_DATA", write=command),
            *reg(CTRL + 0x150, "PAGES_PER_BLOCK", reset=PAGES, write=ignore),
            *reg(CTRL + 0x170, "PAGE_SIZE", reset=PAGE, write=ignore), *reg(CTRL + 0x180, "SPARE_SIZE", reset=SPARE, write=ignore),
            *reg(CTRL + 0x410, "INTR_STATUS", write=clear_status), *reg(CTRL + 0x700, "DMA_ENABLE")]
