"""PPU (the sensor-side image processor behind `PPUControlSpiDriver`), faked at the SPI queue.

Every PPU register driver (SYS, ISP, PDSP, PWM, AEWD ...; 270 call sites) takes a queue slot,
fills it, calls `PPUControlSpiDriver::TransmitDataQueue` and usually waits up to 1 s on its
own event flag for the answer. Nothing answers on the SPI side, so each access would end in
`PPU_xxx_REG TIMEOUT` and a queue dump. Here the transfer completes at once: the body of
TransmitDataQueue is replaced by five instructions that set the caller's event flag and
return 1, and a tap frees the slot. Writes go nowhere; a read leaves its result as it was (0).

The CC (`--cores 2`) talks to the PPU too, over its SPI1 (`AfPPUDriver`, the AF sensor side:
GPIO, AFADSET ... packets). Nothing answers there either, and every packet logs
`PPU <name> Comm Rx Count Error`. Its packet exchange is replaced: the answer is all zero.
It is patched to `mov r0, #1; bx lr` plus a tap, not `cpu.stub`: the stub's pc write was
ignored there (see i2c.py).
"""
import struct

TRANSMIT = 0x40707A10       # PPUControlSpiDriver::TransmitDataQueue(this) -> 1; entered with the queue mutex held
BODY = TRANSMIT + 8         # after `push {r3-r7, lr}; mov r4, r0`
EPILOGUE = 0x40707C04       # unlock the queue mutex, return r6
EVENT_FLAG_SET = 0x40741084  # EventFlag::Set(this, pattern)
CC_EXECUTE_COMM = 0x40075C78  # AfPPUDriver::ExecuteComm(this, u8 *rx, const u8 *tx, size, header) -> 1 ok
# this+0xc0: index of the slot just taken, this+0x20: 32 slot pointers.
# Slot: +0 state (0 free), +0x24 listener = register driver + 0x10; the driver waits on bit 0 of its flag at +0x1c.
SLOT_INDEX, SLOTS, SLOT_LISTENER, LISTENER_TO_FLAG = 0xC0, 0x20, 0x24, 0x0C


def branch(src, dst, cond=0xE, link=False):
    return cond << 28 | (0x0B if link else 0x0A) << 24 | (dst - src - 8) >> 2 & 0xFFFFFF


def complete(cpu):
    m = cpu.machine
    this = cpu.reg("r4")
    slot = m.r32(this + SLOTS + 4 * (m.r32(this + SLOT_INDEX) & 0x1F))
    m.write(slot, struct.pack("<I", 0))
    cpu.reg("r0", m.r32(slot + SLOT_LISTENER) + LISTENER_TO_FLAG)


def install(machine):
    code = [0xE3A01001,                                         # mov r1, #1
            branch(BODY + 4, EVENT_FLAG_SET, link=True),        # bl EventFlag::Set   (r0 = the driver's flag, from the tap)
            0xE3A06001,                                         # mov r6, #1
            branch(BODY + 12, EPILOGUE)]                        # b epilogue
    machine.write(BODY, struct.pack(f"<{len(code)}I", *code))
    machine.cpus[0].tap(BODY, complete)
    if len(machine.cpus) > 1:
        machine.write(CC_EXECUTE_COMM, struct.pack("<2I", 0xE3A00001, 0xE12FFF1E))  # mov r0, #1; bx lr
        machine.cpus[1].tap(CC_EXECUTE_COMM, lambda cpu: machine.write(cpu.arg(1), bytes(cpu.arg(3))))
