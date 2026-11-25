"""SD host controller at 0x36000000, SDHCI register layout, with an SD card behind it.

Without `--sdcard` no card answers: PRESENT_STATE bit 16 stays clear. The normal firmware never gets
here either way: stubs/files.py marks its card initialized (`SdMemoryDriver`) and serves host files.
The SD Writer (`main.bin` +0, docs/sdwriter.md) has its own driver and talks to this block.

With `--sdcard PATH` a read-only SDHC card is inserted: PATH is a host directory (a FAT32 image with
its root files is built on the first command, `emu/soc/fatimage.py`) or an image file (used as is, with
its MBR). Commands finish at once. The card knows CMD0 2 3 6 7 8 9 12 13 16 17 18 55 and ACMD6 13 41 51;
any other command times out. Writes are not modelled. Data moves by PIO (BUFFER), SDMA or ADMA2.

+0x2c is the word of clock control (bits 0..15), timeout control and software reset (bits 24..26):
bit 1 "internal clock stable" follows bit 0 "internal clock enable", and a reset completes at once.
INT_STATUS bits only set when the same bit of INT_STATUS_ENABLE is on (as on real SDHCI).
"""
import struct
from pathlib import Path

from emu.soc import fatimage
from emu.soc.device import Device, ignore, reg

RESETS = 0x07000000
SECTOR = 512
RCA = 0x1234
OCR = 0xC0FF8000  # powered up, high capacity
CID = bytes.fromhex("0000004B5045454D4B500000010000AA")  # not a real card: made up, `KPEMU`
SCR = bytes.fromhex("0235800000000000")                   # SD 3.0, 1 and 4 bit bus
IDLE, READY, IDENT, STBY, TRAN = range(5)
CMD_COMPLETE, XFER_COMPLETE, BUF_READ, CMD_TIMEOUT = 0x1, 0x2, 0x20, 0x10000


class Card:
    """The SD card's protocol: `command(index, arg)` -> (response words, data to read) or None for no answer."""

    def __init__(self, source):
        self.source, self.image = Path(source), None
        self.state, self.app = IDLE, False

    def sectors(self):
        if self.image is None:
            self.image = self.source.read_bytes() if self.source.is_file() else fatimage.build(self.source)
        return len(self.image) // SECTOR

    def status(self, app=False):
        return self.state << 9 | 0x100 | 0x20 * app

    def csd(self):  # CSD version 2.0, 128 bits without the CRC byte; C_SIZE is the capacity in 512 KiB units
        c_size = max(self.sectors() // 1024 - 1, 0)
        return (1 << 126 | 0x0E << 112 | 0x5A << 96 | 0x5B5 << 84 | 9 << 80 | c_size << 48 | 1 << 46 | 0x7F << 39) >> 8

    def command(self, index, arg, count=1):
        app, self.app = self.app, False
        r1 = [self.status()]
        match (index, app):
            case (0, _):
                self.state = IDLE
                return [], b""
            case (8, False):
                return [arg & 0xFFF], b""
            case (55, _):
                self.app = True
                return [self.status(True)], b""
            case (41, True):
                self.state = READY
                return [OCR], b""
            case (2, False):
                self.state = IDENT
                return [int.from_bytes(CID[:15], "big") >> (32 * i) & 0xFFFFFFFF for i in range(4)], b""
            case (3, False):
                self.state = STBY
                return [RCA << 16 | self.status() & 0xFFFF], b""
            case (9, False):
                return [self.csd() >> (32 * i) & 0xFFFFFFFF for i in range(4)], b""
            case (7, False):
                self.state = TRAN if arg >> 16 == RCA else STBY
                return r1, b""
            case (12 | 13 | 16, False) | (6 | 42, True):
                return r1, b""
            case (13, True):
                return r1, bytes(64)
            case (51, True):
                return r1, SCR
            case (6, False):
                return r1, bytes(64)  # switch function: no function supported
            case (17 | 18, False):
                if self.state != TRAN or arg + count > self.sectors():
                    return None
                return r1, self.image[arg * SECTOR:(arg + count) * SECTOR]
        return None


class SdHost(Device):
    name, base = "sdhci", 0x36000000

    def __init__(self, machine):
        super().__init__(machine)
        path = machine.board.get("sdcard")
        self.card = Card(path) if path else None
        self.queue, self.offset = b"", 0  # PIO data and how much of it was read

    # --- registers -----------------------------------------------------------------

    def clock(self, off):
        return self.v[off] & ~2 | (self.v[off] & 1) << 1

    def control(self, off, value):
        self.v[off] = value & ~RESETS
        if value & RESETS:
            self.queue = b""
            if value & 0x01000000:
                self.v[0x30] = 0

    def present(self, off):  # 17 card state stable, 19 write-protect pin, 20..23 DAT lines high, 11 PIO read ready
        return 0x00FA0000 | 0x10000 * bool(self.card) | 0x800 * bool(self.queue)

    def raise_status(self, bits):
        self.v[0x30] |= bits & self.v[0x34]

    def clear_status(self, off, value):
        self.v[0x30] &= ~value
        self.refill()

    def refill(self):  # the next PIO block is ready
        if self.queue and self.offset % ((self.v[0x04] & 0xFFF) or SECTOR) == 0:
            self.raise_status(BUF_READ)

    def buffer(self, off):
        word, self.queue = self.queue[:4], self.queue[4:]
        self.offset += 4
        if not self.queue:
            self.raise_status(XFER_COMPLETE)
        else:
            self.refill()
        return int.from_bytes(word.ljust(4, b"\0"), "little")

    def command(self, off, value):
        self.v[off] = value
        mode, cmd = value & 0xFFFF, value >> 16
        index, flags = cmd >> 8 & 0x3F, cmd & 0xFF
        count = self.v[0x04] >> 16 if mode & 2 else 1
        answer = self.card and self.card.command(index, self.v[0x08], count)
        if answer is None:
            self.raise_status(CMD_TIMEOUT)
            return
        words, data = answer
        self.v.update({0x10 + 4 * i: words[i] if i < len(words) else 0 for i in range(4)})
        self.raise_status(CMD_COMPLETE | XFER_COMPLETE * ((flags & 3) == 3))  # a response with busy ends with transfer complete
        if not (flags & 0x20 and data):
            return
        data = data[:count * (self.v[0x04] & 0xFFF)] if index == 18 else data
        if not mode & 1:
            self.queue, self.offset = data, 0
            self.refill()
        else:
            self.dma(data)
            self.raise_status(XFER_COMPLETE)

    def dma(self, data):
        if (self.v[0x28] >> 3) & 3 == 0:  # SDMA
            self.machine.write(self.v[0x00], data)
            return
        table = self.v[0x58]  # ADMA2: 8-byte descriptors, attribute u16, length u16, address u32
        while data:
            attr, length, addr = struct.unpack("<HHI", self.machine.read(table, 8))
            table += 8
            if attr >> 4 & 3 == 2:  # transfer
                chunk, data = data[:length or 0x10000], data[length or 0x10000:]
                self.machine.write(addr, chunk)
            if attr & 2:
                break

    REGS = [*reg(0x00, "SDMA_ADDR"), *reg(0x04, "BLOCK"), *reg(0x08, "ARGUMENT"), *reg(0x0C, "COMMAND", write=command),
            *reg(0x10, "RESPONSE", count=4), *reg(0x20, "BUFFER", read=buffer, write=ignore),
            *reg(0x24, "PRESENT_STATE", read=present, write=ignore), *reg(0x28, "HOST_CONTROL"),
            *reg(0x2C, "CLOCK_CTRL", read=clock, write=control), *reg(0x30, "INT_STATUS", write=clear_status),
            *reg(0x34, "INT_STATUS_ENABLE"), *reg(0x38, "INT_SIGNAL_ENABLE"),
            *reg(0x40, "CAPABILITIES", reset=0x07 << 24 | 1 << 22 | 1 << 21 | 1 << 19 | 50 << 8 | 0x20, write=ignore),
            *reg(0x58, "ADMA_ADDR")]
