"""Keys, dials and the lens as the CC reads them: names, sources and codes shared by QEMU's kp-keys device
(qemu/hw/misc/kp-keys.c, the C model), `kpemu.py qemu view`, Studio and the tests.

Names are the DC shell's `SW_*` commands without the prefix. KEYS are what the CC reads, SWITCH_BUTTONS the three
buttons of the RX113 body microcontroller (its switch byte 0, 0 = pressed).

The inputs of the CC's SwitchService (0x400d2600..0x400d2ce0). The CC builds the 17-byte switch block (table below)
from these sources. Every line is active low: a pressed key reads 0; all keys start released except `main`.

1. Key matrix, 4 rows x 8 columns, behind the CC's serial port chip: 28 byte registers ("ports")
   on CSIO channel 1, chip select P2 bit 5; a read sends the port number and clocks one byte in
   (0x4002c6bc), a write sends port | 0x80 and the byte (0x4002d60c). The scan (0x400d3a28)
   selects row r by setting bit 2 + r of port 7 (the other three row bits 0) and reads the
   columns from port 0. The emulators do not model the chip: a hook replaces the byte the CC received
   (PortChip::Read 0x4002c71c), and a hook on the write function (0x4002d60c) tracks the row selection.

       row 0   bit 0 ok, 1 info, 2 menu, 3 raw, 4 afmdsel, 5 afmode
       row 1   bit 0 left, 1 right, 2 up, 3 down
       row 2   bits 0..2 smart function dial position (6 counts as 7); bit 4 high: bit 5 = live,
               bit 6 = movie (the still / live view / movie lever; both high = still); bit 7 erase
       row 3   bits 4..7 mode dial code, not inverted; bits 0..3 a 4-bit dial code that the CC
               turns into the count of block byte 10

   Mode dial: P|Sv|Tv|Av|TAv|M|B|AUTO|U1..U5|N (default P). The dial has no movie position:
   movie is the `movie` lever key, and the firmware itself labels code 2 "USER 1".
   The DC takes codes 1, 2, 3, 5..12, 14, 15 (0x403751a8); 0, 4 and 13 are no position, and without
   one `CaptureProcessService` waits 100 x 10 ms (0x4063d480) for the dial to equal mode information
   0x36. All 13 positions were checked on the status screen. Without a lens on A (`lens=none`) the
   firmware shows Av for P, Sv, Tv, TAv and AUTO, as the camera does with the aperture ring off A.
2. Port 1 of the same chip: bit 0 switch id 0x15, bit 1 id 0x19, bit 2 usb (debounced over 12
   scans), bit 3 xvavset, bit 5 green.
   Port 25, bits 0..4 (0x400bad54, 0x4002dd50): the K-mount lens contacts (`lens=none|ka|kaf|file:PHOTO`; a photo's MakerNote tag 0x207 gives the KAF ROM).
   - `none` (default): port 25 = 0x17 (bit 4 high = open / no lens, bit 3 low = non-digital).
   - `ka`: port 25 = 0x05 (bit 4 low = A-ring engaged, bit 3 low = non-digital; DC asks focal length
     at start-up in mode 120, then shows `P`).
   - `kaf`: port 25 = 0x0d (bit 4 low = A-ring, bit 3 high = KAF digital) plus `KAF_ROM_READ`
     (0x400bab20) stubbed with the firmware's own 16-byte KAF test ROM (0x400bb85c, f/1.4); boots
     straight to mode 1 showing `P` (or an aperture such as `F8.0` in Av/M/TAv/B).
   Ports 2 and 6 are read once each; they answer 0 as before.
3. The power monitor's switch levels, 0xD0004008 (the wake-up switches): bit 0 main
   switch (0 = on; off, the scheduler calls `TriggerShutDown(0)` right after the first GUI
   mode, 0x404a89cc), bit 1 sws (shutter half press; held at start-up it keeps the LCD off).
   Bits 2 and 3 are read by the same function (0x4003fac4, channels 2 and 1); what they are
   is not known.
4. SoC pins: P0 bit 5 swr (shutter full press), PD bit 1 afstart,
   PD bit 0 flpop. The first two are the boot buttons of `boot_pins`.
5. Front and rear e-dials (`fd`, `rd`): SwitchService reads their signed click deltas via
   `EDIAL_READ` (0x400d4104, ch 0 = fd, ch 1 = rd) into switch block bytes 8 and 9. The 3rd
   (setting) dial (`sd`, byte 10) is a 14-step Gray-like code in matrix row 3 bits 0..3
   (0x400d252c / 0x400d24f0), and the smart function dial (`sfd`, 0..7) is row 2 bits 0..2.
   The 3rd dial sets the value of the function the smart function dial selects; positions seen on the
   screen: 0 Continuous Shooting (CH/CL), 1 Outdoor View Setting (C3), 2 HDR Capture, 3 AE Metering,
   4 Custom Image (C1), 5 AA Filter Simulator (C2), 6 and 7 none.

The switch block (17 bytes, CC -> DC at 0x41300020) and the DC's switch ids. The table at
0x40AA74E0 (the CC has the same one at 0x40106994) gives byte and mask per id; a single-bit
switch is pressed while its bit is 0. Names from the `SW_*` commands (each calls 0x40a57538
with its id); `*` = can be pressed here; others: (source), or not traced.

    id byte/mask name       id byte/mask name        id byte/mask name
    00 0/01  ok *           0e 2/0f  md (dial code)  22 5/40  menu *
    01 0/02  left *         0f 2/10  aemode          23 5/80  main *
    02 0/04  right *        10 2/80  flpop *         24 6/40  (SWMRUP, mirror up)
    03 0/08  up *           13 3/04  iso             25 6/80  (SWMRDN, mirror down)
    04 0/10  down *         14 3/08  xvavset *       28 7/08  close
    05 0/20  info *         16 3/40  (lens contact)  29 7/10  turn
    06 0/80  live *         17 3/80  preview         2a 7/20  rise
    07 1/01  afareasel      1a 4/10  usb *           2c 8/ff  fd (front dial count)
    08 1/04  afmode *       1d 4/80  green *         2d 9/ff  rd (rear dial count)
    09 1/08  erase *        1e 5/01  afstart * (= aelock)
    0a 1/10  raw *          1f 5/02  swr * (full press)
    0b 1/20  afmdsel *      20 5/08  self            2f 11/f0 sfd (smart function dial)
    0c 1/40  lock           21 5/10  sws * (half press)
    0d 1/80  movie *
    RX113 switch bytes 0..3 = block bytes 12..15: 31 12/04 disp * (playback), 32 12/20 light *,
    33 12/40 gps *, 34 12/80 door (1 = closed).
"""
import struct
from pathlib import Path

SWITCH_PORT = 1          # chip port of usb, xvavset and green
P0, PD = 0x00, 0x34      # gpio PDR offsets

SWITCH_BUTTONS = {"disp": 0x04, "light": 0x20, "gps": 0x40}  # RX113 switch byte 0, 0 = pressed
LENS_MODES = {"none": 0x17, "ka": 0x05, "kaf": 0x0D}   # chip port 25 for each lens model
LENS_TAG, LENS_ROM_AT = 0x207, 16   # MakerNote LensInfo: the ROM starts at byte 16 (what the CC kept at this+0xe4)


def photo_lens_rom(path) -> bytes:
    """Lens ROM 0x00..0x2d (MakerNote tag 0x207 bytes 16..61) + the 64-byte lens page (bytes 64..127, the CC's this+0x114
    block from lens command 0xc0) of a Pentax JPEG/PEF: 110 bytes, as `kaf:HEX` takes them."""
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
        if t == LENS_TAG and c >= 128:
            return d[v + LENS_ROM_AT:v + LENS_ROM_AT + 46] + d[v + 64:v + 128]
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
NAMES = sorted({*KEYS, *SWITCH_BUTTONS})
ROTARY = ("fd", "rd", "sd")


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
