"""Movies on a nearly full card in QEMU (QOM /machine/kp-files free-kb): with 5 MB free the camera does not start a clip
("Memory card full"); a clip that runs out of room ends by itself with a complete file and no failed write (the firmware takes the free space at
the start, StoreUnitData 0x408e8e50 subtracts what each GOP really took, and room for a worst-case GOP, 2 MB at 1080p30,
must be left, docs/bitrate.md). The picture is noise, for the full bitrate.
Skips without a QEMU build or ffmpeg."""
import random
import re
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_qemu_movie import check, closed, start  # noqa: E402

FILES, FREE_KB = "/machine/kp-files", 10 * 1024


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-movie-card-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        noise = Path(td) / "noise.ppm"
        noise.write_bytes(b"P6\n640 480\n255\n" + random.Random(1).randbytes(640 * 480 * 3))
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)
            q.hold("movie")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.qom_set("/machine/kp-framesrc", "source", str(noise))
            q.qom_set(FILES, "free-kb", FREE_KB)
            q.run(1500)
            at = start(q)
            t0 = q.guest_ms()
            while not closed(q, at):
                assert q.guest_ms() - t0 < 8000, ("the clip did not end on a full card", q.qom_get(FILES, "free-kb"))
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
        n, size = check(mov, log, red=False), mov.stat().st_size
    assert "the card is full" not in log, re.search(".*card is full.*", log)[0]
    assert 0 < left < 5 * 1024 and left <= FREE_KB - size // 1024, (left, size)
    print(f"ok: the clip ended by itself after {ms} ms: {n} frames, {size >> 10} KB, {left} KB left; no new clip with 5 MB free")


if __name__ == "__main__":
    main()
