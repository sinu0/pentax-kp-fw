"""JPEG codec (0x24138000) at function level: header analysis and decoding for JpegCodecService.

The GUI's JPEG backgrounds (A:\\Jpeg\\Menu.jpg ...) go through JpegCodecPipeService in two steps,
each started by programming the codec and finished by its interrupt (a 1 s alarm asserts in
JpegCodecService::AlarmHandler otherwise):

    AnalyzeMarker(this, _, param)   the codec parses the header: width, height, sampling
    Decode(this, param)             the codec writes the picture

param: +0 stream address, +4 luma plane, +8 chroma plane (Cb Cr interleaved), +0xc unused (0),
+0x10 stream size, halfwords +0x14 plane pitch (0 = the width), +0x16 width, +0x18 height (both
filled in from the analysis), bytes +0x1a sampling found, +0x20 sampling the caller wants.

Here both steps happen on the host when the firmware starts them, and the codec's interrupt
(GIC 68) follows 1 ms later. Its handler (0x406fbf40) reads the flags of interrupt factor
0x8000002f through three accessors of ImageInterruptDriver and JpegCodecService::OnInterrupt
(0x405085d4) reads the analysis result through two of the codec driver; those five are
replaced, so the registers need no model. Flag 0x8 = header analysed, 0x80000000 = decoding ended.

The picture is decoded by ImageMagick (`magick`) into the layout of the display's main layer
(frame.py): YCbCr 4:2:0, full range. Without `magick`, or when it fails, the planes are black
and the log says so.
`python -I emu/soc/stubs/jpeg.py` runs a self-check.
"""
import shutil
import struct
import subprocess

ANALYZE = 0x40508E30        # JpegCodecService::AnalyzeMarker(this, _, param)
DECODE = 0x4050904C         # JpegCodecService::Decode(this, param)
INT_ENABLE, INT_FLAGS, INT_CLEAR = 0x405F0CB0, 0x405F0CC4, 0x405F0CD8  # read 0x24138028; read and write 0x2413802c
GET_SIZE = 0x40395508       # (driver, int *width, int *height): 0x2413801c, 0x24138018
GET_SAMPLING = 0x403952A0   # 0x24138000 bits 0..2
IRQ = 68                    # ImageInterruptService hands it to JpegCodecService::OnInterrupt as factor 0x8000002f
ANALYZED, DECODED = 0x8, 0x80000000
ENABLE = 0x31F              # every flag the enable register can hold; the handler adds 0xc0000400 itself
# (inferred) Menu.jpg is 4:2:0, and the caller wants sampling 1 for the 4:2:0 display layer
SAMPLING_420, SAMPLING_OTHER = 1, 3
PARAM = struct.Struct("<4IIHHH")  # stream, luma, chroma, unused, size, pitch, width, height


def header(stream):
    """(width, height, 4:2:0?) from the frame header of a JPEG stream; None when there is none."""
    at = 2
    while at + 4 <= len(stream) and stream[at] == 0xFF:
        marker, length = stream[at + 1], int.from_bytes(stream[at + 2:at + 4], "big")
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):  # SOFn
            height, width, parts = struct.unpack_from(">HHB", stream, at + 5)
            factors = [stream[at + 11 + 3 * i] for i in range(parts)]
            return width, height, factors == [0x22, 0x11, 0x11]
        at += 2 + length
    return None


def planes(stream, width, height, pitch):
    """Luma and interleaved chroma planes of the picture, `pitch` bytes per row; None when it cannot be decoded."""
    exe = shutil.which("magick")
    if not exe:
        return None
    done = subprocess.run([exe, "jpeg:-", "-sampling-factor", "4:2:0", "-interlace", "plane", "-depth", "8", "yuv:-"],
                          input=stream, capture_output=True)
    cw, ch = (width + 1) // 2, (height + 1) // 2
    if done.returncode or len(done.stdout) != width * height + 2 * cw * ch:
        return None
    out = done.stdout
    luma, chroma = bytearray(pitch * height), bytearray(pitch * ch)
    cb, cr = width * height, width * height + cw * ch
    for row in range(height):
        luma[row * pitch:row * pitch + width] = out[row * width:(row + 1) * width]
    for row in range(ch):
        chroma[row * pitch:row * pitch + 2 * cw:2] = out[cb + row * cw:cb + (row + 1) * cw]
        chroma[row * pitch + 1:row * pitch + 2 * cw:2] = out[cr + row * cw:cr + (row + 1) * cw]
    return bytes(luma), bytes(chroma)


def install(machine):
    flags = [0]
    found = [0, 0, SAMPLING_OTHER]  # width, height, sampling of the stream analysed last

    def finish(flag):
        def interrupt():
            flags[0] |= flag
            machine.irq(IRQ)
        machine.at(1, interrupt)  # after the firmware has finished starting the codec

    def stream_of(param):
        stream, luma, chroma, _, size, pitch, _, _ = PARAM.unpack(machine.read(param, PARAM.size))
        return machine.read(stream, size), luma, chroma, pitch

    def analyze(cpu):
        info = header(stream_of(cpu.arg(2))[0])
        if info:
            found[:] = info[0], info[1], SAMPLING_420 if info[2] else SAMPLING_OTHER
            finish(ANALYZED)
        else:
            machine.add_log("jpeg: no frame header in the stream; the firmware's alarm will end the wait")

    def decode(cpu):
        stream, luma, chroma, pitch = stream_of(cpu.arg(1))
        width, height, is_420 = header(stream) or (found[0], found[1], False)
        pitch = pitch or width
        # shortcut: 4:2:0 output at the picture's own size only (all the GUI backgrounds); other samplings
        # and the scaler would need the caller's sampling byte and size honoured here
        decoded = is_420 and planes(stream, width, height, pitch)
        if not decoded:
            machine.add_log(f"jpeg: {width}x{height} picture not decoded (magick missing or failed, or not 4:2:0); black instead")
            decoded = bytes(pitch * height), bytes([0x80]) * (pitch * ((height + 1) // 2))
        machine.write(luma, decoded[0])
        machine.write(chroma, decoded[1])
        finish(DECODED)

    def clear(cpu):
        flags[0] &= ~cpu.arg(1)
        if not flags[0]:
            machine.irq(IRQ, 0)

    def get_size(cpu):
        machine.write(cpu.arg(1), struct.pack("<I", found[0]))
        machine.write(cpu.arg(2), struct.pack("<I", found[1]))

    dc = machine.cpus[0]
    dc.tap(ANALYZE, analyze)
    dc.tap(DECODE, decode)
    dc.stub(INT_ENABLE, ret=ENABLE)
    dc.stub(INT_FLAGS, lambda cpu: flags[0])
    dc.stub(INT_CLEAR, clear)
    dc.stub(GET_SIZE, get_size)
    dc.stub(GET_SAMPLING, lambda cpu: found[2])


def _selftest():
    """Header parsing on a hand-made stream; decoding of a grey 16x16 picture when magick is there."""
    sof = bytes.fromhex("ffd8 ffe00004aabb ffc00011 08 01e0 02d0 03 012200 021101 031101")
    assert header(sof) == (720, 480, True), header(sof)
    assert header(sof.replace(bytes.fromhex("012200"), bytes.fromhex("012100"))) == (720, 480, False)
    assert header(b"\xff\xd8\xff\xd9") is None
    exe = shutil.which("magick")
    if exe:
        grey = subprocess.run([exe, "-size", "16x16", "xc:gray50", "-type", "TrueColor", "-sampling-factor", "4:2:0", "jpeg:-"],
                              capture_output=True, check=True).stdout
        assert header(grey) == (16, 16, True), header(grey)
        luma, chroma = planes(grey, 16, 16, 32)
        assert len(luma) == 32 * 16 and len(chroma) == 32 * 8
        assert abs(luma[0] - 127) <= 2 and luma[16] == 0 and abs(chroma[0] - 128) <= 2 and abs(chroma[1] - 128) <= 2, (luma[:4], chroma[:4])
    print("jpeg selftest passed" + ("" if exe else " (magick missing: decoding not checked)"))


if __name__ == "__main__":
    _selftest()
