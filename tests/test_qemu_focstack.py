#!/usr/bin/env python3
"""Fine focus and focus stacking (`focstack.kphb`) on QEMU, over still live view.

- From the status screen RAW refuses: no focus keys, no shot, no lens drive (the DC does not own the AF motor there).
- In live view RAW opens the focus keys: the arrows move the modelled lens by step x K / 1000 pulses, the camera's GUI
  does not see them (no mode change), and the box is drawn on the picture; INFO turns the way into the stack's range.
- RAW then shoots the stack: real shots with a lens step between them, no contrast AF at the half presses (the AF
  button setting is AF2 meanwhile), the lens back at its start; a half press focuses again afterwards (setting back).
- A short RAW press inside the shutter sequence stops a stack, and the lens goes back.
Skips without a QEMU build.
"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

AF = "/machine/kp-af"
BACK = 45   # pulses: the model's play on a direction change (docs/af-loop-model.md 4.1)


def main():
    if not QEMU.exists():
        print("skip")
        return

    with tempfile.TemporaryDirectory(prefix="kp-focstack-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[Fine Focus and Stack]\r\nbin=C:\\KPHB\\APPS\\FOCSTACK.KPHB\r\nbg=1\r\ndesc=Focus\r\n",
            newline="",
        )
        (sd / "KPHB/FOCSTACK.INI").write_text("shots=2\r\nstep=600\r\n")

        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            if q.guest_ms() < 1800:
                q.run(1800 - q.guest_ms())

            def toggle():
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 120)   # starts or stops it and closes the launcher
                q.run(1000)

            def photos():
                return sorted(p.name for p in sd.rglob("IMGP*.*"))

            def log(at):
                return "\n".join(line for _, line in q.log[at:] if "qemu: files" not in line)

            at = len(q.log)
            toggle()
            assert q.wait(r"\[FOCSTACK\] running: 2 shots, step 600", 4000, at), q.text()[-1500:]
            q.run(700)
            modes = re.findall(r"New Mode Id (\d+)", q.text())
            if modes[-1] != "1":   # INFO of the hotkey opened the control panel
                at_m = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 1$", 5000, at_m), q.text()[-1500:]
            q.run(400)

            at, pos = len(q.log), q.qom_get(AF, "pos")
            q.press("raw", 150)
            assert q.wait(r"\[FOCSTACK\] needs still live view", 5000, at), log(at)
            q.run(500)
            assert not photos() and q.qom_get(AF, "pos") == pos and "focus keys" not in log(at), log(at)

            def key(name, pattern):
                at = len(q.log)
                q.press(name, 150)
                assert q.wait(r"\[FOCSTACK\] " + pattern, 10_000, at), log(at)
                q.run(200)
                return q.qom_get(AF, "pos")

            def stack(shots, step, stop=None):
                """RAW in the focus keys; the lens positions at the shots and at the end."""
                at, pos = len(q.log), []
                q.press("raw", 150)
                assert q.wait(rf"\[FOCSTACK\] start shots={shots} step={step} ", 5000, at), log(at)
                for i in range(stop or shots):
                    assert q.wait(rf"\[FOCSTACK\] shot {i + 1}/{shots} pos={i * step}$", 40_000, at), log(at)[-2500:]
                    pos.append(q.qom_get(AF, "pos"))
                if stop:
                    q.run(150)
                    q.press("raw", 100)   # inside the half press of this shot
                end = f"stopped: shots={stop}" if stop else f"done: shots={shots}"
                assert q.wait(rf"\[FOCSTACK\] {end} pos=0 rc=0", 60_000, at), log(at)[-2500:]
                q.run(1500)
                assert "contrast AF" not in log(at), log(at)   # the half presses did not focus
                return pos + [q.qom_get(AF, "pos")]

            # focus keys: +1000 in two steps, then INFO = that is the range (2 steps of 600 cover it: 3 shots), lens back
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            at = len(q.log)
            before, after = Path(td) / "before.ppm", Path(td) / "after.ppm"
            q.screendump(before)
            key("raw", "focus keys$")
            at = len(q.log)   # AF mode + INFO here is the launcher, not "that is the range"
            q.hold("afmode")
            q.run(100)
            q.hold("info")
            assert q.wait(r"\[MENU\] open", 3000, at), log(at)
            q.hold("info", False)
            q.hold("afmode", False)
            q.run(400)
            q.press("menu", 120)
            assert q.wait(r"\[MENU\] close", 5000, at), log(at)
            q.run(1000)
            assert not re.search(r"\[FOCSTACK\] (range|move|focus keys closed)", log(at)), log(at)
            for _ in range(2):
                q.press("down", 120)   # 100 -> 250 -> 500
                q.run(200)
            q.screendump(after)
            assert before.read_bytes() != after.read_bytes(), "no box on the picture"
            a = key("right", r"move 500 rc=0 pos=500")   # takes up the model's play
            b = key("right", r"move 500 rc=0 pos=1000")
            assert abs(b - a - 180) <= 10, (a, b)   # 500 x 360 / 1000
            back = key("info", r"move -1000 rc=0 pos=0")
            assert back < a and re.search(r"\] range 1000: shots=3 step=600", log(at)), log(at)
            assert "New Mode Id" not in log(at), log(at)   # the arrows and INFO did not reach the camera
            key("info", r"range 0: shots=2 step=600")
            print(f"focus keys: {a}, {b}, back {back}")

            start = q.qom_get(AF, "pos")
            one, two, end = stack(2, 600)
            print(f"stack: lens {start}: {one}, {two}, back at {end}; {photos()}")
            assert abs(one - start) <= 5 and 216 - BACK <= two - one <= 230 and abs(end - start) <= BACK, (start, one, two, end)
            assert len(photos()) == 2, photos()
            assert (sd / "KPHB/FOCSTACK.LST").read_text() == "2"   # for the app that merges them

            q.qom_set(AF, "target", q.qom_get(AF, "pos") + 200)
            q.run(200)
            at = len(q.log)
            q.hold("sws")
            for _ in range(300):
                if "contrast AF" in log(at):
                    break
                q.run(50)
            q.hold("sws", False)
            assert "contrast AF" in log(at), "the half press no longer focuses: AF button setting not restored"
            q.run(1500)

            key("raw", "focus keys$")
            key("left", r"move -500 rc=0 pos=-500")   # the step size is kept
            for i in range(2):
                key("left", rf"move -500 rc=0 pos=-{1000 + 500 * i}")
            start = key("info", r"move -?\d+ rc=0 pos=0")
            pos = stack(4, -600, stop=2)   # 1500 / 600: 3 steps, 4 shots
            print(f"stopped in shot 2 of 4: lens {start}: {pos}")
            assert len(photos()) == 4 and abs(pos[-1] - start) <= BACK, (photos(), start, pos)

            at = len(q.log)
            key("raw", "focus keys$")
            key("erase", r"focus keys closed pos=0")
            assert "camera resumed" in log(at), log(at)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[FOCSTACK\] stopped$", 5000, at), q.text()[-1500:]

    print("qemu focstack ok")


if __name__ == "__main__":
    main()
