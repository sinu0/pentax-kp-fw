"""IPCU at 0xFFF50000: the mailboxes through which the DC and the CC interrupt each other (package D).

Eight mailboxes at +0x100 + 0x80·mb (layout verified in the drivers at 0x409cf7d0 on the DC
and 0x4002bd60 on the CC; the semantics are inferred from how both sides use them):

    +0x00 SRC      sender's unit bit; a write sticks only while the mailbox is free, 0 frees it
    +0x04 MODE     0 = the receiver acknowledges by hand (ACKSET); else clearing the last DST bit acknowledges
    +0x08 SEND     bit 0: request the interrupt of every unit in DST that is not masked
    +0x10/14/18    DST set / clear / status: receiving units
    +0x20/24/28    MASK set / clear / status
    +0x30/34/38    ACK set / clear / status: an acknowledge interrupts the unit in SRC
    +0x40..        data words

Unit u interrupts on GIC line 48 + u. The DC is unit 0 (line 48) and unit 12, the CC unit 2
(line 50) and unit 13. A handler finds its mailbox in MBADR(u) at +0x80 + 4·u: mailbox offset
in bits 11..0, bit 12 = request, bit 13 = acknowledge. +0x900 has bit mb set while mailbox mb
is taken. Mailbox 2 carries no messages: both cores use its SRC as a lock (0x40342190).

"""
from emu.soc.device import Device, reg

MAILBOXES, UNITS, WORDS = 8, 16, 16
FIRST_IRQ = 48
REQUEST, ACK = 0x1000, 0x2000


class Ipcu(Device):
    name, base = "ipcu", 0xFFF50000

    def __init__(self, machine):
        super().__init__(machine)
        self.dst, self.mask, self.ack = ([0] * MAILBOXES for _ in range(3))
        self.lines = [False] * UNITS

    def src(self, mb):
        return self.v[0x100 + 0x80 * mb]

    def pending(self, unit):
        """MBADR value for `unit`: the first mailbox that interrupts it, 0 when none does."""
        for mb in range(MAILBOXES):
            m = 0x100 + 0x80 * mb
            bit = 1 << unit
            flags = (REQUEST if self.v[m + 0x08] & 1 and self.dst[mb] & ~self.mask[mb] & bit else 0) | \
                    (ACK if self.ack[mb] and self.src(mb) == bit else 0)
            if flags:
                return m | flags
        return 0

    def update(self):
        for unit in range(UNITS):
            level = bool(self.pending(unit))
            if level != self.lines[unit]:
                self.lines[unit] = level
                self.irq(FIRST_IRQ + unit, level)

    # --- register handlers: `off` is the register's offset, the mailbox is in its bits 10..7 ---

    def claim(self, off, value):
        if not value:  # (inferred) freeing the mailbox drops its acknowledge: the CC frees without ACKCLR
            self.ack[(off - 0x100) >> 7] = 0
        if not value or not self.v[off]:
            self.v[off] = value
        self.update()

    def store(self, off, value):
        self.v[off] = value
        self.update()

    def bits(field, op):
        def write(self, off, value):
            mb = (off - 0x100) >> 7
            state = getattr(self, field)
            state[mb] = op(state[mb], value)
            if field == "dst" and not state[mb] and self.v[off & ~0x7F | 0x04] & 7 and self.v[off & ~0x7F | 0x08] & 1:
                self.ack[mb] = 1  # (inferred) modes other than 0: the last receiver's clear acknowledges
            self.update()
        return write

    def status(field):
        return lambda self, off: getattr(self, field)[(off - 0x100) >> 7]

    def taken(self, off):
        return sum(1 << mb for mb in range(MAILBOXES) if self.src(mb))

    def address(self, off):
        return self.pending((off - 0x80) >> 2)

    SET, CLEAR = (lambda old, v: old | v), (lambda old, v: old & ~v)
    REGS = [*reg(0x80, "MBADR", read=address, count=UNITS), *reg(0x900, "MBSTAT", read=taken)]
    for _mb in range(MAILBOXES):
        _m = 0x100 + 0x80 * _mb
        REGS += [*reg(_m + 0x00, f"SRC{_mb}", write=claim), *reg(_m + 0x04, f"MODE{_mb}"),
                 *reg(_m + 0x08, f"SEND{_mb}", write=store),
                 *reg(_m + 0x10, f"DSET{_mb}", write=bits("dst", SET)),
                 *reg(_m + 0x14, f"DCLR{_mb}", write=bits("dst", CLEAR)),
                 *reg(_m + 0x18, f"DSTAT{_mb}", read=status("dst")),
                 *reg(_m + 0x20, f"MSET{_mb}", write=bits("mask", SET)),
                 *reg(_m + 0x24, f"MCLR{_mb}", write=bits("mask", CLEAR)),
                 *reg(_m + 0x28, f"MSTAT{_mb}", read=status("mask")),
                 *reg(_m + 0x30, f"ACKSET{_mb}", write=bits("ack", SET)),
                 # (inferred) any acknowledge clear drops the whole acknowledge: the sender writes its own unit bit
                 *reg(_m + 0x34, f"ACKCLR{_mb}", write=bits("ack", lambda old, v: 0 if v else old)),
                 *reg(_m + 0x38, f"ACKSTAT{_mb}", read=status("ack")),
                 *reg(_m + 0x40, f"DATA{_mb}_", count=WORDS)]
    del _mb, _m
