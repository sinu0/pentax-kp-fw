"""RX113 body microcontroller (the firmware calls it "CPU"), faked at the CpuCommunication boundary.

The DC talks to it over CSIO channel 2 with two handshake lines (MSHS out on PB5, SSHS in on
external interrupt 17). None of that wire traffic is modelled. Three firmware functions are
replaced instead:

    CpuHandShakeService::HandShake   the power-up handshake succeeds at once if the DC calls it in time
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
- switch, byte 0 bits 2, 5, 6: the buttons disp, light and gps (DC switch ids 0x31..0x33),
  active low like the CC's keys. They idle released. disp is (inferred) the playback button:
  held at start-up it makes playback the GUI's first mode (pseudo mode 0x10b, resolved at
  0x4049cef4), which without pictures becomes the warning mode 6 with message 0x49.
- switch, byte 1 bits 4..7: copied to two SD bus switch ports.
- power-on (0x58): byte 0 bits 0..3 "dsp off factor", bit 4 "sd2 valid", bit 5 "sd1 valid",
  bit 6 "on interval"; byte 1 "power on factor". Only the bit layout is known, not the values.
The DC passes the switch block on to the CC unread (core command 0x2a00).

The keys, the main switch and the mode dial are not RX113 data: the CC reads them itself
(devices/cc_keys.py) into a 17-byte switch block and publishes it to the DC through shared
memory 0x41300020. Bytes 12..15 of that block are bytes 0..3 of the RX113 switch block; the
layout and the key names are in emu/soc/keys.py.

`--set rx113_log=1` logs every exchange as `#D->C` / `#C->D` lines.

Boot supervision (subcpu.bin, docs/rx113-boot.md). The model starts with the DSP powered at time 0.
The RX113 then wants DSP_TO_CPU_2 low within 2 s and DSP_TO_CPU_1 high within 10 s more; the DC does
both in HandShake (MTOS2 = PB7 low, MTOS = PB6 high). If HandShake comes later than 2 s or never, the
model logs the RX113's own lines ("HS Timeout, ...", "HS error, SD BOOT mode.") and `state` becomes
"sd_boot_hold": the RX113 drives no pin and keeps the DSP powered. The real one leaves that state only
when its P1.0 goes low and high again (then it resets itself and powers the DSP off); nothing here
drives P1.0, so the hold lasts. A HandShake after 12 s gets no answer (result 1).
"""
import struct

HANDSHAKE = 0x4041B48C     # CpuHandShakeService::HandShake(this) -> 0 ok, 1 / 2 timeout; result byte at this+0x2c
TRANSACT = 0x40378CC8      # CpuCommunication::Transact(this, Packet *request, Packet *answer) -> 0 ok; error at this+0x2c
IS_SSHS_HIGH = 0x4037922C  # CpuCommunication::IsSshsHigh(this)
SSHS_IRQ = 189             # GIC id of external interrupt 17
SSHS_RETRY_MS = 5
HS_DTOC2_MS, HS_DTOC1_MS = 2000, 10000  # RX113 0xfffe4687: wait DSP_TO_CPU_2 low, then DSP_TO_CPU_1 high          # the real line stays high until served; here the interrupt is pulsed again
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
SWITCH_BUTTONS = {"disp": 0x04, "light": 0x20, "gps": 0x40}  # switch byte 0, 0 = pressed


class Rx113:
    def __init__(self, machine):
        self.machine = machine
        self.info = {cmd: bytearray(n) for cmd, n in ANSWER_LEN.items()}
        self.info[CMD_SWITCH][0] = SWITCH_DOOR_CLOSED | sum(SWITCH_BUTTONS.values())
        self.queue = []      # messages waiting for the DC to fetch them: (command, payload)
        self.parts = []      # rest of the message being sent: (command, index, data)
        self.timer = False   # an SSHS pulse is scheduled
        self.log = bool(machine.board.get("rx113_log"))
        self.state = "handshake"  # -> "active" or "sd_boot_hold"
        self.dsp_power = True     # the model never powers the DSP off
        machine.at(HS_DTOC2_MS, self._dtoc2_timeout)

    def install(self, cpu):
        cpu.stub(HANDSHAKE, self.handshake)
        cpu.stub(TRANSACT, self.transact)
        cpu.stub(IS_SSHS_HIGH, lambda cpu: int(bool(self.queue or self.parts)))

    def send(self, cmd, payload=None):
        """Queue a message from the RX113 (default payload: the information block of that command)."""
        self.queue.append((cmd, bytes(self.info[cmd] if payload is None else payload)))
        self._schedule(1)

    def button(self, name, pressed=True):
        """Press or release one of SWITCH_BUTTONS and tell the DC."""
        info, mask = self.info[CMD_SWITCH], SWITCH_BUTTONS[name]
        info[0] = info[0] & ~mask if pressed else info[0] | mask
        self.send(CMD_SWITCH)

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
        if self.state == "handshake" and self.machine.now_ms > HS_DTOC2_MS:
            self._hs_error()  # too late: the RX113 still answers, but counts the handshake as failed
        elif self.state == "sd_boot_hold":  # after 12 s nobody answers on STOM
            self.machine.write(cpu.arg(0) + 0x2C, b"\1")
            return 1
        else:
            self.state = "active"
            for cmd in STARTUP:
                self.send(cmd)
        self.machine.write(cpu.arg(0) + 0x2C, b"\0")
        return 0

    def _rx_log(self, text):
        self.machine.add_log("rx113: " + text)

    def _dtoc2_timeout(self):
        if self.state == "handshake":
            self._rx_log("HS Timeout, waiting for DSP_TO_CPU_2 Low.")
            self.machine.at(HS_DTOC1_MS, lambda: self.state == "handshake" and self._hs_error())

    def _hs_error(self):
        self._rx_log("HS Timeout, waiting for DSP_TO_CPU_1 High.")
        self._rx_log("HS Timeout, waiting for DSP_TO_CPU_1 Low.")
        self._rx_log("HS error, SD BOOT mode.")
        self.state = "sd_boot_hold"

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
