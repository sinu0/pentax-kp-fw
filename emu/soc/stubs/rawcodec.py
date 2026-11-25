"""RAW codec (0x200E0000) at function level: the Huffman stage of the icon decoder.

IconDecoder::HuffmanDecode sends the stream to the RAW codec pipe and waits for the hardware.
Here the Python model of the code (tools/icons.py, docs/icons.md) writes the pixels at once.
"""
from tools import icons

HUFFMAN_DECODE = 0x4099CC1C   # (this, stream, pixels out, stream length, [sp] = pixel count, [sp+4] = 0)


def huffman_decode(cpu):
    m = cpu.machine
    stream, out, length, count = (cpu.arg(i) for i in (1, 2, 3, 4))
    m.write(out, icons.huffman_decode(m.read(stream, length), count))


def install(machine):
    machine.cpus[0].stub(HUFFMAN_DECODE, huffman_decode)
