"""Power monitor at 0xD0004000 (battery-backed words; found by package E).

+0x04 bits 8..12: wake cause, logged as `power monitor : sw0 / sw1 / sw2 / rtc / other`
(bit 8 sw0, 9 sw1, 10 sw2, 12 rtc). Default sw1, which the firmware reports as PowerOnSwitch 2;
which switch is the main power switch is inferred. Override with `--set wake=<bit>`.
+0x0C low 16 bits: 0x3215 means the backup supply kept its contents; any other value makes the
firmware log `Battery is PlugIn!!` and reset the power mode.
"""
from emu.soc.device import Device, reg


class PowerMonitor(Device):
    name, base = "pmon", 0xD0004000

    def wake(self, off):
        return self.v[off] | 1 << int(self.machine.board.get("wake", 9))

    REGS = [*reg(0x04, "WAKE", read=wake), *reg(0x0C, "BACKUP", reset=0x3215)]
