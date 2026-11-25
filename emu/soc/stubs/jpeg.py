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

Encoding (a photo, capture.py) is one step: EncodeProcess(this, listener, param) programs the codec and
the same interrupt, flag 0x80000000, ends it; OnInterrupt then reads the code size from the driver.
param: +0 luma plane, +4 chroma plane (Cb Cr interleaved), +0xc stream buffer, halfwords +0x10 plane
pitch, +0x12 width, +0x14 height, +0x18 stream space, bytes +0x24 scale down?, +0x25 divisor (2, 4, 8),
+0x26 sampling (1 = 4:2:2, 2 = 4:2:0). `magick` encodes the planes the firmware filled; the stream it
writes is a baseline stream from SOI to EOI without a JFIF segment (the firmware drops the SOI and puts
its own Exif header in front); the codec's marker options are not looked at.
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
# Sampling codes used uniformly by GET_SAMPLING (0x403952a0), DecodeProcess (+0x1a/+0x20),
# EncodeProcess (+0x26), ConvertYCbCrResolution (+0) and FillRectIip (+0):
# 0 = 4:4:4, 1 = 4:2:2 (MCU 16x8: photos/previews), 2 = 4:2:0 (MCU 16x16: Menu.jpg, display layer), 3 = other.
SAMPLING_444, SAMPLING_422, SAMPLING_420, SAMPLING_OTHER = 0, 1, 2, 3
SAMPLINGS = {SAMPLING_422: "4:2:2", SAMPLING_420: "4:2:0"}
SAMPLING_CODES = {"4:4:4": SAMPLING_444, "4:2:2": SAMPLING_422, "4:2:0": SAMPLING_420}
SAMPLING_ROWS = {"4:2:2": 1, "4:2:0": 2}  # luma rows per chroma row
PARAM = struct.Struct("<4IIHHH")  # stream, luma, chroma, unused, size, pitch, width, height
PARAM_DST_SAMPLING = 0x20         # byte: 1 = 4:2:2, 2 = 4:2:0
ENCODE = 0x40508AC4         # JpegCodecService::EncodeProcess(this, listener, param)
GET_CODE_SIZE = 0x40395528  # codec driver: bytes of code written
ENCODE_PARAM = struct.Struct("<4I4HI")  # luma, chroma, unused, stream, pitch, width, height, unknown, stream space
ENCODE_OPTIONS = 0x24       # bytes: scale down?, divisor, sampling
# a scaled encode rounds the picture down to whole blocks first (EncodeProcess): divisor -> width, height step for 4:2:2
SCALE_STEPS = {2: (0x40, 0x10), 4: (0x40, 0x20), 8: (0x80, 0x40)}
QUALITIES = (92, 80, 60, 40)  # tried in turn until the code fits the stream buffer


def header(stream):
    """(width, height, sampling) from the frame header of a JPEG stream; None when there is none.
    sampling is '4:2:0', '4:2:2', '4:4:4', or None for other subsampling."""
    at = 2
    while at + 4 <= len(stream) and stream[at] == 0xFF:
        marker, length = stream[at + 1], int.from_bytes(stream[at + 2:at + 4], "big")
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):  # SOFn
            height, width, parts = struct.unpack_from(">HHB", stream, at + 5)
            factors = [stream[at + 11 + 3 * i] for i in range(parts)]
            sampling = {(0x22, 0x11, 0x11): "4:2:0", (0x21, 0x11, 0x11): "4:2:2", (0x11, 0x11, 0x11): "4:4:4"}.get(tuple(factors))
            return width, height, sampling
        at += 2 + length
    return None


def planes(stream, width, height, pitch, sampling="4:2:0", resize=False):
    """Luma and interleaved chroma planes of the picture, `pitch` bytes per row; None when it cannot be decoded."""
    exe = shutil.which("magick")
    if not exe or sampling not in SAMPLING_ROWS:
        return None
    cmd = [exe, "jpeg:-"]
    if resize:
        cmd += ["-resize", f"{width}x{height}!"]
    cmd += ["-sampling-factor", sampling, "-interlace", "plane", "-depth", "8", "yuv:-"]
    done = subprocess.run(cmd, input=stream, capture_output=True)
    rows = SAMPLING_ROWS[sampling]
    cw, ch = (width + 1) // 2, (height + rows - 1) // rows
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


def pack(luma, chroma, width, height, pitch, sampling):
    """Planes as the firmware keeps them -> magick's planar yuv: Y, then Cb, then Cr."""
    cw, ch = width // 2, height // SAMPLING_ROWS[sampling]
    yuv = bytearray()
    for row in range(height):
        yuv += luma[row * pitch:row * pitch + width]
    for first in (0, 1):
        for row in range(ch):
            yuv += chroma[row * pitch + first:row * pitch + 2 * cw:2]
    return ["-size", f"{width}x{height}", "-depth", "8", "-sampling-factor", sampling, "-interlace", "plane", "yuv:-"], bytes(yuv)


def planes_from(source, width, height, pitch, sampling="4:2:2", data=None):
    """Luma and interleaved chroma planes of a picture stretched to width x height; None on failure.
    source: magick input arguments, a file name or what pack() returns with its `data`."""
    exe = shutil.which("magick")
    done = exe and subprocess.run([exe, *source, "-auto-orient", "-resize", f"{width}x{height}!", "-colorspace", "sRGB",
                                   "-sampling-factor", sampling, "-interlace", "plane", "-depth", "8", "yuv:-"],
                                  input=data, capture_output=True)
    cw, ch = width // 2, height // SAMPLING_ROWS[sampling]
    if not done or done.returncode or len(done.stdout) != width * height + 2 * cw * ch:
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


def encode_planes(luma, chroma, width, height, pitch, sampling, out_size, quality):
    """Baseline JPEG stream (SOI, tables, frame, scan, EOI) of a picture given as planes, scaled to out_size; None on failure."""
    exe = shutil.which("magick")
    if not exe:
        return None
    source, data = pack(luma, chroma, width, height, pitch, sampling)
    done = subprocess.run([exe, *source, "-resize", "%dx%d!" % out_size, "-sampling-factor", sampling, "-interlace", "none",
                           "-quality", str(quality), "jpeg:-"], input=data, capture_output=True)
    out = done.stdout
    if done.returncode or out[:2] != b"\xff\xd8":
        return None
    if out[2:4] == b"\xff\xe0":  # the codec writes no JFIF segment: the firmware puts its Exif one after the SOI
        out = out[:2] + out[4 + int.from_bytes(out[4:6], "big"):]
    return out


def install(machine):
    flags = [0]
    code_size = [0]
    found = [0, 0, SAMPLING_OTHER]  # width, height, sampling of the stream analysed last

    def finish(flag):
        def interrupt():
            flags[0] |= flag
            machine.irq(IRQ)
        machine.at(1, interrupt)  # after the firmware has finished starting the codec

    def stream_of(param):
        stream, luma, chroma, _, size, pitch, dst_w, dst_h = PARAM.unpack(machine.read(param, PARAM.size))
        return machine.read(stream, size), luma, chroma, pitch, dst_w, dst_h

    def analyze(cpu):
        code_size[0] = 0  # what the unmodelled register read before there was an encoder
        info = header(stream_of(cpu.arg(2))[0])
        if info:
            found[:] = info[0], info[1], SAMPLING_CODES.get(info[2], SAMPLING_OTHER)
            finish(ANALYZED)
        else:
            machine.add_log("jpeg: no frame header in the stream; the firmware's alarm will end the wait")

    def decode(cpu):
        code_size[0] = 0
        param = cpu.arg(1)
        stream, luma, chroma, pitch, dst_w, dst_h = stream_of(param)
        src_w, src_h, src_samp = header(stream) or (found[0], found[1], SAMPLINGS.get(found[2]))
        dst_code = machine.read(param + PARAM_DST_SAMPLING, 1)[0]
        sampling = SAMPLINGS.get(dst_code) or src_samp or "4:2:0"
        width, height = dst_w or src_w, dst_h or src_h
        pitch = pitch or width
        resize = (width, height) != (src_w, src_h)
        decoded = planes(stream, width, height, pitch, sampling=sampling, resize=resize)
        if not decoded:
            rows = SAMPLING_ROWS.get(sampling, 2)
            machine.add_log(f"jpeg: {width}x{height} {sampling} picture not decoded (magick missing or failed); black instead")
            decoded = bytes(pitch * height), bytes([0x80]) * (pitch * ((height + rows - 1) // rows))
        machine.write(luma, decoded[0])
        machine.write(chroma, decoded[1])
        finish(DECODED)

    def encode(cpu):
        param = cpu.arg(2)
        luma, chroma, _, stream, pitch, width, height, _, space = ENCODE_PARAM.unpack(machine.read(param, ENCODE_PARAM.size))
        scaled, divisor, code = machine.read(param + ENCODE_OPTIONS, 3)
        sampling = SAMPLINGS.get(code)
        rows = SAMPLING_ROWS.get(sampling, 1)
        out = width, height
        if scaled and divisor in SCALE_STEPS:
            step_w, step_h = SCALE_STEPS[divisor]
            width, height = width // step_w * step_w, height // (step_h * rows) * step_h * rows
            out = width // divisor, height // divisor
        data = None
        for quality in QUALITIES if sampling else ():
            data = encode_planes(machine.read(luma, pitch * height), machine.read(chroma, pitch * (height // rows)),
                                 width, height, pitch, sampling, out, quality)
            if data is None or len(data) <= space:
                break
        if data is None or len(data) > space:
            machine.add_log(f"jpeg: {width}x{height} picture not encoded (magick missing or failed, sampling code {code}, "
                            f"or over {space} bytes); the firmware gets an empty stream")
            data = b""
        machine.write(stream, data)
        code_size[0] = len(data)
        machine.add_log(f"jpeg: encoded {width}x{height} {sampling} at 0x{luma:08x} -> {out[0]}x{out[1]}, {len(data)} bytes")
        finish(DECODED)  # the same flag ends an encode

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
    dc.tap(ENCODE, encode)
    dc.stub(GET_CODE_SIZE, lambda cpu: code_size[0])
    dc.stub(INT_ENABLE, ret=ENABLE)
    dc.stub(INT_FLAGS, lambda cpu: flags[0])
    dc.stub(INT_CLEAR, clear)
    dc.stub(GET_SIZE, get_size)
    dc.stub(GET_SAMPLING, lambda cpu: found[2])


def _selftest():
    """Header parsing on a hand-made stream; decoding of a grey 16x16 picture when magick is there."""
    sof = bytes.fromhex("ffd8 ffe00004aabb ffc00011 08 01e0 02d0 03 012200 021101 031101")
    assert header(sof) == (720, 480, "4:2:0"), header(sof)
    assert header(sof.replace(bytes.fromhex("012200"), bytes.fromhex("012100"))) == (720, 480, "4:2:2")
    assert header(sof.replace(bytes.fromhex("012200"), bytes.fromhex("011100"))) == (720, 480, "4:4:4")
    assert header(b"\xff\xd8\xff\xd9") is None
    exe = shutil.which("magick")
    if exe:
        for samp, rows in (("4:2:0", 2), ("4:2:2", 1)):
            grey = subprocess.run([exe, "-size", "16x16", "xc:gray50", "-type", "TrueColor", "-sampling-factor", samp, "jpeg:-"],
                                  capture_output=True, check=True).stdout
            assert header(grey) == (16, 16, samp), header(grey)
            luma, chroma = planes(grey, 16, 16, 32, sampling=samp)
            assert len(luma) == 32 * 16 and len(chroma) == 32 * (16 // rows)
            assert abs(luma[0] - 127) <= 2 and luma[16] == 0 and abs(chroma[0] - 128) <= 2 and abs(chroma[1] - 128) <= 2, (luma[:4], chroma[:4])
        luma, chroma = planes_from(["xc:gray50"], 16, 8, 32)
        assert len(luma) == len(chroma) == 32 * 8 and abs(luma[0] - 127) <= 2 and luma[16] == 0 and abs(chroma[15] - 128) <= 2
        back = encode_planes(luma, chroma, 16, 8, 32, "4:2:2", (8, 4), 90)
        assert header(back)[:2] == (8, 4) and back[2:4] == b"\xff\xdb", (header(back), back[:4])
        small = planes_from(*pack(luma, chroma, 16, 8, 32, "4:2:2")[:1], 8, 4, 8, data=pack(luma, chroma, 16, 8, 32, "4:2:2")[1])
        assert small and len(small[0]) == 32 and abs(small[0][0] - 127) <= 2, small
    print("jpeg selftest passed" + ("" if exe else " (magick missing: decoding and encoding not checked)"))


if __name__ == "__main__":
    _selftest()
