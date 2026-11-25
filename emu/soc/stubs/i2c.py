"""I2C devices, faked above the bus: the register interfaces of the audio codec and of the
SlimPort HDMI transmitter.

Each driver clocks its register accesses through an I2C controller that it polls for interrupt
requests; with nothing behind it every access logs `Wait interrupt request time over` several
times. Here a write always succeeds and a read returns what was last written to that register
(0 before; SELF_CLEAR bits read back 0): the chips are present and report nothing (for SlimPort: no cable).

The functions are patched to `mov r0, #1; bx lr` and a tap does the work, instead of
`cpu.stub`: with two cores the SlimPort read was seen to run on after its stub had set pc
(Unicorn ignored the pc write), and a tap does not depend on it.
"""
import struct

RETURN_1 = struct.pack("<2I", 0xE3A00001, 0xE12FFF1E)  # mov r0, #1; bx lr
# (SendRegData, ReceiveRegData, number of address arguments after `this`)
#   SendRegData(this, address..., value) -> 1 ok;  ReceiveRegData(this, address..., u8 *value) -> 1 ok
DEVICES = (
    (0x404A0110, 0x404A0F90, 1),  # AudioCodecInternal: register
    (0x4063E5A0, 0x4063E8F4, 2),  # SlimportService: slave address, register
)
# Bits the chip clears itself when an operation is done. SlimPort TX_P0 0xe9 bit 0 starts an AUX
# transfer; the driver polls it up to 150 times with dly_tsk(2) (0x4063ed18).
SELF_CLEAR = {(0x70, 0xE9): 0x01}


def install(machine):
    dc = machine.cpus[0]
    for send_reg, receive_reg, n in DEVICES:
        regs = {}

        def send(cpu, regs=regs, n=n):
            key = tuple(cpu.arg(i) & 0xFF for i in range(1, n + 1))
            regs[key] = cpu.arg(n + 1) & 0xFF & ~SELF_CLEAR.get(key, 0)

        def receive(cpu, regs=regs, n=n):
            machine.write(cpu.arg(n + 1), bytes([regs.get(tuple(cpu.arg(i) & 0xFF for i in range(1, n + 1)), 0)]))

        for addr, fn in ((send_reg, send), (receive_reg, receive)):
            machine.write(addr, RETURN_1)
            dc.tap(addr, fn)
