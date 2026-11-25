"""M6 acceptance: a shutter press writes a valid 6016x4000 Exif JPEG to the emulated SD card (~15 s wall)."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc import keys
from emu.soc.machine import Machine
from emu.soc.stubs import jpeg

with tempfile.TemporaryDirectory() as tmp:
    sd = Path(tmp) / "sd"
    png = Path(tmp) / "frame.png"
    m = Machine(cores=2, board={
        "sdcard": str(sd),
        "png": str(png),
    })
    reason = m.run(ms=3000, until=r"New Mode Id 1$")  # the GUI is up; the key script's clock starts here
    assert not reason.startswith("fault"), reason
    keys.run(m, "wait 300; +sws; +swr; wait 300; -swr; -sws")
    # Wait until instant review (mode 4) has been entered and the file written
    if not any("IMGP0001.JPG" in l for l in m.log):
        reason = m.run(ms=2500, until=r"files: open C:\\DCIM\\.*IMGP0001\.JPG")
        assert not reason.startswith("fault"), reason
        m.run(ms=300)  # finish writing and closing the file + instant review frame

    jpgs = sorted(sd.rglob("*.JPG"))
    assert len(jpgs) == 1 and jpgs[0].name == "IMGP0001.JPG", jpgs
    data = jpgs[0].read_bytes()
    assert data[:4] == b"\xff\xd8\xff\xe1" and data[-2:] == b"\xff\xd9", (len(data), data[:4].hex(), data[-4:].hex())
    assert b"PENTAX KP" in data[:4096], "missing Exif model"
    assert b"PENTAX \x00" in data[:65536], "missing Pentax APP7 preview/makernote"
    # Scan past APP1/APP7 to verify the SOF0 frame header
    at = 2
    sof = None
    while at + 4 <= len(data) and data[at] == 0xFF:
        marker, ln = data[at + 1], int.from_bytes(data[at + 2:at + 4], "big")
        if marker == 0xC0:
            sof = jpeg.header(b"\xff\xd8" + data[at:at + 2 + ln])
            break
        at += 2 + ln
    assert sof and sof[:2] == (6016, 4000), sof
    assert any("New Mode Id 4" in l for l in m.log), "instant review mode 4 not entered"
    assert png.is_file() and png.stat().st_size > 0, "no frame written"
    print(f"soc capture ok: {jpgs[0].relative_to(sd)} ({len(data)} bytes, {sof[0]}x{sof[1]})")
