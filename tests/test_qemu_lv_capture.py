"""A shutter press from live view (mode 3, AF lens `kaf`) on the QEMU `kp` machine writes a valid 6016x4000 Exif JPEG to
the SD card, goes through instant review (mode 4) and comes back to live view with frames flowing; the live-view twin
of test_qemu_capture.py. The half press runs the firmware's contrast-AF search on the modelled AF values and lens drive
(the subject 400 pulses away); it must end in focus, as focus priority ignores the full press otherwise
(tests/test_qemu_lv_af.py). Skips without a QEMU build."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.soc.stubs import jpeg  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402


def sof(data):
    at = 2
    while at + 4 <= len(data) and data[at] == 0xFF:
        marker, ln = data[at + 1], int.from_bytes(data[at + 2:at + 4], "big")
        if marker == 0xC0:
            return jpeg.header(b"\xff\xd8" + data[at:at + 2 + ln])
        at += 2 + ln


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvcap-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:   # the CAF drive loop (50 us) starves under MTTCG on a busy host
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)                                     # the CC scans keys from about 1.5 s of guest time
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            q.qom_set("/machine/kp-af", "target", q.qom_get("/machine/kp-af", "pos") + 400)
            q.run(200)   # the subject moves before the half press, not in the same frame (test_qemu_lv_af.py)
            at, t0 = len(q.log), q.guest_ms()
            q.hold("sws")
            while not (done := [line for _, line in q.log[at:] if "liveview: contrast AF" in line]):   # not q.wait: `qemu: `
                assert q.guest_ms() - t0 < 10_000, f"no AF result\n{q.text()[-1500:]}"
                q.run(50)
            assert "in focus" in done[0] and "out of" not in done[0], done[0]
            af_ms = q.guest_ms() - t0
            q.hold("swr")
            q.run(300)
            q.hold("swr", False)
            q.hold("sws", False)
            assert q.wait(r"New Mode Id 4$", 15_000, at), f"no review\n{q.text()[-1500:]}"
            assert q.wait(r"New Mode Id 3$", 15_000, at), f"not back in live view\n{q.text()[-1500:]}"
            back = len(q.log)
            q.run(1500)                                                 # finish writing the file; frames again
            modes = [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"New Mode Id (\d+)$", line))]
            frames = sum("liveview: filled" in line for _, line in q.log[back:])
            text = q.text()
        jpgs = sorted(sd.rglob("*.JPG"))
        assert len(jpgs) == 1 and jpgs[0].name == "IMGP0001.JPG", (jpgs, text[-1500:])
        data = jpgs[0].read_bytes()
        assert data[:4] == b"\xff\xd8\xff\xe1" and data[-2:] == b"\xff\xd9", (len(data), data[:4].hex(), data[-4:].hex())
        assert b"PENTAX KP" in data[:4096], "missing Exif model"
        assert sof(data)[:2] == (6016, 4000), sof(data)
        assert modes[:3] == [259, 4, 3], modes
        assert frames, "no live-view frames after the return to mode 3"
        print(f"{done[0].removeprefix('qemu: ')} after {af_ms} guest ms; modes {modes}; {jpgs[0].name} {len(data)} bytes; "
              f"{frames} frame fills after the return")
    print("qemu lv capture ok")


if __name__ == "__main__":
    main()
