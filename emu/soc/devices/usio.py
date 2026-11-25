"""USIO serial channels at 0x2C090000 + 0x10·ch (Milbeaut multi-function serial, `dd_uart.c`).

Channel 5 is the debug UART: what the firmware sends is printed (`--set uart=-`) or appended
to a file (`--set uart=FILE`), and `Usio.send(data)` queues bytes for it to receive (the shell).
Received bytes arrive one character time apart: RDR holds one byte, and the next one comes
BYTE_MS after RDR was read (the firmware's polled output reads RDR too, so a burst would be lost).
A channel in CSIO mode (SMR bits 7..5 = 2; channel 1 on the CC, to the DPU) is full duplex:
every byte it sends clocks in a 0 byte. Those bytes also count in the receive FIFO, read as
FBYTE2 (+0xf, the high byte of the halfword at +0xe): the CC's AF sensor link (channel 3,
AfSensorSio 0x4009bbd4) writes a whole command into the FIFO, then waits for FBYTE2 to
reach the reply length.

Byte registers per channel: +0 SMR mode, +1 SCR control, +2 ESCR, +3 SSR status, +4 RDR/TDR
(16 bit), +6 BGR baud, +0xc FCR0, +0xd FCR1 FIFO control, +0xe FBYTE1/FBYTE2 FIFO byte counts.
- SCR: bit 4 RIE, bit 3 TIE (receive / transmit interrupt enable), bit 1 RXE, bit 0 TXE.
- SSR: bit 2 RDRF (a byte to read), bit 1 TDRE (TDR empty), bit 0 TBI (transmitter idle).
- FCR1: bit 1 FTIE (FIFO transmit interrupt enable), bit 2 FDRQ (FIFO wants data).
A written byte occupies the transmitter until the next status read, or for one character time
at 115200 baud; then TDRE and TBI are set again and, with TIE or FTIE on, the TX interrupt is
raised (level, until disabled). Interrupt-driven output thus moves about one byte per quantum.
"""
from emu.soc.device import Device, ignore, reg

CHANNELS = 6         # dd_uart asserts ch < 6
BYTE_MS = 10 / 115.2  # (inferred) BGR 0x6cf at a 200 MHz bus clock = 115200 baud, 10 bits per character
UART = 5
AF_SENSOR = 3  # CC: AfSensorSio
IRQ = {UART: (206, 207)}  # channel -> (RX, TX) GIC ids, from the handlers at 0x40313194 / 0x4031319c
CSIO = 2
TIE, RIE, FTIE, FDRQ, RDRF, READY = 0x08, 0x10, 0x02, 0x04, 0x04, 0x03

# Log::Log_Prepare's return: from here on printf also goes to the UART and Log keeps every level
LOG_PREPARE_RET, LOG_STATE = 0x40742388, 0x41026540


class Usio(Device):
    name, base = "usio", 0x2C090000

    def __init__(self, machine):
        super().__init__(machine)
        self.ready = [True] * CHANNELS  # transmitter idle
        self.rx = [bytearray() for _ in range(CHANNELS)]  # bytes still on the line
        self.rdr = [None] * CHANNELS    # received byte waiting in RDR (RDRF), or None
        self.arriving = [False] * CHANNELS
        self.fifo_rx = [0] * CHANNELS   # CSIO: bytes clocked in and not yet read
        self.level = {}                 # GIC id -> level driven now
        self.tx = bytearray()           # everything the debug UART sent
        self.line = bytearray()
        out = machine.board.get("uart")
        self.out = None if out in (None, "") else "-" if out == "-" else open(str(out), "ab", buffering=0)
        if self.out:
            machine.cpus[0].tap(LOG_PREPARE_RET, self._log_to_uart)

    def _log_to_uart(self, cpu):
        self.machine.write(LOG_STATE + 0x2A, b"\1")
        self.machine.write(LOG_STATE + 0x25, b"\0")

    def send(self, data: bytes, ch=UART):
        """Queue bytes for channel ch to receive."""
        self.rx[ch] += data
        if self.rdr[ch] is None and not self.arriving[ch]:
            self._arrive(ch)

    def _arrive(self, ch):
        self.arriving[ch] = False
        if self.rx[ch] and self.rdr[ch] is None:
            self.rdr[ch] = self.rx[ch].pop(0)
            self._update(ch)

    # --- interrupt lines --------------------------------------------------------

    def _update(self, ch):
        if ch not in IRQ:
            return
        base = ch * 0x10
        scr = self.v[base + 1]
        rx = bool(scr & RIE and self.rdr[ch] is not None)
        tx = bool((scr & TIE or self.v[base + 0xD] & FTIE) and self.ready[ch])
        for n, level in zip(IRQ[ch], (rx, tx)):
            if self.level.get(n, False) != level:
                self.level[n] = level
                self.irq(n, int(level))

    def control(self, off, value):
        self.v[off] = value
        self._update(off >> 4)

    # --- data -------------------------------------------------------------------

    def status(self, off):
        ch = off >> 4
        value = self.v[off] & ~0x07 | (RDRF if self.rdr[ch] is not None else 0) | (READY if self.ready[ch] else 0)
        if not self.ready[ch]:  # shortcut: busy for one status read at most, so polled output does not spin
            self._sent(ch)
        return value

    def fifo(self, off):
        return self.v[off] & ~FDRQ | (FDRQ if self.ready[off >> 4] else 0)

    def receive(self, off):
        ch = off >> 4
        self.fifo_rx[ch] = max(self.fifo_rx[ch] - 1, 0)
        value, self.rdr[ch] = self.rdr[ch], None
        if value is None:
            return 0
        self._update(ch)
        if self.rx[ch] and not self.arriving[ch]:
            self.arriving[ch] = True
            self.at(BYTE_MS, lambda: self._arrive(ch))
        return value

    def transmit(self, off, value):
        ch = off >> 4
        self.ready[ch] = False
        self._update(ch)
        self.at(BYTE_MS, lambda: self._sent(ch))
        if self.v[ch * 0x10] >> 5 == CSIO or ch == AF_SENSOR:  # (inferred) ch3 runs clocked too; its SMR mode reads otherwise
            self.rdr[ch] = 0  # shortcut: no slave behind it; model one here when a driver needs real answers
            self.fifo_rx[ch] += 1
        if ch == UART:
            self._emit(value & 0xFF)

    def fifo_bytes(self, off):
        return self.fifo_rx[off >> 4] << 8

    def _sent(self, ch):
        self.ready[ch] = True
        self._update(ch)

    def _emit(self, byte):
        self.tx.append(byte)
        if self.out is None:
            return
        if self.out != "-":
            self.out.write(bytes([byte]))
        elif byte == 0x0A:
            print(f"{self.machine.now_ms:10.3f}  uart: {self.line.decode('latin-1').rstrip()}", flush=True)
            self.line.clear()
        elif byte != 0x0D:
            self.line.append(byte)

    REGS = []
    for ch in range(CHANNELS):  # a plain loop: a comprehension in a class body cannot see the handlers
        o = ch * 0x10
        REGS += [*reg(o + 0x0, f"SMR{ch}"), *reg(o + 0x1, f"SCR{ch}", write=control), *reg(o + 0x2, f"ESCR{ch}"),
                 *reg(o + 0x3, f"SSR{ch}", read=status, write=ignore), *reg(o + 0x4, f"DR{ch}", read=receive, write=transmit),
                 *reg(o + 0x6, f"BGR{ch}"), *reg(o + 0xC, f"FCR0_{ch}"), *reg(o + 0xD, f"FCR1_{ch}", read=fifo, write=control),
                 *reg(o + 0xE, f"FBYTE{ch}", read=fifo_bytes)]
    del ch, o
