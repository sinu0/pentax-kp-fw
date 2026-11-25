"""RX113 body microcontroller (the firmware calls it "CPU"), faked at the CpuCommunication boundary.

The DC talks to it over CSIO channel 2 with two handshake lines (MSHS out on PB5, SSHS in on
external interrupt 17). None of that wire traffic is modelled. Three firmware functions are
replaced instead:

    CpuHandShakeService::HandShake   the power-up handshake succeeds at once
    CpuCommunication::Transact       one packet exchange: request packet in, answer packet out
    CpuCommunication::IsSshsHigh     "the RX113 wants to talk": true while a message waits here

Protocol as the DC sees it (a packet is a command byte plus data):
- The DC sends a command; the RX113 answers with the same command and that command's payload
  (lengths: ANSWER_LEN). Commands 0x40..0x5f read an information block.
- The RX113 starts a message by raising SSHS. The interrupt makes `CpuSendMessageService` send
  the empty command 0x00, and the message comes back as its answer. After the handshake the
  RX113 sends power-on, version and switch information this way, in that order;
  `CpuStartupInformationService` waits 100 ms for each.
- Answer data is one index byte, then payload. A payload longer than one packet is split, and
  the firmware joins the parts by their index (0x403540f0).

Information blocks are `machine.rx113.info[command]` (bytearrays; all zero except as set in
`Rx113.__init__`). To change one while the firmware runs, edit it and call
`machine.rx113.send(command)`. Bits the DC itself reads:
- switch (0x41), byte 0 bit 7: card door closed. With the door open at start-up the firmware
  goes looking for an update file on the SD card.
- switch, byte 1 bits 4..7: copied to two SD bus switch ports.
- power-on (0x58): byte 0 bits 0..3 "dsp off factor", bit 4 "sd2 valid", bit 5 "sd1 valid",
  bit 6 "on interval"; byte 1 "power on factor". Only the bit layout is known, not the values.
The DC passes the switch block on to the CC unread (core command 0x2a00).

The main switch and the mode dial are not RX113 data: the CC scans them from its key matrix
(rows on GPIO port 7, columns read back through port 0; 0x400d3888, 0x400d3a28) into a
17-byte switch block and publishes it to the DC through shared memory 0x41300020.
- Main switch: byte 5 bit 7 (DC switch id 0x23, the shell's `SW_main`). It already reads ON (0)
  as the CC starts; set, the scheduler calls `TriggerShutDown(0)` right after the first GUI mode
  (0x404a89cc). Nothing to fake.
- Mode dial: byte 2 bits 0..3 (DC switch id 0xe, `SW_md`). The CC never reaches its matrix scan
  here (0x400d3a28), so it publishes its initial 0, which is no position, and the DC keeps 0xf ("none yet"):
  `PowerOnSwitch : 0` in the log, and `CaptureProcessService` waits its full 100 x 10 ms
  (0x4063d480) for the dial to equal mode information 0x36, which the DC sets from a valid dial.
  With `--cores 2` a tap on the CC just before it publishes (0x400d2ce0) sets the code from
  `--set dial=N`. The DC takes codes 1, 2, 3, 5..12, 14, 15 (0x403751a8); 0, 4 and 13 are no
  position. Which code is which position is not known. Observed: only code 2 sets mode
  information 1 to 1 (inferred: movie), so `dial=movie` is 2; `dial=still` is 1, the default
  and the position mode information 0x36 holds before the dial is read. Both start the same
  first GUI modes (`New Mode Id 259`, then 148).
With one core nothing scans the matrix and the DC never builds its switch information.

`--set rx113_log=1` logs every exchange as `#D->C` / `#C->D` lines.
"""
import struct

HANDSHAKE = 0x4041B48C     # CpuHandShakeService::HandShake(this) -> 0 ok, 1 / 2 timeout; result byte at this+0x2c
TRANSACT = 0x40378CC8      # CpuCommunication::Transact(this, Packet *request, Packet *answer) -> 0 ok; error at this+0x2c
IS_SSHS_HIGH = 0x4037922C  # CpuCommunication::IsSshsHigh(this)
SSHS_IRQ = 189             # GIC id of external interrupt 17
SSHS_RETRY_MS = 5          # the real line stays high until served; here the interrupt is pulsed again
# CpuCommunication+0x34 selects the packet size: 0 = byte by byte with a length byte, else fixed
# packets of this many bytes (command, data, checksum) by DMA.
PACKET_SIZE = (None, 0x10, 0x18, 0x20, 0x30)
MAX_DATA = 0xFE            # byte mode: the length byte

# Packet: +0 command byte, +4 data pointer, +8 data length
CMD_NULL = 0x00
CMD_STATE, CMD_SWITCH, CMD_APERTURE, CMD_VERSION = 0x40, 0x41, 0x47, 0x4E
CMD_DEBUG, CMD_TEMPERATURE, CMD_POWER_ON, CMD_GPS, CMD_GPS_LOG = 0x51, 0x53, 0x58, 0x5E, 0x5F
# Answer payload length by command (tables at 0x40aa80ca..0x40aa811d); a command not listed answers without payload.
ANSWER_LEN = {CMD_STATE: 3, CMD_SWITCH: 5, CMD_APERTURE: 4, CMD_VERSION: 10, CMD_DEBUG: 39, CMD_TEMPERATURE: 2,
              CMD_POWER_ON: 2, CMD_GPS: 39, CMD_GPS_LOG: 26, 0x72: 1, 0x73: 1, 0x74: 1, 0x7E: 5, 0x7F: 1, 0x88: 1}
STARTUP = (CMD_POWER_ON, CMD_VERSION, CMD_SWITCH)
SWITCH_DOOR_CLOSED = 0x80  # switch byte 0

CC_PUBLISH = 0x400D2CE0    # CC SwitchService, all update paths join here; r4 = this, block at [this+0x84]
DIAL = {"still": 1, "movie": 2}
DIAL_VALID = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 14, 15}


class Rx113:
    def __init__(self, machine):
        self.machine = machine
        self.info = {cmd: bytearray(n) for cmd, n in ANSWER_LEN.items()}
        self.info[CMD_SWITCH][0] = SWITCH_DOOR_CLOSED
        self.queue = []      # messages waiting for the DC to fetch them: (command, payload)
        self.parts = []      # rest of the message being sent: (command, index, data)
        self.timer = False   # an SSHS pulse is scheduled
        self.log = bool(machine.board.get("rx113_log"))

    def install(self, cpu):
        cpu.stub(HANDSHAKE, self.handshake)
        cpu.stub(TRANSACT, self.transact)
        cpu.stub(IS_SSHS_HIGH, lambda cpu: int(bool(self.queue or self.parts)))

    def send(self, cmd, payload=None):
        """Queue a message from the RX113 (default payload: the information block of that command)."""
        self.queue.append((cmd, bytes(self.info[cmd] if payload is None else payload)))
        self._schedule(1)

    def _schedule(self, ms):
        if not self.timer and (self.queue or self.parts):
            self.timer = True
            self.machine.at(ms, self._raise_sshs)

    def _raise_sshs(self):
        self.timer = False
        if self.queue or self.parts:
            self.machine.irq(SSHS_IRQ)  # a pulse; the handler asks IsSshsHigh and then sends the empty command
            self.machine.irq(SSHS_IRQ, 0)
            self._schedule(SSHS_RETRY_MS)

    def handshake(self, cpu):
        self.machine.write(cpu.arg(0) + 0x2C, b"\0")
        for cmd in STARTUP:
            self.send(cmd)
        return 0

    def transact(self, cpu):
        m = self.machine
        this, request, answer = cpu.arg(0), cpu.arg(1), cpu.arg(2)
        cmd = m.read(request, 1)[0]
        data, length = struct.unpack("<II", m.read(request + 4, 8))
        sent = m.read(data, length) if length else b""
        fixed = PACKET_SIZE[m.read(this + 0x34, 1)[0]]
        room = fixed - 3 if fixed else MAX_DATA - 1  # payload bytes per packet, after the index byte
        if cmd in self.info:
            self._split(cmd, bytes(self.info[cmd]), room, front=True)
        elif not self.parts and self.queue:
            self._split(*self.queue.pop(0), room)
        cmd_out, index, part = self.parts.pop(0) if self.parts else (CMD_NULL, 0, b"")
        body = bytes([index]) + part
        if fixed:
            body = body.ljust(fixed - 2, b"\0")
        m.write(answer, bytes([cmd_out]))
        m.write(m.r32(answer + 4), body)
        m.write(answer + 8, struct.pack("<I", len(body) if fixed or part else 0))
        m.write(this + 0x2C, struct.pack("<I", 0))
        if self.log:
            m.add_log(f"#D->C CMD={cmd:02x} PCK={length:02x} {sent.hex(' ')}".rstrip())
            m.add_log(f"#C->D CMD={cmd_out:02x} PCK={len(body):02x} {body.hex(' ')}")
        self._schedule(1)
        return 0

    def _split(self, cmd, payload, room, front=False):
        parts = [(cmd, i, payload[at:at + room]) for i, at in enumerate(range(0, max(len(payload), 1), room))]
        self.parts = parts + self.parts if front else self.parts + parts


def install(machine):
    machine.rx113 = Rx113(machine)
    machine.rx113.install(machine.cpus[0])
    if len(machine.cpus) > 1:
        name = str(machine.board.get("dial", "still"))
        dial = DIAL.get(name, int(name, 0) if name.isdigit() or name.startswith("0x") else None)
        if dial not in DIAL_VALID:
            raise SystemExit(f"--set dial={name}: not a dial position; use still, movie or one of {sorted(DIAL_VALID)}")

        def publish(cpu):
            block = machine.r32(cpu.reg("r4") + 0x84)
            machine.write(block + 2, bytes([machine.read(block + 2, 1)[0] & 0xF0 | dial]))

        machine.cpus[1].tap(CC_PUBLISH, publish)
