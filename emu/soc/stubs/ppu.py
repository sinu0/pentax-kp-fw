"""PPU (the sensor-side image processor behind `PPUControlSpiDriver`), faked at the SPI queue.

Every PPU register driver (SYS, ISP, PDSP, PWM, AEWD ...; 270 call sites) takes a queue slot,
fills it, calls `PPUControlSpiDriver::TransmitDataQueue` and usually waits up to 1 s on its
own event flag for the answer. Nothing answers on the SPI side, so each access would end in
`PPU_xxx_REG TIMEOUT` and a queue dump. Here the transfer completes at once: the body of
TransmitDataQueue is replaced by ARM code that frees the slot, calls the slot listener's done callback
(which sets the caller's event flag) and returns 1. Writes go nowhere; a read leaves its result as it was (0).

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
SHUTDOWN_CIS = 0x4054F888  # "CIS Shut Down Power Mclk...": writes a PPU register, waits for PP_Hs (P0.7) low
CC_EXECUTE_COMM = 0x40075C78  # AfPPUDriver::ExecuteComm(this, u8 *rx, const u8 *tx, size, header) -> 1 ok
# this+0xc0: index of the slot just taken, this+0x20: 32 slot pointers.
# Slot: +0 state (0 free), +0x18 direction (2 read), +0x24 listener, +0x30 length. As in qemu/hw/misc/kp-stub-ppu.c the
# listener's done callback (vfunc 2, event 0x1200001) runs: it copies a read's rx (0 bytes here), frees the type-4
# slot's buffers (PPU pool, ~4.4 KB per PDSP write) and sets the driver's event flag.


def branch(src, dst, cond=0xE, link=False):
    return cond << 28 | (0x0B if link else 0x0A) << 24 | (dst - src - 8) >> 2 & 0xFFFFFF


def install(machine):
    code = [0xE59400C0,                                         # ldr r0, [r4, #0xc0]       slot index
            0xE200001F,                                         # and r0, r0, #0x1f
            0xE0840100,                                         # add r0, r4, r0, lsl #2
            0xE5905020,                                         # ldr r5, [r0, #0x20]       slot
            0xE3A01000,                                         # mov r1, #0
            0xE5851000,                                         # str r1, [r5]              state: free
            0xE5952018,                                         # ldr r2, [r5, #0x18]       direction
            0xE3520002,                                         # cmp r2, #2
            0x05851030,                                         # streq r1, [r5, #0x30]     a read returns 0 bytes
            0xE5950024,                                         # ldr r0, [r5, #0x24]       listener
            0xE3500000,                                         # cmp r0, #0
            branch(BODY + 44, BODY + 72, cond=0),               # beq done
            0xE3001001,                                         # movw r1, #1
            0xE3401120,                                         # movt r1, #0x120           r1 = 0x1200001
            0xE1A02005,                                         # mov r2, r5
            0xE5903000,                                         # ldr r3, [r0]
            0xE5933008,                                         # ldr r3, [r3, #8]
            0xE12FFF33,                                         # blx r3
            0xE3A06001,                                         # done: mov r6, #1
            branch(BODY + 76, EPILOGUE)]                        # b epilogue
    machine.write(BODY, struct.pack(f"<{len(code)}I", *code))
    gpio = machine.dev["gpio"]  # the PPU answers the power-off request at once, as in kp-stub-ppu.c
    machine.cpus[0].tap(SHUTDOWN_CIS, lambda cpu: gpio.levels.__setitem__(0, gpio.levels[0] & ~0x80))
    if len(machine.cpus) > 1:
        machine.write(CC_EXECUTE_COMM, struct.pack("<2I", 0xE3A00001, 0xE12FFF1E))  # mov r0, #1; bx lr
        machine.cpus[1].tap(CC_EXECUTE_COMM, lambda cpu: machine.write(cpu.arg(1), bytes(cpu.arg(3))))
