"""A full shutter press in movie standby (lever on movie, AF lens `kaf`) on the QEMU `kp` machine starts a recording:
the firmware gets past its REC preconditions into MovieService (SetupMovieMain, then BootH264Codec; the `h264:` taps of
kp-stub-h264.c), opens the .MOV on the card, and the camera stays alive (both cores run, the CC keeps sampling its
accelerometer). The precondition was the microphone monitor's last record DMA chunk (kp-stub-audio.c, GIC 147). The codec is not modelled:
BootH264Codec then waits for its boot interrupt (docs/movie-qemu-plan.md, "S1a results"), so StartH264Encode is not
reached yet. It runs twice: from a fresh boot, and with the lever moved from live view straight to movie, where the
firmware first shows ShootingGuideMode (GUI mode 2, a ~3 s guide; a full press ends it) and then movie standby (mode 3).
Skips without a QEMU build."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

ACC_SAMPLES = 0x400B78B8  # pointer to the CC's accelerometer sample counter (FUN_400b73cc): its main loop ticks
IDLE = "4041334c"   # the DC idle loop (both cores sit there when idle, docs/movie-qemu-plan.md S0)


def word(q, addr):
    return int(q.qmp.hmp(f"xp /1wx {addr:#x}").split(":")[1], 16)


def rec(after_lv):
    with tempfile.TemporaryDirectory(prefix="kp-movie-") as td:
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:   # the movie sequence counts frames; keep the order
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)                                     # the CC scans keys from about 1.5 s of guest time
            at = 0
            if after_lv:
                q.hold("live")
                assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
                q.run(1500)
                at = len(q.log)
                q.hold("live", False)
            q.hold("movie")
            if after_lv:
                assert q.wait(r"New Mode Id 2$", 20_000, at), q.text()[-1500:]   # the guide first
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            q.run(2000)
            at = len(q.log)
            q.hold("swr")
            q.run(500)
            q.hold("swr", False)
            for step in ("SetupMovieMain", "BootH264Codec"):            # `qemu: ` lines: not q.wait
                t0 = q.guest_ms()
                while not any(f"h264: MovieService::{step}" in line for _, line in q.log[at:]):
                    assert q.guest_ms() - t0 < 10_000, f"no {step}\n{q.text()[-1500:]}"
                    q.run(50)
            booted = word(q, word(q, ACC_SAMPLES))
            pcs = set()
            for _ in range(6):
                q.run(500)
                pcs.add(re.findall(r"R15=([0-9a-f]+)", q.qmp.hmp("info registers -a"))[0])   # CPU 0, the DC
            assert q.proc.poll() is None, "QEMU ended"
            cc = word(q, word(q, ACC_SAMPLES)) - booted
            text = q.text()
        movs = sorted(sd.rglob("*.MOV"))
    assert movs, f"no .MOV opened\n{text[-1500:]}"
    assert len(pcs) > 1 or pcs == {IDLE}, f"the DC sits at {pcs}: a spin, not the event-flag wait\n{text[-1500:]}"
    assert cc, f"the CC went silent\n{text[-1500:]}"
    print(f"ok{' after LV' if after_lv else ''}: REC reached BootH264Codec, {movs[0].name} opened, DC pcs {sorted(pcs)}, {cc} CC level samples in 3 s")


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    rec(False)
    rec(True)


if __name__ == "__main__":
    main()
