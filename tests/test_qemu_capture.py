"""Q4: a shutter press on the QEMU `kp` machine writes a valid 6016x4000 Exif JPEG to the SD card and enters instant
review (mode 4); the scenario of test_soc_capture.py. MTTCG QEMU_CAPTURE_RUNS times (default 2), once with -icount.
Skips without a QEMU build or `magick`."""
import os
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.soc.stubs import jpeg  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402


def capture(mode, tmp):
    sd = Path(tmp) / "sd"
    sd.mkdir()
    with Session(sdcard=sd, mode=mode) as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]   # the GUI is up
        q.run(1700, turbo=True)                                        # the CC scans keys from about 1.5 s of guest time
        q.hold("sws")
        q.run(300)
        q.hold("swr")
        q.run(300)
        q.hold("swr", False)
        q.hold("sws", False)
        assert q.wait(r"New Mode Id 4$", 30_000), q.text()[-1500:]
        q.run(300)
        colours = q.screendump(Path(tmp) / "review.png")[3]          # the review picture (it goes away after a second or so)
        assert q.wait_jpeg(sd, 5_000), q.text()[-1500:]              # finish writing the file
        q.run(300)
        text = q.text()
    jpgs = sorted(sd.rglob("*.JPG"))
    assert len(jpgs) == 1 and jpgs[0].name == "IMGP0001.JPG", (jpgs, text[-1500:])
    data = jpgs[0].read_bytes()
    assert data[:4] == b"\xff\xd8\xff\xe1" and data[-2:] == b"\xff\xd9", (len(data), data[:4].hex(), data[-4:].hex())
    assert b"PENTAX KP" in data[:4096], "missing Exif model"
    assert b"PENTAX \x00" in data[:65536], "missing Pentax APP7 preview/makernote"
    at, sof = 2, None
    while at + 4 <= len(data) and data[at] == 0xFF:
        marker, ln = data[at + 1], int.from_bytes(data[at + 2:at + 4], "big")
        if marker == 0xC0:
            sof = jpeg.header(b"\xff\xd8" + data[at:at + 2 + ln])
            break
        at += 2 + ln
    assert sof and sof[:2] == (6016, 4000), sof
    assert colours > 1000, f"instant review frame has {colours} colours"
    return jpgs[0].name, len(data)


def main():
    if not QEMU.exists() or not shutil.which("magick"):
        print("skip")
        return
    runs = int(os.environ.get("QEMU_CAPTURE_RUNS", 2))
    for mode in ["mttcg"] * runs + ["icount"]:
        with tempfile.TemporaryDirectory() as tmp:
            name, size = capture(mode, tmp)
        print(f"{mode}: {name}, {size} bytes")
    print(f"qemu capture ok: {runs} MTTCG runs and 1 icount run")


if __name__ == "__main__":
    main()
