"""lens=file:PHOTO: the lens ROM comes from MakerNote tag 0x207 of a Pentax JPEG (Exif built here, no camera photo needed)."""
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from emu.soc.devices.cc_keys import lens_arg, photo_lens_rom  # noqa: E402


def photo(rom, big):
    """Exif JPEG: TIFF header (8) + IFD0 (0x8769 -> 26) + Exif IFD (0x927C -> 44) + Pentax note, tag 0x207 at note+28."""
    e = ">" if big else "<"
    lens = bytes(16) + rom + bytes(128 - 16 - len(rom))
    entry = lambda tag, typ, cnt, off: struct.pack(e + "HHII", tag, typ, cnt, off)  # noqa: E731
    note = b"PENTAX \0" + (b"MM" if big else b"II") + struct.pack(e + "H", 1) + entry(0x207, 7, 128, 28) + bytes(4) + lens
    ifd0 = struct.pack(e + "H", 1) + entry(0x8769, 4, 1, 26) + bytes(4)
    exif = struct.pack(e + "H", 1) + entry(0x927C, 7, len(note), 44) + bytes(4)
    tiff = (b"MM\0*" if big else b"II*\0") + struct.pack(e + "I", 8) + ifd0 + exif + note
    return b"\xff\xd8\xff\xe1" + struct.pack(">H", len(tiff) + 8) + b"Exif\0\0" + tiff + b"\xff\xd9"


rom = bytes(range(0x40, 0x40 + 46))   # tag bytes 16..61
with tempfile.TemporaryDirectory() as tmp:
    p = Path(tmp) / "x.jpg"
    for big in (True, False):
        p.write_bytes(photo(rom, big))
        assert photo_lens_rom(p) == rom, big
    assert lens_arg(f"file:{p}") == "kaf:" + rom.hex() and lens_arg("ka") == "ka"
    from emu.soc.machine import Machine
    Machine(cores=2, board={"lens": f"file:{p}"})   # the Python emulator takes it as a KAF lens with that ROM
print("ok")
