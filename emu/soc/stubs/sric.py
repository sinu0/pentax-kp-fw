"""Shake-reduction IC ("SRIC", SAMBA-Z), faked at the SricCommunication boundary.

At start-up `SricCommunicationControlService` loads the IC's program from A:\\kb581s.bin over a
serial boot protocol, does a line handshake and then exchanges packets with the IC, the same
scheme as for the RX113 (rx113.py). Here the boot and the handshake succeed at once, and every
packet is answered with the empty command 0x00: the IC is present and has nothing to say.
The handshake has to succeed: without it the scheduler starts in `DspOnly` mode.

Do not answer with the command that was sent. The IC's commands have their own meaning; its
0x1f for example asks for the SR filter tables, and the firmware then sends them again, forever.

`--set sric_log=1` logs what the DC sends as `#D->S` lines.
"""
import struct

BOOT = 0x403673E0       # SricBootService::Boot(this) -> 0 ok
HANDSHAKE = 0x4037299C  # SricHandShakeService::HandShake(this) -> 0 ok
TRANSACT = 0x40365F50   # SricCommunication::SricSio(this, Packet *request, Packet *answer) -> 0 ok
CMD_NULL = 0x00


def transact(cpu):
    m = cpu.machine
    request, answer = cpu.arg(1), cpu.arg(2)
    m.write(answer, bytes([CMD_NULL]))        # Packet: +0 command, +4 data pointer, +8 length
    m.write(m.r32(answer + 4), b"\0")         # packet index 0
    m.write(answer + 8, struct.pack("<I", 0))
    if m.board.get("sric_log"):
        data, length = struct.unpack("<II", m.read(request + 4, 8))
        m.add_log(f"#D->S CMD={m.read(request, 1)[0]:02x} PCK={length:02x} {m.read(data, length).hex(' ') if length else ''}".rstrip())
    return 0


def install(machine):
    dc = machine.cpus[0]
    dc.stub(BOOT, ret=0)
    dc.stub(HANDSHAKE, ret=0)
    dc.stub(TRANSACT, transact)
