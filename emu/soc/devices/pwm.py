"""Four PWM channels at 0x2C012000 + 0x400·n (`PwmDriver::Create`). Plain storage."""
from emu.soc.device import Device, reg


class Pwm(Device):
    name, base = "pwm", 0x2C012000
    REGS = [row for n in range(4) for row in reg(0x400 * n, f"CH{n}_R", count=0x20)]
