"""Q4: playback on the QEMU `kp` machine (the scenario of test_soc_playback.py): capture a photo to the SD card, boot
again with that card and press `disp`: mode 190 shows the picture, 6016x4000 decoded and resized. MTTCG
QEMU_PLAYBACK_RUNS times (default 2), once with -icount. Skips without a QEMU build or `magick`."""
import os
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402


def boot(q):
    assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
    q.run(1700, turbo=True)   # the CC scans keys from about 1.5 s of guest time


def playback(mode, tmp):
    sd = Path(tmp) / "sd"
    sd.mkdir()
    with Session(sdcard=sd, mode=mode) as q:   # 1. capture a photo to the card
        boot(q)
        q.hold("sws")
        q.run(300)
        q.hold("swr")
        q.run(300)
        q.hold("swr", False)
        q.hold("sws", False)
        assert q.wait(r"New Mode Id 4$", 30_000), q.text()[-1500:]
        q.run(1500)
    jpgs = sorted(sd.rglob("*.JPG"))
    assert len(jpgs) == 1, (jpgs, q.text()[-1500:])
    with Session(sdcard=sd, mode=mode) as q:   # 2. boot with that card and press Playback
        boot(q)
        presses = q.press_until("disp", r"New Mode Id 190$")
        q.run(1500)
        text = q.text()
        w, h, _, colours = q.screendump(Path(tmp) / "pb.png")
    assert "IsSuccessDecodeJpeg" not in text, "JPEG decode failed in playback"
    assert "resized 6016x4000 (4:2:2)" in text, "full-res playback decode did not run"
    assert (w, h) == (720, 480) and colours > 5000, (w, h, colours)
    return jpgs[0].name, colours, presses


def main():
    if not QEMU.exists() or not shutil.which("magick"):
        print("skip")
        return
    runs = int(os.environ.get("QEMU_PLAYBACK_RUNS", 2))
    for mode in ["mttcg"] * runs + ["icount"]:
        with tempfile.TemporaryDirectory() as tmp:
            name, colours, presses = playback(mode, tmp)
        print(f"{mode}: mode 190 displayed {name} ({colours} colours){'' if presses == 1 else f', after {presses} disp presses'}")
    print(f"qemu playback ok: {runs} MTTCG runs and 1 icount run")


if __name__ == "__main__":
    main()
