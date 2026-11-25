"""Rectangle engine at 0x200D0000 at function level: fills and copies of 8-bit planes.

The firmware clears and copies picture planes with it (TransRectService::FillRect and CopyRect,
two channels) and waits for its interrupt. Here the rectangle is moved in host memory at the
point where TransRectService::TransRectProcess would write the engine's trigger, and the
interrupt is raised at once. The interrupt handler reads the engine's flags through three
accessors of ImageInterruptDriver; those are replaced, so the registers need no model.

Not covered: the X-DMAC driver (0x40a3fa10 copy, 0x40a3fb9c copy rectangle). In the DC image
only the debug commands SYS_dmacopy and SYS_dmacopyrect call it.
`python -I emu/soc/stubs/dma.py` runs a self-check.
"""
import struct

START = 0x40433DAC          # in TransRectService::TransRectProcess(this, channel, job), all set up, before the trigger write
INT_ENABLE, INT_FLAGS, INT_CLEAR = 0x405F0DA0, 0x405F0DB0, 0x405F0DC0   # read 0x200d0004; read and write 0x200d0008
IRQ = 90                    # ImageInterruptService hands it to TransRectService::OnInterrupt as factor 0x80000032
DONE = (0x01, 0x10)         # flag of channel 0, channel 1
# job: type, source, destination, width, height, source pitch, destination pitch,
# source x, y, destination x, y, fill value. All in bytes; a rectangle starts at base + pitch * y + x.
JOB = struct.Struct("<B3xII9H")
COPY, FILL = (1, 6), 7      # types: 6 = copy with both addresses 16-byte aligned, 1 = any other copy, 7 = fill


def install(machine):
    flags = [0]

    def start(cpu):
        job, channel = cpu.reg("r4"), cpu.reg("r6")
        kind, src, dst, width, height, spitch, dpitch, sx, sy, dx, dy, value = JOB.unpack(machine.read(job, JOB.size))
        if kind not in (*COPY, FILL):
            machine.add_log(f"dma: rectangle job type {kind} is not modelled, nothing moved")
            height = 0
        for row in range(height):
            data = bytes([value & 0xFF]) * width if kind == FILL else machine.read(src + spitch * (sy + row) + sx, width)
            machine.write(dst + dpitch * (dy + row) + dx, data)
        flags[0] |= DONE[bool(channel)]
        machine.irq(IRQ)

    def clear(cpu):
        flags[0] &= ~cpu.arg(1)
        if not flags[0]:
            machine.irq(IRQ, 0)

    dc = machine.cpus[0]
    dc.tap(START, start)
    dc.stub(INT_ENABLE, ret=sum(DONE))
    dc.stub(INT_FLAGS, lambda cpu: flags[0])
    dc.stub(INT_CLEAR, clear)


def _selftest():
    """A fill and a copy on a fake machine: 2x2 rectangles in 4-byte-wide planes."""
    class Fake:  # machine and cpu in one
        ram = bytearray(0x80)
        irqs, hooks, regs = [], {}, {}

        def read(self, addr, n):
            return bytes(self.ram[addr:addr + n])

        def write(self, addr, data):
            self.ram[addr:addr + len(data)] = data

        def irq(self, n, level=1):
            self.irqs.append((n, level))

        def tap(self, addr, fn):
            self.hooks[addr] = fn

        def stub(self, addr, fn=None, ret=0):
            self.hooks[addr] = fn or (lambda cpu: ret)

        def reg(self, name):
            return self.regs[name]

        def arg(self, i):
            return self.regs[f"r{i}"]

    m = Fake()
    m.cpus = [m]
    install(m)

    def run(channel, *job):
        m.write(0x60, JOB.pack(*job))
        m.regs = {"r4": 0x60, "r6": channel}
        m.hooks[START](m)
    run(0, FILL, 0, 0x00, 2, 2, 0, 4, 0, 0, 1, 1, 0x1AB)             # fill (1,1)..(2,2) of the plane at 0 with 0xab
    assert m.ram[:12] == bytes.fromhex("00000000 00abab00 00abab00"), m.ram[:12].hex()
    run(1, COPY[0], 0x00, 0x20, 2, 2, 4, 8, 1, 1, 3, 0, 0)           # copy it to (3,0) of an 8-wide plane at 0x20
    assert m.ram[0x20:0x30] == bytes.fromhex("000000abab000000 000000abab000000"), m.ram[0x20:0x30].hex()
    assert m.hooks[INT_FLAGS](m) == 0x11 and m.irqs == [(IRQ, 1), (IRQ, 1)]
    m.regs = {"r1": 0x01}
    m.hooks[INT_CLEAR](m)
    assert m.hooks[INT_FLAGS](m) == 0x10 and len(m.irqs) == 2       # channel 1 still pending: the line stays up
    m.regs = {"r1": 0x10}
    m.hooks[INT_CLEAR](m)
    assert m.hooks[INT_FLAGS](m) == 0 and m.irqs[-1] == (IRQ, 0)
    print("dma selftest passed")


if __name__ == "__main__":
    _selftest()
