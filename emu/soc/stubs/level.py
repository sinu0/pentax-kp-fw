"""CC accelerometer (electronic level): an MMA8452Q at I2C 0x1C, faked above the bus as i2c.py does for the DC's chips.

`ElectronicLevelService` (CC) reads WHO_AM_I (0x0D, must be 0x2A), writes its set-up, then every main-loop tick
burst-reads STATUS + OUT_X/Y/Z (0x00, 7 bytes) and PULSE_SRC (0x22). With nothing behind the bus every byte read 0 and
the CC logged `Accelerometer Init Error.` every ~127 ms. Its three register functions are patched to
`mov r0, #1; bx lr` plus a tap over one register file: written registers read back, reads auto-increment.

Gravity knob: `--set level=X,Y,Z` (milli-g in the sensor's axes; default -707,-707,0: camera level, landscape, 1 g down). It is read
at every sample, so changing `machine.board["level"]` tilts the camera at once. QOM twin: /machine level in
qemu/hw/misc/kp-stub-level.c. docs/soc.md "CC inputs left".
"""
import math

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
    install_temp(machine)
    cc, regs = machine.cpus[1], bytearray(0x40)  # PULSE_SRC (0x22) stays 0: no tap event

    def read(cpu, n=1):
        reg = cpu.arg(1) & 0x3F
        machine.write(cpu.arg(2), bytes(registers(regs, machine.board)[reg:reg + n]).ljust(n, b"\0"))

    def write(cpu):
        regs[cpu.arg(1) & 0x3F] = cpu.arg(2) & 0xFF

    for addr, fn in ((READ, read), (READ_BURST, lambda cpu: read(cpu, cpu.arg(3))), (WRITE, write)):
        machine.write(addr, RETURN_1)
        cc.tap(addr, fn)


# Thermistors (docs/temperature.md): the CC's A/D conversions answer the `temp_c` knob (degrees C, default 25) with the inverse
# of the DC's formulas (studio/server/src/temp.rs `ad_to_c`); QOM twin: /machine temp-c in kp-stub-level.c.
ADC_READ = 0x40041FF8  # (adc, channel, bits) -> code
DPU_MUX = 0x4002D778   # (dpu, mux): the input mux of channel 3


def temp_code(c, channel, mux=0) -> int:
    """AD code (10 bit) of a thermistor at c degrees C: channel 4 formula C, channel 3 with mux 0/1 formula B, the rest A."""
    k = c + 273.15
    if channel == 4:
        r = math.exp(4250 / k - 14.254)
        x = 1024 * r / (0.2 + r)
    elif channel == 3 and mux != 2:
        x = 768 / (math.exp(4034 / k - 13.53) + 0.06912 + 0.75)
    else:
        r = math.exp(4100 / k - 13.751)
        x = 1024 * r / (0.44118 + r)
    return max(1, min(1023, round(x)))


def install_temp(machine):
    cc, mux = machine.cpus[1], [0]
    cc.tap(DPU_MUX, lambda cpu: mux.__setitem__(0, cpu.arg(1) & 3))
    # only the thermistor channels; the others (0x14, battery detect) read 0 as the unmodelled A/D gave before
    cc.stub(ADC_READ, lambda cpu: temp_code(float(machine.board.get("temp_c", 25)), cpu.arg(1), mux[0])
            if cpu.arg(1) in (0x12, 2, 3, 4) else 0)
