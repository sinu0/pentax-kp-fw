"""Movies on a nearly full card in QEMU (QOM /machine/kp-files free-kb): with 5 MB free the camera does not start a clip
("Memory card full"); a clip that runs out of room ends by itself with a complete file and no failed write (the firmware asks for the free space
again after each write and keeps room for GOPs of its worst case, 2 MB per half second at 1080p30, docs/bitrate.md).
Skips without a QEMU build or ffmpeg."""
import re
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_qemu_movie import check, closed, start  # noqa: E402

FILES = "/machine/kp-files"


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-movie-card-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)
            q.hold("movie")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(500)
            at = start(q)
            q.run(700)
            assert not closed(q, at)
            q.qom_set(FILES, "free-kb", 3 * 1024)
            t0 = q.guest_ms()
            while not closed(q, at):
                assert q.guest_ms() - t0 < 4000, "the clip did not end on a full card"
                q.run(100)
            ms = q.guest_ms() - t0
            q.run(1000)
            log = "\n".join(line for _, line in q.log[at:])
            left = q.qom_get(FILES, "free-kb")

            q.qom_set(FILES, "free-kb", 5 * 1024)
            at = len(q.log)
            q.press("swr", 150)
            q.run(2000)
            assert not any("h264: start:" in line for _, line in q.log[at:]), "a clip started on a full card"
        mov, = sd.rglob("*.MOV")
        n = check(mov, log)
    assert "the card is full" not in log, re.search(".*card is full.*", log)[0]
    assert 0 < left < 3 * 1024, left
    print(f"ok: the clip ended by itself {ms} ms after the card filled up: {n} frames, {left} KB left; no new clip with 5 MB free")


if __name__ == "__main__":
    main()
