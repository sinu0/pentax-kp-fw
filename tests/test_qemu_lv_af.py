"""Live-view contrast AF on the QEMU `kp` machine (AF lens `kaf`): the DC's own ContrastAfService search runs on the AF
detect unit's values (kp-stub-liveview.c, af_stats) and drives the body motor through FocusService (kp-stub-afmotor.c).
With the subject 600 pulses behind and 700 pulses in front of the lens (/machine/kp-af `target`), the half press ends
in focus with the lens near the subject. On a flat grey picture the search ends out of focus, and focus priority then
ignores the full press: no review, no file. Before that, the live-view AE settles on the AE statistics of the frame
source (kp-stub-liveview.c, ae_stats): its gain, which sets the AF noise floor, well below the 256x cap.
The shell's `camctl_drivefocus N` (Studio /api/focus) drives N x 360 / 1000 pulses in live view (fewer than 6: refused,
result 1) and nothing in the status screen (the firmware drives only in live view; docs/af-loop-model.md 4.1).
Skips without a QEMU build or ffmpeg."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

AF = "/machine/kp-af"
LV = "/machine/kp-liveview"
TOLERANCE = 100   # pulses; the depth (/machine/kp-af depth) is 300; the search ends 15..25 off


def search(q, target, ms=15_000):
    """Half press with the subject at `target`; (result line, lens position once it stopped)."""
    q.qom_set(AF, "target", target)
    q.run(200)   # a few frames: the subject must not move between the AF unit's last frame and the half press
    at, t0 = len(q.log), q.guest_ms()
    q.hold("sws")
    while not (done := [line for _, line in q.log[at:] if "liveview: contrast AF" in line]):   # a `qemu: ` line
        assert q.guest_ms() - t0 < ms, f"no AF result\n{q.text()[-1500:]}"
        q.run(50)
    pos = None
    while pos != (pos := q.qom_get(AF, "pos")):   # the firmware drives back to the peak after the result
        q.run(200)
    return done[0], pos, q.guest_ms() - t0


def drivefocus(q, steps):
    """`camctl_drivefocus steps` typed into the debug shell (the -serial stdio UART); (result, lens travel)."""
    pos, at = q.qom_get(AF, "pos"), len(q.log)
    q.proc.stdin.write(f"camctl_drivefocus {steps}\r".encode())
    q.proc.stdin.flush()
    line = q.wait(r"result : -?\d+", 5_000, skip=at)
    assert line, f"no drivefocus result\n{q.text()[-1500:]}"
    end = None
    while end != (end := q.qom_get(AF, "pos")):
        q.run(200)
    return int(re.search(r"result : (-?\d+)", line).group(1)), end - pos


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print(f"skip: needs {QEMU} and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvaf-") as td:
        grey = Path(td) / "grey.png"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=c=0x808080:s=720x480",
                        "-frames:v", "1", str(grey)], check=True)
        sd = Path(td) / "sd"
        sd.mkdir()
        with Session(sdcard=sd, lens="kaf", mode="icount") as q:   # deterministic: the drive loop runs every 50 us
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)
            assert drivefocus(q, 600) == (0, 0), "the status screen drove the lens"   # result 0, no drive: not live view
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            gain = q.qom_get(LV, "ae-gain")
            print(f"live-view AE gain {gain / 0x2000:.2f}x, settled {q.qom_get(LV, 'ae-settled')}")
            assert 0x2000 <= gain <= 0x10000 and q.qom_get(LV, "ae-settled"), f"AE gain {gain:#x} (cap 0x200000)"
            assert drivefocus(q, 5) == (1, 0)   # 5 x 360 / 1000 = 1 pulse: refused
            drivefocus(q, 600)   # takes up the play (kp-af backlash) in this direction
            result, moved = drivefocus(q, 600)
            print(f"drivefocus 600: result {result}, lens {moved:+d} pulses")
            assert result == 0 and abs(moved - 216) <= 10, f"drivefocus 600 moved the lens {moved:+d} pulses, not +216"   # far->near: up (A), docs/af-loop-model.md 4.5
            for delta in (600, -700):
                target = q.qom_get(AF, "pos") + delta
                line, pos, ms = search(q, target)
                print(f"subject {delta:+d}: {line.removeprefix('qemu: ')}, lens stopped at {pos} "
                      f"({pos - target:+d}) after {ms} guest ms")
                assert "in focus" in line and "out of" not in line, line
                assert abs(pos - target) <= TOLERANCE, f"lens {pos - target:+d} pulses off the subject"
                q.hold("sws", False)
                q.run(500)

            q.qom_set("/machine/kp-framesrc", "source", str(grey))
            q.run(500)
            line, pos, ms = search(q, q.qom_get(AF, "pos"), 30_000)
            print(f"grey picture: {line.removeprefix('qemu: ')} after {ms} guest ms")
            assert "out of focus" in line, line
            at = len(q.log)
            q.hold("swr")
            q.run(300)
            q.hold("swr", False)
            q.hold("sws", False)
            q.run(3000)
            modes = [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"New Mode Id (\d+)$", line))]
        assert 4 not in modes and 259 not in modes, f"a shot out of focus: modes {modes}"
        assert not list(sd.rglob("*.JPG")), list(sd.rglob("*.JPG"))
    print("qemu lv af ok")


if __name__ == "__main__":
    main()
