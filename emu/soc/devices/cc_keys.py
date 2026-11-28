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

   Mode dial: `--set dial=P|Sv|Tv|Av|TAv|M|B|AUTO|U1..U5|N` (default P). The dial has no movie position:
   movie is the `movie` lever key, and the firmware itself labels code 2 "USER 1".
   The DC takes codes 1, 2, 3, 5..12, 14, 15 (0x403751a8); 0, 4 and 13 are no position, and without
   one `CaptureProcessService` waits 100 x 10 ms (0x4063d480) for the dial to equal mode information
   0x36. All 13 positions were checked on the status screen. Without a lens on A (`lens=none`) the
   firmware shows Av for P, Sv, Tv, TAv and AUTO, as the camera does with the aperture ring off A.
2. Port 1 of the same chip: bit 0 switch id 0x15, bit 1 id 0x19, bit 2 usb (debounced over 12
   scans), bit 3 xvavset, bit 5 green.
   Port 25, bits 0..4 (0x400bad54, 0x4002dd50): the K-mount lens contacts (`--set lens=none|ka|kaf|file:PHOTO`; a photo's MakerNote tag 0x207 gives the KAF ROM).
   - `none` (default): port 25 = 0x17 (bit 4 high = open / no lens, bit 3 low = non-digital).
   - `ka`: port 25 = 0x05 (bit 4 low = A-ring engaged, bit 3 low = non-digital; DC asks focal length
     at start-up in mode 120, then shows `P`).
   - `kaf`: port 25 = 0x0d (bit 4 low = A-ring, bit 3 high = KAF digital) plus `KAF_ROM_READ`
     (0x400bab20) stubbed with the firmware's own 16-byte KAF test ROM (0x400bb85c, f/1.4); boots
     straight to mode 1 showing `P` (or an aperture such as `F8.0` in Av/M/TAv/B).
   Ports 2 and 6 are read once each; they answer 0 as before.
3. The power monitor's switch levels, 0xD0004008 (the wake-up switches of pmon.py): bit 0 main
   switch (0 = on; off, the scheduler calls `TriggerShutDown(0)` right after the first GUI
   mode, 0x404a89cc), bit 1 sws (shutter half press; held at start-up it keeps the LCD off).
   Bits 2 and 3 are read by the same function (0x4003fac4, channels 2 and 1); what they are
   is not known.
4. SoC pins, read from gpio.py's `levels`: P0 bit 5 swr (shutter full press), PD bit 1 afstart,
   PD bit 0 flpop. The first two are the boot buttons of `boot_pins`.
5. Front and rear e-dials (`fd`, `rd`): SwitchService reads their signed click deltas via
   `EDIAL_READ` (0x400d4104, ch 0 = fd, ch 1 = rd) into switch block bytes 8 and 9. The 3rd
   (setting) dial (`sd`, byte 10) is a 14-step Gray-like code in matrix row 3 bits 0..3
   (0x400d252c / 0x400d24f0), and the smart function dial (`sfd`, 0..7) is row 2 bits 0..2.
   The 3rd dial sets the value of the function the smart function dial selects; positions seen on the
   screen: 0 Continuous Shooting (CH/CL), 1 Outdoor View Setting (C3), 2 HDR Capture, 3 AE Metering,
   4 Custom Image (C1), 5 AA Filter Simulator (C2), 6 and 7 none.

`machine.dev["cc_keys"].set(name, pressed)` changes one key; `set_dial`, `set_sfd` and `turn`
operate the dials at run time; emu/soc/keys.py is the front end.
The names are the DC shell's `SW_*` commands without the prefix.
"""
import struct
from pathlib import Path

from emu.soc.device import Device, reg

PORT_WRITE = 0x4002D60C  # CC: PortChip::Modify(this, port, clear mask, set mask)
PORT_BYTE = 0x4002C71C   # CC: in PortChip::Read, just after the byte arrived: r0 = byte, r5 = port
EDIAL_READ = 0x400D4104  # CC: (obj, ch) -> signed click delta for ch 0 (fd) / ch 1 (rd)
KAF_ROM_BYTES = 0x400BA864  # CC: (this, first, count) serial bytes into this+0xe4+first
KAF_ROM_READ = 0x400BAB20  # CC: read 19 bytes of KAF lens ROM into this+0xe4..0xf6
ROW_PORT, COLUMN_PORT, SWITCH_PORT, LENS_PORT = 7, 0, 1, 25
ROW_SHIFT = 2            # port 7 bits 2..5 select rows 0..3
P0, PD = 0x00, 0x34      # gpio PDR offsets

# Built-in Pentax KAF test ROM from CC FUN_400bb85c (16 bytes + 3 trailing zeros; valid f/1.4 KAF lens)
KAF_TEST_ROM = bytes([
    0x18, 0xD4, 0x2D, 0xB5, 0x86, 0x03, 0x4F, 0x41,
    0x51, 0x28, 0x89, 0x3C, 0x01, 0x11, 0xA6, 0xFB,
    0x00, 0x00, 0x00,
]) + bytes(27)   # 46 bytes: 19..45 zero, so byte 7 bit 5 stays clear and the CC never reads them
LENS_MODES = {"none": 0x17, "ka": 0x05, "kaf": 0x0D}
LENS_TAG, LENS_ROM_AT = 0x207, 16   # MakerNote LensInfo: the ROM starts at byte 16 (what the CC kept at this+0xe4)


def photo_lens_rom(path) -> bytes:
    """The 46 lens ROM bytes (0x00..0x2d) of a Pentax JPEG/PEF: MakerNote tag 0x207, bytes 16..61."""
    d = Path(path).read_bytes()
    if d[:2] == b"\xff\xd8":                       # JPEG: the Exif APP1 holds the TIFF block
        at = d.find(b"Exif\0\0") + 6
        if at < 6:
            raise SystemExit(f"{path}: no Exif block")
        d = d[at:]
    end = "<" if d[:2] == b"II" else ">"

    def ifd(off, base=0):                            # tag -> (type, count, value offset); offsets from base
        n = struct.unpack_from(end + "H", d, off)[0]
        for i in range(n):
            tag, typ, cnt = struct.unpack_from(end + "HHI", d, off + 2 + 12 * i)
            val = off + 2 + 12 * i + 8
            if cnt * {1: 1, 3: 2, 4: 4, 7: 1}.get(typ, 1) > 4:
                val = base + struct.unpack_from(end + "I", d, val)[0]
            yield tag, cnt, val

    exif = next((v for t, c, v in ifd(struct.unpack_from(end + "I", d, 4)[0]) if t == 0x8769), None)
    note = next((v for t, c, v in ifd(struct.unpack_from(end + "I", d, exif)[0]) if t == 0x927C), None) if exif else None
    if note is None or d[note:note + 8] != b"PENTAX \0":
        raise SystemExit(f"{path}: no Pentax MakerNote")
    # shortcut: type 3 notes only ("PENTAX \0" + II/MM + IFD at +10, offsets from the note start), not AOC, no Exif-less JPEG
    for t, c, v in ifd(note + 10, note):
        if t == LENS_TAG and c >= LENS_ROM_AT + 46:
            return d[v + LENS_ROM_AT:v + LENS_ROM_AT + 46]
    raise SystemExit(f"{path}: no lens ROM (MakerNote tag 0x207) in it")


def lens_arg(spec) -> str:
    """`file:PHOTO` as the QEMU kp-keys `lens` property takes it (`kaf:` + ROM hex); other models unchanged."""
    spec = str(spec)
    return "kaf:" + photo_lens_rom(spec[5:]).hex() if spec.startswith("file:") else spec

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
DIAL_POSITIONS = [
    ("P", 1), ("Sv", 5), ("Tv", 7), ("Av", 6), ("TAv", 14), ("M", 15), ("B", 12),
    ("AUTO", 3), ("U1", 2), ("U2", 10), ("U3", 11), ("U4", 9), ("U5", 8),
]
DIAL = {name: code for name, code in DIAL_POSITIONS}
_DIAL_BY_CODE = {code: name for name, code in DIAL_POSITIONS}
_DIAL_LOOKUP = {k.lower(): v for k, v in DIAL.items()}
DIAL_VALID = set(_DIAL_BY_CODE)
# 14-step cyclic code of the 3rd (setting) dial in row 3 bits 0..3 (inverse of CC FUN_400d252c)
SD_CODES = (0xF, 0xD, 0x9, 0xB, 0x3, 0x1, 0x5, 0x7, 0x6, 0x2, 0xA, 0x8, 0xC, 0xE)


def parse_dial(pos) -> int:
    """Resolve a mode-dial name (P, Av, M, U1..U5) or code number to its 4-bit code."""
    s = str(pos).strip()
    code = _DIAL_LOOKUP.get(s.lower())
    if code is None:
        try:
            code = int(s, 0)
        except ValueError:
            code = None
    if code not in DIAL_VALID:
        names = ", ".join(name for name, _ in DIAL_POSITIONS)
        raise SystemExit(f"dial {pos!r}: not a dial position; use {names} or one of {sorted(DIAL_VALID)}")
    return code


class CcKeys(Device):
    name, base = "cc_keys", 0xD0004000

    def __init__(self, machine):
        super().__init__(machine)
        dial = parse_dial(machine.board.get("dial", "P"))
        lens = lens_arg(machine.board.get("lens", "none"))
        rom = KAF_TEST_ROM
        if lens.startswith("kaf:"):
            lens, rom = "kaf", bytes.fromhex(lens[4:])
        lens = lens.lower()
        if lens not in LENS_MODES:
            raise SystemExit(f"--set lens={lens}: unknown lens model; use {', '.join(LENS_MODES)} or file:PHOTO")
        self.lens = lens
        # low nibble: a valid 3rd-dial code from the start; FUN_400d24f0 takes the first valid one as the rest
        # position (delta 0), so starting on code 0 (no position) lost the first turn
        self.row = [0xFF, 0xFF, 0xFF, dial << 4 | SD_CODES[0]]
        self.port = {SWITCH_PORT: 0xFF, LENS_PORT: LENS_MODES[lens]}
        self.wake = [0x0E]                        # main switch on
        self.selected = 0                         # port 7 as the CC last wrote it
        self._edial = [0, 0]                      # pending signed clicks for fd (0) and rd (1)
        self._sd_idx = 0                          # current index into SD_CODES
        if len(machine.cpus) > 1:
            cc = machine.cpus[1]
            cc.tap(PORT_WRITE, self._port_write)
            cc.tap(PORT_BYTE, self._port_byte)
            cc.stub(EDIAL_READ, self._edial_read)
            # shortcut: tag bytes 64..127 (the this+0x114 block, FUN_400ba5cc) are not served
            if lens == "kaf":
                rom = rom.ljust(46, b"\0")
                cc.stub(KAF_ROM_READ, lambda cpu: machine.write(cpu.arg(0) + 0xE4, rom[:19]))

                def rom_bytes(cpu):
                    first, count = cpu.arg(1) & 0xFF, cpu.arg(2) & 0xFFFF
                    machine.write(cpu.arg(0) + 0xE4 + first, rom[first:first + count])
                cc.stub(KAF_ROM_BYTES, rom_bytes)
        if machine.board.get("keys"):
            if len(machine.cpus) < 2:
                raise SystemExit("--set keys=...: nothing scans the keys with one core; add --cores 2")
            from emu.soc import keys
            keys.run(machine, str(machine.board["keys"]))

    @property
    def dial_name(self) -> str:
        return _DIAL_BY_CODE.get(self.row[3] >> 4, str(self.row[3] >> 4))

    @property
    def sfd_pos(self) -> int:
        return self.row[2] & 0x07

    def set(self, name, pressed=True):
        """Press or release a key of KEYS."""
        source, index, mask = KEYS[name]
        levels = {"row": self.row, "port": self.port, "wake": self.wake}.get(source) or self.machine.dev["gpio"].levels
        levels[index] = levels[index] & ~mask if pressed else levels[index] | mask

    def set_dial(self, pos):
        """Turn the mode dial to a named position (P, Av, Tv, M, ...) or valid 4-bit code."""
        code = parse_dial(pos)
        self.row[3] = (code << 4) | (self.row[3] & 0x0F)

    def set_sfd(self, pos: int):
        """Set the Smart Function Dial (row 2 bits 0..2, 0..7)."""
        if not (0 <= pos <= 7):
            raise SystemExit(f"sfd {pos}: expected 0..7")
        self.row[2] = (self.row[2] & ~0x07) | (pos & 0x07)

    def turn(self, dial: str, steps: int = 1):
        """Turn a rotary dial by `steps` clicks (positive or negative): 'fd', 'rd' or 'sd'."""
        if dial == "fd":
            self._edial[0] += steps
        elif dial == "rd":
            self._edial[1] += steps
        elif dial == "sd":
            # FUN_400d24f0 negates the index delta, so decreasing the index produces positive clicks
            self._sd_idx = (self._sd_idx - steps) % len(SD_CODES)
            self.row[3] = (self.row[3] & 0xF0) | SD_CODES[self._sd_idx]
        else:
            raise SystemExit(f"turn {dial!r}: expected 'fd', 'rd' or 'sd'")

    def _edial_read(self, cpu):
        ch = cpu.arg(1)
        if ch not in (0, 1):
            return 0
        delta = max(-127, min(127, self._edial[ch]))
        self._edial[ch] -= delta
        return delta & 0xFF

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
