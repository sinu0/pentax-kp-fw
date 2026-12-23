"""Shots after Studio's settings writes that hung QEMU (docs/sysparam.md "Camera Control settings"): continuous drive (settings
0x0, 0x13a, 0x1, then the control panel opened and closed), where the next frame waited for an AE sensor QEMU lacks, and
ISO 3200 and 12800, where the noise reduction waited for image macros QEMU lacks. Every press gives a file, the held one
in continuous drive more than one, and MENU works after each.
Skips without a QEMU build or `magick`."""
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def main():
    if not QEMU.exists() or not shutil.which("magick"):
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-cont-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            assert q.wait(r"\[AGENT\] resident", 20_000), q.text()[-1500:]
            q.run(3000)

            def agent(*lines):
                at = len(q.log)
                (sd / "KPHB/AGENT.NEW").write_bytes("".join(f"{line}\r\n" for line in lines).encode())
                (sd / "KPHB/AGENT.NEW").rename(sd / "KPHB/AGENT.IN")   # never seen half written
                assert q.wait(r"\[AGENT\] done", 10_000, at), q.text()[-1500:]
                q.run(500)
                return at

            def shot(what, hold=150):
                """The number of files one press gives."""
                at, before = len(q.log), len(list(sd.glob("DCIM/*/IMGP*.JPG")))
                q.hold("sws")
                q.run(700)
                q.press("swr", hold)
                q.hold("sws", False)
                assert q.wait(r"New Mode Id 1$", 25_000, at), f"{what}: the shot hung: {q.text()[-1500:]}"
                q.run(3000)
                for mode in (74, 1):
                    at = len(q.log)
                    q.press("menu", 150)
                    assert q.wait(rf"New Mode Id {mode}$", 4000, at), f"{what}: no keys after the shot: {q.text()[-1500:]}"
                    q.run(500)
                n = len(list(sd.glob("DCIM/*/IMGP*.JPG"))) - before
                print(f"  {what}: {n} files", flush=True)
                assert n, what
                return n

            for code, iso in ((72, 3200), (88, 12800)):
                agent("setting set 0x69 0", f"setting set 0x6a {code}")
                shot(f"ISO {iso}")
            agent("setting set 0x69 1")
            at = agent("setting set 0x0 1", "setting set 0x13a 1", "setting set 0x1 1", *["press info 300", "sleep 1700"] * 2)
            assert q.wait(r"New Mode Id 28$", 100, at), "the control panel did not open"
            for n in range(3):
                shot(f"continuous, short press {n + 1}")
            assert shot("continuous, held", 1200) > 1
    print("qemu drive and ISO shots ok")


if __name__ == "__main__":
    main()
