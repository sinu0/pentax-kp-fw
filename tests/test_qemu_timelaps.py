#!/usr/bin/env python3
"""Time-lapse (`timelaps.kphb`) on QEMU: the in-camera series that follows the light, on the status screen in M.
The scene's light is /machine scene-ev, which the firmware's own AE program turns into the meter reading of M mode.

- Refused, nothing shot: not in M, an AF lens on AF, Sensitivity Steps on whole EV, a longest shutter too long for the interval.
- Sunset: 8 frames, 1 EV darker after each. By their Exif the exposure goes one way only, one step a frame at most, the
  shutter first (to 1/60), then ISO; one file per frame.
- Steady scene: the same exposure in all frames. RAW in the middle stops a series; no key stays held (MENU works, and a
  picture by hand has the last exposure).
- Two frames 75 s apart with the camera's auto power off at 1 min: the camera stays on.
- During a series a half press shows the app's box. The launcher opened over it stops the app: the box leaves the LCD, and the camera's auto power off works again.
Skips without a QEMU build. With an argument: saves the LCD during a series there."""
import re
import struct
import sys
import tempfile
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.kp.keys import parse_dial  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def exposure(jpg: Path):
    """(exposure time, ISO) from the Exif of a JPEG."""
    d = jpg.read_bytes()
    t = d.index(b"Exif\0\0") + 6
    e = "<" if d[t:t + 2] == b"II" else ">"

    def ifd(at):
        n, = struct.unpack_from(e + "H", d, t + at)
        rows = (struct.unpack_from(e + "HHI", d, t + at + 2 + 12 * i) + (t + at + 10 + 12 * i,) for i in range(n))
        return {tag: (kind, pos) for tag, kind, _, pos in rows}

    exif = ifd(struct.unpack_from(e + "I", d, t + ifd(struct.unpack_from(e + "I", d, t + 4)[0])[0x8769][1] - t)[0])
    num, den = struct.unpack_from(e + "II", d, t + struct.unpack_from(e + "I", d, exif[0x829A][1])[0])
    kind, pos = exif[0x8827]
    return Fraction(num, den), struct.unpack_from(e + ("H" if kind == 3 else "I"), d, pos)[0]


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-tlapp-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text("[Time-lapse]\r\nbin=C:\\KPHB\\APPS\\TIMELAPS.KPHB\r\nbg=1\r\nauto=1\r\ndesc=T\r\n", newline="")
        ini = sd / "KPHB/TIMELAPS.INI"
        with Session(sdcard=sd, root=root, lens="ka") as q:
            def log(at):
                return "\n".join(line for _, line in q.log[at:] if "qemu:" not in line)

            def files():
                return {p.name for p in (sd / "DCIM").rglob("IMGP*.*")}

            def raw():
                at = len(q.log)
                q.press("raw", 150)
                return at

            def refused(reason):
                before, at = files(), raw()
                assert q.wait(rf"\[TIMELAPS\] over: {reason}.*, 0 of", 6000, at), log(at)[-1500:]
                q.run(1500)
                assert files() == before and "Mode Id 259" not in log(at), log(at)[-1500:]
                print("  ok  refused:", reason, flush=True)

            def series(frames, on_frame=lambda n: None, over="done", ms=40_000, **keys):
                """Runs a series; the (time, ISO) of its pictures and its log."""
                ini.write_text(f"frames={frames}\r\n" + "".join(f"{k}={v}\r\n" for k, v in keys.items()), newline="")
                q.run(300)
                before, at = files(), raw()
                for n in range(1, frames + 1):
                    assert q.wait(rf"\[TIMELAPS\] picture {n}/{frames}$", ms, at, turbo=True), log(at)[-2500:]
                    if on_frame(n):
                        break
                assert q.wait(rf"\[TIMELAPS\] over: {over}, {n} of {frames}", ms, at, turbo=True), log(at)[-2500:]
                q.run(3000)
                new = sorted(files() - before)
                shots = [exposure(next((sd / "DCIM").rglob(name))) for name in new if name.endswith("JPG")]
                print(f"  {over}:", *(f"{t} ISO {iso}" for t, iso in shots), new, sep="\n    ", flush=True)
                assert len(shots) == n, new
                return shots, log(at)

            def scene(ev):
                q.qom_set("/machine", "scene-ev", ev)

            def box():
                """After a half press (the camera turns the LCD off about 3 s after a picture): whether the app's box shows,
                by its green stripe, 6 px wide from (4, 298), 80 high."""
                q.press("sws", 200)
                q.run(1200)
                seen = 0
                for _ in range(5):      # when the camera draws its screen again, the box is off for a moment
                    w, h, px, colours = q.screendump(Path(td) / "lcd.png")
                    step = len(px) // (w * h)
                    assert colours > 50, "the LCD is off"
                    seen += all(px[(y * w + 6) * step:][:3] == bytes((0x78, 0xE8, 0x60)) for y in (299, 338, 376))
                    q.run(130)
                assert seen in (0, 4, 5), f"the box flickers: there in {seen} of 5 pictures"
                return seen > 0

            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            assert q.wait(r"\[TIMELAPS\] running", 8000), q.text()[-1500:]
            q.run(1000)
            refused("dial to M, lens to A")
            q.qom_set("/machine/kp-keys", "dial", parse_dial("M"))
            q.run(1500)
            refused("Sens. Steps: As EV Steps")
            (sd / "KPHB/AGENT.IN").write_bytes(b"setting set 0x174 1\r\n")
            assert q.wait(r"\[AGENT\] done", 8000), q.text()[-1500:]
            ini.write_text("every_s=10\r\nshutter_max_ms=7000\r\n")
            refused("longest shutter too long")
            ini.unlink()
            q.qom_set("/machine/kp-keys", "lens", "kaf")
            q.run(1500)
            refused("set the focus to MF")
            q.qom_set("/machine/kp-keys", "lens", "ka")
            q.run(1500)

            scene(12)
            q.run(2000)

            def darker(n):
                scene(12 - n)
                if n == 5 and len(sys.argv) > 1:
                    q.run(5000)
                    q.screendump(sys.argv[1])

            shots, text = series(8, darker, every_s=11, shutter_max_ms=17, iso_max=3200)
            assert shots[0] == (Fraction(1, 125), 100), shots
            light = [t * iso for t, iso in shots]
            assert all(0.99 < b / a < 1.35 for a, b in zip(light, light[1:])), f"one way, one 1/3 EV step a frame at most: {shots}"
            assert shots[-1][0] == Fraction(1, 60) and shots[-1][1] > 100, f"the shutter to its limit, then ISO: {shots}"
            assert all(iso == 100 for t, iso in shots if t != Fraction(1, 60)), shots
            assert re.search(r"light -\d\.\d EV, falling: next", text), text[-1500:]
            last = shots[-1]

            shots, text = series(4, every_s=11, shutter_max_ms=1000)
            assert shots == [last] * 4 and "falling" not in text, (last, shots)

            def stop(n):
                if n == 2:
                    q.run(4500)
                    raw()
                    return True
            shots, _ = series(9, stop, over="stopped", every_s=11, shutter_max_ms=1000)
            assert shots == [last] * 2, shots
            before = files()
            q.hold("sws")
            q.run(500)
            q.press("swr", 200)
            q.hold("sws", False)
            q.run(6000)
            new = files() - before
            assert len({n[:8] for n in new}) == 1, new
            at = len(q.log)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 4000, at), log(at)[-800:]
            q.run(1000)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 1$", 4000, at), log(at)[-800:]
            q.run(1000)

            shots, text = series(2, ms=90_000, every_s=75)
            assert shots == [last] * 2 and "TriggerShutDown" not in text, text[-1500:]
            print("  ok  75 s between frames with auto power off at 1 min", flush=True)

            def leave(n):
                """The launcher opens over the series' picture and stops the app there."""
                q.run(6000)
                assert box(), "no box on the status screen during a series"
                at = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, at), log(at)
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 120)   # starts or stops it and closes the launcher
                q.run(1000)
                return True
            series(9, leave, over="stopped", every_s=20)
            at = len(q.log)
            q.wait(r"\[TIMELAPS\] stopped$", 5000)
            assert "[TIMELAPS] stopped" in q.text(), q.text()[-1500:]
            assert not box(), "the box is still on the LCD"
            assert q.wait(r"TriggerShutDown", 75_000, at, turbo=True), "the camera's own auto power off must work again"
            print("  ok  stopped from the launcher, the box is gone, the camera goes off by itself")
            assert "Data Abort" not in q.text() and "[CRASH]" not in q.text()
    print("qemu timelaps ok")


if __name__ == "__main__":
    main()
