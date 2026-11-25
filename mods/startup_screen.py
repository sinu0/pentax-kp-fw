r"""Replace the start-up screen A:\Jpeg\StartUp.jpg with mods/assets/startup.jpg.

The camera decodes it in hardware, which the emulator cannot run, so the file must look like
the original to the decoder: baseline, 720x480, 4:2:0, standard Huffman tables. Made with
  magick IN.png -resize 720x480! -type TrueColor -sampling-factor 4:2:0 -interlace none \
         -quality 90 -define jpeg:optimize-coding=false -strip startup.jpg
Size limit: 142955 bytes, the loader's buffer (docs/mods.md).
"""
from pathlib import Path

NAME = "A:\\Jpeg\\StartUp.jpg"
ASSET = Path(__file__).parent / "assets/startup.jpg"
SOF0, DHT, DRI, SOS = 0xC0, 0xC4, 0xDD, 0xDA

# JpegDecoder (fw 1.31)
CREATE = 0x408F0D60         # Create(this): allocates the file buffer and the 720x480 4:2:0 output buffer
LOAD = 0x408F1164           # LoadEncodedJpegData(this, index): reads file `index` of the path table; 0 = StartUp
POOL, POOL_ALLOC = 0x4073B104, 0x4073B14C  # heap pool getter; alloc(pool, size, 0, name)
EVENT_FLAG_CREATE = 0x40740E74
GET_FILE_SERVICE = 0x4073F0C0  # [+0x10] = file system object; vtable: +0x14 open, +0x18 close, +0x1c read, +0x28 size
BUFFER_PAD = 0x90           # Create adds this to the size literal; up to 16 bytes of it go to alignment


def segments(jpeg):
    """{marker: [payload, ...]} of the segments up to and including start-of-scan."""
    assert jpeg[:2] == b"\xff\xd8" and jpeg[-2:] == b"\xff\xd9", "not a complete JPEG file"
    found, at = {}, 2
    while SOS not in found:
        assert jpeg[at] == 0xFF, f"bad JPEG marker at {at}"
        size = int.from_bytes(jpeg[at + 2:at + 4], "big")
        found.setdefault(jpeg[at + 1], []).append(jpeg[at + 4:at + 2 + size])
        at += 2 + size
    return found


def apply(fw):
    new, old = segments(ASSET.read_bytes()), segments(fw.read(NAME))
    for marker, what in ((SOF0, "baseline 720x480 4:2:0 frame"), (DHT, "standard Huffman tables"), (SOS, "scan header")):
        assert new.get(marker) == old[marker], f"{ASSET.name}: {what} differs from the original StartUp.jpg"
    assert DRI not in new, f"{ASSET.name}: has restart markers, the original has none"
    fw.resource(NAME, ASSET)


def verify(emu):
    """The firmware's own loader reads the new file, whole, into the buffer it allocates."""
    jpeg = emu.fw.read(NAME)
    assert jpeg == ASSET.read_bytes()
    sizes = []

    def alloc(emu):
        sizes.append(emu.arg(1))
        return emu.alloc(emu.arg(1))

    def entry(fn):  # one slot of the fake file system's vtable
        addr = emu.alloc(4)
        emu.stub(addr, fn)
        return addr

    def open_(emu):
        assert emu.cstr(emu.arg(1)) == NAME, emu.cstr(emu.arg(1))
        emu.w32(emu.arg(3), 1)  # file handle
        return 1

    def size(emu):
        emu.w32(emu.arg(2), len(jpeg))
        return 1

    def read(emu):
        emu.write(emu.arg(2), jpeg[:emu.arg(3)])
        return 1

    files = emu.alloc(4)
    emu.w32(files, emu.alloc(0x40))
    for slot, fn in ((0x14, open_), (0x18, None), (0x1C, read), (0x28, size)):
        emu.w32(emu.r32(files) + slot, entry(fn or (lambda emu: 1)))
    service = emu.alloc(0x20)
    emu.w32(service + 0x10, files)
    emu.stub(GET_FILE_SERVICE, ret=service)
    emu.stub(POOL)
    emu.stub(POOL_ALLOC, alloc)
    emu.stub(EVENT_FLAG_CREATE)

    this = emu.alloc(0x40)
    emu.call(CREATE, this)
    emu.call(LOAD, this, 0)
    assert "Assertion failed" not in "".join(emu.out), emu.out
    assert len(jpeg) <= sizes[0] - BUFFER_PAD, f"{len(jpeg)} bytes overflow the loader's buffer"
    assert emu.r32(this + 0x18) == len(jpeg) and emu.read(emu.r32(this + 8), len(jpeg)) == jpeg
