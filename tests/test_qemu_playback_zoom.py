"""Playback zoom on the QEMU `kp` machine: capture a photo, press `disp` (mode 190), turn the rear dial: mode 191 shows
a magnified window (the rectangle scaler of ResizePipeService, kp-stub-capture.c `zoom_convert`), more turns zoom
further (the picture changes each time), turning back leaves the zoom (mode 190, the picture of before) and the GUI
still answers: `disp` ends playback. Skips without a QEMU build or `magick`."""
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]

from emu.targets.qemu import QEMU, Session  # noqa: E402
from test_qemu_playback import boot  # noqa: E402


def main():
    if not QEMU.exists() or not shutil.which("magick"):
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        sd = Path(tmp) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf") as q:   # 1. capture a photo to the card
            boot(q)
            q.hold("sws")
            q.run(300)
            q.hold("swr")
            q.run(300)
            q.hold("swr", False)
            q.hold("sws", False)
            assert q.wait(r"New Mode Id 4$", 30_000), q.text()[-1500:]
            q.run(1500)
        assert len(list(sd.rglob("*.JPG"))) == 1, q.text()[-1500:]
        with Session(sdcard=sd, lens="kaf") as q:   # 2. playback, then the rear dial
            boot(q)
            at = len(q.log)
            q.press("disp", 200)
            assert q.wait(r"New Mode Id 190$", 5000, at), q.text()[-1500:]
            q.run(1500)
            frames = []   # (mode, LCD pixels, colours)

            def look(mode):
                q.run(2500)   # the zoom render takes a few frames
                _, _, pixels, colours = q.screendump(Path(tmp) / "z.png")
                frames.append((mode, pixels, colours))

            def turn(steps, mode=None):
                seen = len(q.log)
                q.qom_set("/machine/kp-keys", "turn-rd", steps)
                assert not mode or q.wait(rf"New Mode Id {mode}$", 8000, skip=seen), q.text()[-1500:]
                look(mode)

            look(190)
            turn(1, 191)    # x1.4
            turn(1)         # x2
            turn(-1)        # x1.4 again
            turn(-1, 190)   # leaves the zoom
            assert [f[0] for f in frames[:2]] == [190, 191]
            assert frames[1][2] > 5000 and frames[2][2] > 5000, "the zoomed picture is blank"
            assert len({frames[0][1], frames[1][1], frames[2][1]}) == 3, "zoom steps did not change the picture"
            assert frames[3][1] == frames[1][1], "back to the first zoom step shows another picture"
            assert frames[4][1] == frames[0][1], "leaving the zoom does not restore the picture"
            at = len(q.log)
            q.press("disp", 200)
            assert q.wait(r"New Mode Id 1$", 5000, at), q.text()[-1500:]   # the GUI still answers: leaves playback
    print("qemu playback zoom ok")


if __name__ == "__main__":
    main()
