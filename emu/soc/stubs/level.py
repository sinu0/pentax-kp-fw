"""CC accelerometer (electronic level): an MMA8452Q at I2C 0x1C, faked above the bus as i2c.py does for the DC's chips.

`ElectronicLevelService` (CC) reads WHO_AM_I (0x0D, must be 0x2A), writes its set-up, then every main-loop tick
burst-reads STATUS + OUT_X/Y/Z (0x00, 7 bytes) and PULSE_SRC (0x22). With nothing behind the bus every byte read 0 and
the CC logged `Accelerometer Init Error.` every ~127 ms. Its three register functions are patched to
`mov r0, #1; bx lr` plus a tap over one register file: written registers read back, reads auto-increment.

Gravity knob: `--set level=X,Y,Z` (milli-g in the sensor's axes; default -707,-707,0: camera level, landscape, 1 g down). It is read
at every sample, so changing `machine.board["level"]` tilts the camera at once. QOM twin: /machine level in
qemu/hw/misc/kp-stub-level.c. docs/soc.md "CC inputs left".
"""
from emu.soc.stubs.i2c import RETURN_1

READ = 0x400B654C       # (this, reg, u8 *out) -> 1 ok
READ_BURST = 0x400B7150  # (this, reg, u8 *buf, n) -> 1 ok
WRITE = 0x400B6350      # (this, reg, value) -> 1 ok
WHO_AM_I, STATUS, OUT_X = 0x0D, 0x00, 0x01
DEFAULT = "-707,-707,0"  # orientation 1 (landscape), roll 0, pitch 0: the sensor sits at 45 degrees in X/Y


def gravity(board) -> list[int]:
    """The level knob as X, Y, Z milli-g; a tuple or "X,Y,Z" text."""
    v = board.get("level", DEFAULT)
    return [int(x) for x in (v.split(",") if isinstance(v, str) else v)]


def registers(regs, board) -> bytearray:
    out = bytearray(regs)
    out[WHO_AM_I], out[STATUS] = 0x2A, 0x0F  # ZYXDR: new X, Y, Z
    for i, mg in enumerate(gravity(board)):
        counts = max(-2048, min(2047, round(mg * 1024 / 1000)))  # +-2 g: 1024 counts per g, 12 bits
        out[OUT_X + 2 * i:OUT_X + 2 * i + 2] = ((counts << 4) & 0xFFFF).to_bytes(2, "big")  # left-justified
    return out


def install(machine):
    if len(machine.cpus) < 2:
        return
    cc, regs = machine.cpus[1], bytearray(0x40)  # PULSE_SRC (0x22) stays 0: no tap event

    def read(cpu, n=1):
        reg = cpu.arg(1) & 0x3F
        machine.write(cpu.arg(2), bytes(registers(regs, machine.board)[reg:reg + n]).ljust(n, b"\0"))

    def write(cpu):
        regs[cpu.arg(1) & 0x3F] = cpu.arg(2) & 0xFF

    for addr, fn in ((READ, read), (READ_BURST, lambda cpu: read(cpu, cpu.arg(3))), (WRITE, write)):
        machine.write(addr, RETURN_1)
        cc.tap(addr, fn)
