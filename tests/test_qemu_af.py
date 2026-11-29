"""Q7: AF.S on the QEMU `kp` machine with the lens model (docs/af-loop-model.md): with lens=kaf a shutter half press makes the
firmware's own AF chain measure, drive the body motor and report focus OK, for two lens targets. Run with -icount (deterministic guest
time) and the timing log of the AF points (/machine/kp-af `log` 1: kp-stub-aflog.c). Prints the profile table; the test asserts focus OK
and the final lens position within 30 pulses (the in-focus width is 12..26 units = 17..36 pulses) after at most 2 drives (no hunting).
Run: .venv/bin/python -I tests/test_qemu_af.py. Skips without a QEMU build."""
import os
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

_TMP = tempfile.TemporaryDirectory()  # removed at exit

AF = "/machine/kp-af"
TOLERANCE = 30   # pulses
POINTS = re.compile(r"af: (\d+) ns (pass|integrate|algorithm|decide_ok|decision|drive_start|drive_stop) ?(.*)")


def half_press(q, delta):
    """Set the lens target `delta` pulses from where the lens is, let the idle measurement see it, half press with the guest stopped
    (exact press time), run until focus OK; return (pulses error, timing points in ms from the press)."""
    pos = q.qom_get(AF, "pos")
    q.qom_set(AF, "target", pos + delta)
    # The AF.S pass decides on the last idle measurement (every ~5 ms, and the CC's flash exchange stops it ~5 ms every ~128 ms): a subject moved at the
    # press gave focus OK at once on a measurement of the old one (no drive, error -delta), so the subject moves well before.
    q.run(30)
    q.qom_set(AF, "log", 1)
    q.qmp.call("stop")
    press = q.guest_ms() * 1e6
    n = len(q.log)
    q.hold("sws")
    q.qmp.call("cont")
    ok = None
    for _ in range(40):                      # up to 4 s of guest time
        q.run(100)
        ev = [(int(m[1]) - press, m[2], m[3]) for _, l in q.log[n:] if (m := POINTS.search(l)) and int(m[1]) >= press]
        ok = next((t for t, name, a in ev if name == "decision" and a.split()[1] == "c"), None)
        if ok is not None:
            break
    q.qom_set(AF, "log", 0)
    first = lambda name, after=0: next((t for t, n, a in ev if n == name and t > after), None)   # noqa: E731
    drives = [t for t, n, a in ev if n == "drive_start"]
    stops = [t for t, n, a in ev if n == "drive_stop" and (ok is None or t < ok) and t > (drives[0] if drives else 0)]
    last_stop = stops[-1] if stops else None
    ms = lambda t: None if t is None else round(t / 1e6, 1)   # noqa: E731
    points = {"key seen (pass)": ms(first("pass")), "first integration": ms(first("integrate")), "first correlation": ms(first("algorithm")),
              "first decision": ms(first("decide_ok")), "drive start": ms(drives[0] if drives else None), "drive end": ms(last_stop),
              "confirm measurement": ms(first("algorithm", last_stop or 0)), "focus OK": ms(ok), "drives": len(drives)}
    error = q.qom_get(AF, "pos") - (pos + delta)
    q.hold("sws", False)
    q.run(400)
    return error, points


def lcd_half_press():
    """The firmware itself blanks the LCD during a half press (the DC's UiService::DoSwitch path writes FDOEN = 1 and clears the OSD
    area enables of the LCD; the Python emulator does the same, its PNG writer only skips single-colour frames) and draws the status
    screen again after the release. kp-disp must show both: a picture before, one colour during, the same picture after."""
    shot = Path(_TMP.name) / "lcd.png"
    with Session(mode="icount", lens="kaf") as q:
        assert q.wait(r"New Mode Id 1$", 20_000), q.text()[-1500:]
        q.run(1700, turbo=True)
        before = q.screendump(shot)
        assert before[3] > 2, f"status screen has {before[3]} colours"
        q.hold("sws")
        q.run(400)
        assert q.screendump(shot)[3] == 1, "LCD not blank during the half press (the firmware blanks it)"
        q.hold("sws", False)
        q.run(600)
        after = q.screendump(shot)
        assert after[:3] == before[:3], "status screen not back, or different, after the half press"


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    os.environ["KP_AF_LOG"] = "0"
    with Session(mode="icount", lens="kaf") as q:
        assert q.wait(r"New Mode Id 1$", 20_000), q.text()[-1500:]
        q.run(1700, turbo=True)
        for delta in (400, 1500):
            error, points = half_press(q, delta)
            print(f"target +{delta} pulses: final error {error:+d} pulses, " + ", ".join(f"{k} {v}" for k, v in points.items()))
            assert points["focus OK"] is not None, f"no focus OK for target +{delta}: {points}"
            assert abs(error) <= TOLERANCE, f"lens {error:+d} pulses off the target +{delta}"
            # without the lens play the CC's reversal drives overshoot by its backlash term (40) and hunt: 4 drives
            assert points["drives"] <= 2, f"{points['drives']} drives for +{delta} (hunting)"
    lcd_half_press()
    print("ok")


if __name__ == "__main__":
    main()
