"""Q4: live view on the QEMU `kp` machine. Flipping the
live lever raises the mirror (mode 2), live view runs steadily in mode 3 (no sensor-link, process-wait or frame-drop
errors), the LCD shows a picture, and the lever back leaves live view for mode 1. With a lavfi `testsrc` video as the
source the frames change from one to the next, and switching the source at run time (qom-set on /machine/kp-framesrc)
changes the picture. MTTCG QEMU_LIVEVIEW_RUNS times (default 2), once with -icount. Skips without a QEMU build or ffmpeg."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

FRAMESRC = "/machine/kp-framesrc"
ERRORS = r"SLVS-EC Training NG|WaitForProcess\(\) NG|Frame Drop by Process|VSYNC ERROR"


def clip(path, source):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", source, "-t", "2", str(path)], check=True)


def liveview(mode, tmp):
    tmp = Path(tmp)
    clip(tmp / "a.mp4", "testsrc=size=320x240:rate=30")
    clip(tmp / "b.mp4", "smptebars=size=320x240:rate=30")
    with Session(mode=mode) as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.qom_set(FRAMESRC, "source", str(tmp / "a.mp4"))
        q.run(1700)   # the CC scans keys from about 1.5 s of guest time
        q.hold("live")
        assert q.wait(r"New Mode Id 2$", 5000), q.text()[-1500:]
        assert q.wait(r"New Mode Id 3$", 15_000), q.text()[-1500:]   # about 3 s after mode 2
        q.run(1000)
        # the sensor VSYNC follows the SG the firmware programs: still LV is mode 6, sync 0xA, 758 x 1586 = 59.98 Hz
        ns = q.qom_get("/machine/kp-liveview", "vsync-ns")
        assert 16_600_000 < ns < 16_750_000, f"still LV VSYNC period {ns} ns, not ~60 Hz"
        shots = []
        for i in range(4):
            q.run(250)
            shots.append(q.screendump(tmp / f"lv{i}.png"))
        assert len({s[2] for s in shots}) > 1, "live view picture did not change"
        assert shots[-1][3] > 1000, f"{shots[-1][3]} colours in live view"
        q.qom_set(FRAMESRC, "source", str(tmp / "b.mp4"))
        q.run(1000)
        other = q.screendump(tmp / "lvb.png")
        assert other[2] != shots[-1][2], "switching the source did not change the picture"
        q.run(3000)   # steady: no errors for seconds after mode 3
        text = q.text()
        assert "liveview: filled" in text, "live-view buffers not filled"
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 8000, skip=len(q.log)), q.text()[-1500:]
    import re
    bad = re.findall(ERRORS, text)
    # under MTTCG each screendump holds QEMU's lock ~140 ms (8 VSYNCs at the KP's 60 Hz): a dropped frame per dump is the
    # measurement, not the model; icount stops the guest clock meanwhile, so it stays strict (decision #41)
    drops = bad.count("Frame Drop by Process")
    assert drops <= (0 if mode == "icount" else len(shots) + 1), bad[:5]
    assert not [b for b in bad if b != "Frame Drop by Process"], bad[:5]
    return len({s[2] for s in shots}), shots[-1][3]


def movie_banks(tmp):
    """Movie standby rotates ColorProcess Ch0 over the 4 YCC slots: the LV task writes the next bank into YWBANK
    0x20061210 bits 4-5 after each VSYNC, and the stub fills only that slot, so the 4 slots hold 4 different frames
    (all 4 got every frame before the write-unit model)."""
    import hashlib
    import re
    tmp = Path(tmp)
    clip(tmp / "m.mp4", "testsrc2=size=640x360:rate=60")
    with Session() as q:
        def xp(addr, n):
            out = q.qmp.hmp(f"xp /{n}wx {addr:#x}")
            return [int(v, 16) for line in out.splitlines() if ":" in line for v in re.findall(r"0x([0-9a-f]+)", line.split(":", 1)[1])]
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.qom_set(FRAMESRC, "source", str(tmp / "m.mp4"))
        q.run(1700)
        q.hold("movie")
        assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
        q.run(1000)
        banks, slots = set(), None
        for i in range(3):
            q.qmp.hmp("stop")
            bank = (xp(0x20061210, 1)[0] >> 4) & 3   # Ch0 start bank
            addrs = xp(0x20061240, 4)                # Ch0 bank addresses = the LV buffer manager's 4 slots
            hashes = []
            for k, a in enumerate(addrs):
                q.qmp.hmp(f'pmemsave {a:#x} {2000 * 1126} "{tmp / f"s{k}"}"')   # the slot's Y plane (2000x1126)
                hashes.append(hashlib.md5((tmp / f"s{k}").read_bytes()).hexdigest())
            q.qmp.hmp("cont")
            banks.add(bank)
            slots = slots or addrs
            assert addrs == slots and all(addrs), f"Ch0 bank addresses {addrs}"
            assert len(set(hashes)) == 4, f"movie LV slots not filled in turn: {hashes} (bank {bank})"
            q.run(150)
        assert len(banks) > 1, f"YWBANK Ch0 bank did not move: {banks}"
        assert "EnableOutputCh2" not in q.text(), "ColorProcessWriteUnit assert: YWCTL is not storage"
    return banks


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        print(f"movie LV: 4 different frames in the 4 Ch0 slots, YWBANK Ch0 banks seen {sorted(movie_banks(tmp))}")
    runs = int(os.environ.get("QEMU_LIVEVIEW_RUNS", 2))
    for mode in ["mttcg"] * runs + ["icount"]:
        with tempfile.TemporaryDirectory() as tmp:
            frames, colours = liveview(mode, tmp)
        print(f"{mode}: {frames} different frames of 4, {colours} colours")
    print(f"qemu liveview ok: {runs} MTTCG runs and 1 icount run")


if __name__ == "__main__":
    main()
