"""The movie menu's other sizes and rates in QEMU: 1080p25, 1080p24, 720p60 and 720p50, one clip each in one session, each
checked like test_qemu_movie.py's 1080p30 clip. The size and the rate are set in the camera's settings store (ids 0x1b0,
0x1b1, 0x1b2, docs/bitrate.md) while the lever is on stills. 1080i is not modelled (x264 has no field pictures)."""
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests.test_qemu_movie import check, record  # noqa: E402

STORE, FACTORY = 0x410844AC, 0x4105C808   # docs/sysparam.md: the shared store, the six services' copies
FLAT = 0x2D0                              # of the ids from 0x1ae on (0x40708b08)
# name: size setting, rate setting (4..0 = 60, 50, 30, 25, 24), then what the file must be; the key frame distance is the
# firmware's GetGopSize (0x408e71d8)
MODES = {"1080p25": (1, 1, (1920, 1080), "25/1", 12), "1080p24": (1, 0, (1920, 1080), "24000/1001", 12),
         "720p60": (2, 4, (1280, 720), "60000/1001", 15), "720p50": (2, 3, (1280, 720), "50/1", 12)}


def word(q, addr):
    return int(q.qmp.hmp(f"xp /1wx {addr:#x}").split(":")[1], 16)


def setting(q, sid, value):
    """Write one byte into the store and into every service's copy."""
    for base in [STORE] + [word(q, FACTORY + 4 * i) + 0x18 for i in range(1, 7)]:
        at = base + FLAT + sid - 0x1AE
        shift = 8 * (at & 3)
        new = word(q, at & ~3) & ~(0xFF << shift) | value << shift
        q.qom_set("/machine/kp-af", "poke", (at & ~3) << 32 | new)


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    names = sys.argv[1:] or list(MODES)
    logs = {}
    with tempfile.TemporaryDirectory(prefix="kp-movie-modes-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)
            for name in names:
                size, rate = MODES[name][:2]
                setting(q, 0x1B0, size)
                setting(q, 0x1B1 if size == 1 else 0x1B2, rate)
                at = len(q.log)
                q.hold("movie")
                assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
                q.run(500)
                logs[name] = record(q, 700)
                print(name, next(line for line in logs[name].splitlines() if "h264: start:" in line), flush=True)
                at = len(q.log)
                q.hold("movie", False)
                assert q.wait(r"New Mode Id 1$", 10_000, at), q.text()[-1500:]
                q.run(500)
        movs = sorted(sd.rglob("*.MOV"))
        assert len(movs) == len(names), movs
        for mov, name in zip(movs, names):
            size, rate, gop = MODES[name][2:]
            n = check(mov, logs[name], size, rate, gop)
            print(f"  ok  {name}: {n} frames")
    print("qemu movie modes ok:", ", ".join(names))


if __name__ == "__main__":
    main()
