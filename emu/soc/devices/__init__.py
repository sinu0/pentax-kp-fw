"""Device models: one file per device. Every `Device` subclass here that sets `base` is loaded
automatically (emu/soc/device.py); two devices that claim one register are an error."""

# ==== TEMPORARY (soc-plan C0 step 6): package A deletes everything below this line ============
# Values that end the boot's polls on devices package A owns, so the boot reaches the NAND before
# those device files exist. `Temp` is a fallback device: a row is used only while no real device
# claims its address, so adding gpio.py, mxic.py, sdhci.py ... replaces the rows one by one
# without a conflict. When all eight are covered, delete from the line above to the end.
from emu.soc.device import Device, ignore, reg


class Temp(Device):
    name, base, fallback = "TEMP", 0, True  # base 0: the row offsets are absolute addresses

    def follow(self, off):  # status bits that must follow the enable bit 0
        ack = {0x3F000000: 0x10100, 0x3600002C: 0x2}[off]
        return self.v[off] | ack if self.v[off] & 1 else self.v[off] & ~ack

    def pins(self, off):  # only the pins the boot decides on; every other GPIO input reads 0
        board = self.machine.board
        return {0xD0002000: board["boot_pins"] << 5,          # P0 bit 5: 0 with PD bit 1 = enter the SD Writer
                0xD0002034: board["boot_pins"] << 1,          # PD bit 1
                0xD0002028: board["board_ver"] & 3,           # PA1, PA0: board version bits 1, 0
                0xD000202C: (board["board_ver"] >> 2) << 3}[off]  # PB4, PB3: board version bits 3, 2

    REGS = [
        *reg(0xD0002000, "GPIO_PDR0", read=pins), *reg(0xD0002034, "GPIO_PDRD", read=pins),
        *reg(0xD0002028, "GPIO_PDRA", read=pins), *reg(0xD000202C, "GPIO_PDRB", read=pins),
        *reg(0x20010024, "MXIC_READY", reset=1, write=ignore),  # bit 0: configuration taken
        *reg(0x3F000000, "NANDGLUE_CTRL", read=follow),       # bits 16 and 8 follow bit 0
        *reg(0x36000024, "SDHCI_PRESENT", reset=0x000A0000, write=ignore),  # card state stable, no card
        *reg(0x3600002C, "SDHCI_CLOCK", read=follow),         # bit 1 (clock stable) follows bit 0
    ]
