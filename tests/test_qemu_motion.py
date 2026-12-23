#!/usr/bin/env python3
"""Motion Shot (`motion.kphb`) on QEMU, over still live view.

- From the status screen RAW refuses to arm.
- Armed on a still picture: no shots; nor when the whole picture gets brighter.
- Something moves into the picture: one real shot, then it goes on and stops after `shots`, with the AF button setting back.
- RAW disarms; dry=1 counts and takes nothing.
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

STORE = 0x410844AC + 0x97A + 0xBD  # AF button setting, user mode slot 0 (docs/sysparam.md)


def picture(path: Path, thing=None, plus=0) -> str:
    """640x480 grey stripes; `thing`: a bright 90 px square at (x, y)."""
    row = [60 + 40 * (x // 40 % 2) + plus for x in range(640)]
    rows = [bytes(v for p in row for v in (p, p, p))] * 480
    if thing:
        x, y = thing
        dark = bytearray(rows[0])
        dark[3 * x:3 * (x + 90)] = bytes([230] * 270)
        rows[y:y + 90] = [bytes(dark)] * 90
    path.write_bytes(b"P6\n640 480\n255\n" + b"".join(rows))
    return str(path)


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-motion-") as td:
        td = Path(td)
        root, sd = kp_app.prepare("launcher", td)
        (sd / "KPHB/APPS.INI").write_text("[Motion Shot]\r\nbin=C:\\KPHB\\APPS\\MOTION.KPHB\r\nbg=1\r\ndesc=M\r\n", newline="")
        ini = sd / "KPHB/MOTION.INI"
        ini.write_text("shots=2\r\ngap_ms=300\r\n")
        still, bright = picture(td / "still.ppm"), picture(td / "bright.ppm", plus=25)
        a, b = picture(td / "a.ppm", (120, 200)), picture(td / "b.ppm", (400, 150))
        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            def show(p):
                q.qom_set("/machine/kp-framesrc", "source", p)

            def log(at):
                return "\n".join(line for _, line in q.log[at:] if "qemu:" not in line)

            def photos():
                return len({p.stem for p in sd.rglob("IMGP*.*")})

            def af_button():
                return int(q.qmp.hmp(f"xp /1wx {STORE & ~3:#x}").split(":")[1], 16) >> 8 * (STORE & 3) & 0xFF

            def toggle():
                seen = len(q.log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, seen), log(seen)
                q.hold("green", False)
                q.hold("info", False)
                q.run(400)
                q.press("ok", 120)   # starts or stops it and closes the launcher
                q.run(1000)

            def raw(pattern):
                at = len(q.log)
                q.press("raw", 150)
                assert q.wait(r"\[MOTION\] " + pattern, 6000, at), log(at)[-1500:]

            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(max(0, 1800 - q.guest_ms()))
            show(still)
            at = len(q.log)
            toggle()
            assert q.wait(r"\[MOTION\] running", 4000, at), log(at)
            q.run(700)
            if re.findall(r"New Mode Id (\d+)", q.text())[-1] != "1":   # INFO of the hotkey opened the control panel
                q.press("menu", 150)
                q.run(500)
            raw("disarmed: needs still live view")
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            before = af_button()

            at = len(q.log)
            raw(r"armed limit=20 cells=4 shots=2")
            q.run(4500)
            assert af_button() == before, "the setting may change only while the shutter is pressed: a power-off would keep it"
            show(bright)
            q.run(1000)
            assert "moved=" not in log(at) and not photos(), log(at)
            print("  ok  still picture and a brighter picture: no shot")

            for i, p in enumerate((a, b)):
                show(p)
                t = q.guest_ms()
                assert q.wait(rf"\[MOTION\] moved=(\d+) picture {i + 1}/2", 3000, at), log(at)[-1500:]
                print(f"  ok  seen after {q.guest_ms() - t} ms:", re.findall(r"moved=\d+ picture \S+", log(at))[-1])
                if i == 0:
                    q.run(200)
                    assert q.wait(r"New Mode Id 3$", 20_000, len(q.log) - 1), log(at)[-1500:]
                    q.run(1500)
            assert q.wait(r"\[MOTION\] disarmed: done", 20_000, at), log(at)[-1500:]
            q.run(2500)
            assert photos() == 2 and "contrast AF" not in log(at), (photos(), log(at)[-1500:])
            assert af_button() == before, (before, af_button())
            print("  ok  2 pictures, no focus search, AF button setting back")

            ini.write_text("dry=1\r\n")
            q.run(500)
            at = len(q.log)
            raw(r"armed .* dry=1")
            q.run(4000)
            show(a)
            assert q.wait(r"\[MOTION\] moved=", 3000, at), log(at)[-1500:]
            q.run(500)
            raw("disarmed: stopped")
            q.run(1000)
            assert photos() == 2
            print("  ok  dry=1 counts only; RAW disarms")
            at = len(q.log)
            toggle()
            assert q.wait(r"\[MOTION\] stopped$", 5000, at), log(at)[-1500:]
    print("qemu motion ok")


if __name__ == "__main__":
    main()
