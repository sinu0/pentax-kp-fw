"""Buttons, levers and dials as the CC reads them: the inputs of its SwitchService (0x400d2600..0x400d2ce0).

The CC builds the 17-byte switch block (rx113.py, emu/soc/keys.py) from four sources. Every
line is active low: a pressed key reads 0. `CcKeys` holds the levels of the first three; all
keys start released.

1. Key matrix, 4 rows x 8 columns, behind the CC's serial port chip: 28 byte registers ("ports")
   on CSIO channel 1, chip select P2 bit 5; a read sends the port number and clocks one byte in
   (0x4002c6bc), a write sends port | 0x80 and the byte (0x4002d60c). The scan (0x400d3a28)
   selects row r by setting bit 2 + r of port 7 (the other three row bits 0) and reads the
   columns from port 0. The chip itself is not modelled: a tap replaces the byte the CC received
   (PORT_BYTE), and a tap on the write function tracks the row selection.

       row 0   bit 0 ok, 1 info, 2 menu, 3 raw, 4 afmdsel, 5 afmode
       row 1   bit 0 left, 1 right, 2 up, 3 down
       row 2   bits 0..2 smart function dial position (6 counts as 7); bit 4 high: bit 5 = live,
               bit 6 = movie (the still / live view / movie lever; both high = still); bit 7 erase
       row 3   bits 4..7 mode dial code, not inverted; bits 0..3 a 4-bit dial code that the CC
               turns into the count of block byte 10

   Mode dial: `--set dial=still|movie|N`. The DC takes codes 1, 2, 3, 5..12, 14, 15 (0x403751a8);
   0, 4 and 13 are no position, and without one `CaptureProcessService` waits 100 x 10 ms
   (0x4063d480) for the dial to equal mode information 0x36. Which code is which position is
   not known. Observed: only code 2 sets mode information 1 to 1 (inferred: movie); `still`
   is 1, the default and the position mode information 0x36 holds before the dial is read.
2. Port 1 of the same chip: bit 0 switch id 0x15, bit 1 id 0x19, bit 2 usb (debounced over 12
   scans), bit 3 xvavset, bit 5 green.
   Port 25, bits 0..2 and 4 (0x400bae10): (inferred) the lens mount's information contacts. No
   lens is mounted, so they are open and read 1. Bit 4 low is switch id 0x16; all four read 0
   before this model, and the DC then asked for the focal length at start-up (mode 120, chosen
   at 0x404e0d10 through 0x4070ad04), as for a lens without data contacts.
   Ports 2 and 6 are read once each; they answer 0 as before.
3. The power monitor's switch levels, 0xD0004008 (the wake-up switches of pmon.py): bit 0 main
   switch (0 = on; off, the scheduler calls `TriggerShutDown(0)` right after the first GUI
   mode, 0x404a89cc), bit 1 sws (shutter half press; held at start-up it keeps the LCD off).
   Bits 2 and 3 are read by the same function (0x4003fac4, channels 2 and 1); what they are
   is not known.
4. SoC pins, read from gpio.py's `levels`: P0 bit 5 swr (shutter full press), PD bit 1 afstart,
   PD bit 0 flpop. The first two are the boot buttons of `boot_pins`.

`machine.dev["cc_keys"].set(name, pressed)` changes one key; emu/soc/keys.py is the front end.
The names are the DC shell's `SW_*` commands without the prefix.
"""
from emu.soc.device import Device, reg

PORT_WRITE = 0x4002D60C  # CC: PortChip::Modify(this, port, clear mask, set mask)
PORT_BYTE = 0x4002C71C   # CC: in PortChip::Read, just after the byte arrived: r0 = byte, r5 = port
ROW_PORT, COLUMN_PORT, SWITCH_PORT, LENS_PORT = 7, 0, 1, 25
ROW_SHIFT = 2            # port 7 bits 2..5 select rows 0..3
P0, PD = 0x00, 0x34      # gpio PDR offsets

# name -> (source, index, mask); sources: "row" matrix row, "port" chip port, "wake" 0xD0004008, "gpio" PDR offset
KEYS = {
    "ok": ("row", 0, 0x01), "info": ("row", 0, 0x02), "menu": ("row", 0, 0x04), "raw": ("row", 0, 0x08),
    "afmdsel": ("row", 0, 0x10), "afmode": ("row", 0, 0x20),
    "left": ("row", 1, 0x01), "right": ("row", 1, 0x02), "up": ("row", 1, 0x04), "down": ("row", 1, 0x08),
    "live": ("row", 2, 0x20), "movie": ("row", 2, 0x40), "erase": ("row", 2, 0x80),
    "usb": ("port", SWITCH_PORT, 0x04), "xvavset": ("port", SWITCH_PORT, 0x08), "green": ("port", SWITCH_PORT, 0x20),
    "main": ("wake", 0, 0x01), "sws": ("wake", 0, 0x02),
    "swr": ("gpio", P0, 0x20), "afstart": ("gpio", PD, 0x02), "aelock": ("gpio", PD, 0x02), "flpop": ("gpio", PD, 0x01),
}
DIAL = {"still": 1, "movie": 2}
DIAL_VALID = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 14, 15}


class CcKeys(Device):
    name, base = "cc_keys", 0xD0004000

    def __init__(self, machine):
        super().__init__(machine)
        name = str(machine.board.get("dial", "still"))
        dial = DIAL.get(name, int(name, 0) if name.isdigit() or name.startswith("0x") else None)
        if dial not in DIAL_VALID:
            raise SystemExit(f"--set dial={name}: not a dial position; use still, movie or one of {sorted(DIAL_VALID)}")
        self.row = [0xFF, 0xFF, 0xFF, dial << 4]  # low nibble 0: the code the CC has always seen here
        self.port = {SWITCH_PORT: 0xFF, LENS_PORT: 0x17}
        self.wake = [0x0E]                        # main switch on
        self.selected = 0                         # port 7 as the CC last wrote it
        if len(machine.cpus) > 1:
            cc = machine.cpus[1]
            cc.tap(PORT_WRITE, self._port_write)
            cc.tap(PORT_BYTE, self._port_byte)
        if machine.board.get("keys"):
            if len(machine.cpus) < 2:
                raise SystemExit("--set keys=...: nothing scans the keys with one core; add --cores 2")
            from emu.soc import keys
            keys.run(machine, str(machine.board["keys"]))

    def set(self, name, pressed=True):
        """Press or release a key of KEYS."""
        source, index, mask = KEYS[name]
        levels = {"row": self.row, "port": self.port, "wake": self.wake}.get(source) or self.machine.dev["gpio"].levels
        levels[index] = levels[index] & ~mask if pressed else levels[index] | mask

    def _port_write(self, cpu):
        if cpu.arg(1) == ROW_PORT:
            self.selected = self.selected & ~cpu.arg(2) | cpu.arg(3)

    def _port_byte(self, cpu):
        port = cpu.reg("r5")
        if port == COLUMN_PORT:
            value = 0xFF
            for r in range(4):  # two selected rows would short their columns together
                if self.selected >> ROW_SHIFT + r & 1:
                    value &= self.row[r]
            cpu.reg("r0", value)
        elif port in self.port:
            cpu.reg("r0", self.port[port])

    REGS = [*reg(0x08, "SWITCH", read=lambda self, off: self.wake[0])]
