"""Live-view waveform overlay (mods/assets/kphb/lvhist.c) on QEMU, zero-flash launcher card: the menu starts it in the
background, live view shows it (a picture that gets brighter to the right gives a line that rises to the right) on OSD layer 0 and on the LCD (screendump; the GUI switches that layer off on entering live view; the app turns it
back on), movie live view draws it into the GUI's own OSD0 buffer, leaving live view hides it, and OK on it again in the menu stops it. Skips without QEMU or ffmpeg."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

OSD0 = 0x200C6000


def line(pixels):
    """Height (0 = bottom) of the waveform's bright part at 9 places across the box."""
    step = len(pixels) // (720 * 480)
    px = lambda x, y: pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3]  # noqa: E731
    at = []
    for x in range(36, 276, 28):
        lit = [399 - y for y in range(272, 400) for i in (x, x + 1, x + 2) if max(px(i, y)) > 170]
        at.append(sum(lit) / len(lit) if lit else None)
    return at


def bottom_edge(pixels):
    """The brightest channel in the bottom 4 px of the box lvhist.c draws at 16,268 (264x136): black at alpha 0x90 leaves
    at most 0.44 of the picture (about 105 measured on testsrc; 240 there without the box)."""
    step = len(pixels) // (720 * 480)
    return max(max(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3]) for y in range(400, 404) for x in range(16, 280))


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg"):
        print("skip: needs QEMU and ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvhist-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        clip = Path(td) / "clip.mp4"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "color=gray:size=640x480:rate=30,format=yuv420p,geq=lum=16+200*X/W:cb=128:cr=128", "-t", "5",
                        "-pix_fmt", "yuv420p", str(clip)], check=True)
        with Session(sdcard=sd, root=root, lens="kaf") as q:
            reg = lambda off: int(q.qmp.hmp(f"xp /1wx {OSD0 + off:#x}").split(":")[1], 16)  # noqa: E731
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(1800)
            q.qom_set("/machine/kp-framesrc", "source", str(clip))

            def menu_ok_on_app(*moves):   # the list opens where it was left
                seen = len(q.log)  # only a [MENU] open after these holds counts (an older one is in the log)
                q.hold("green")
                q.hold("info")
                assert q.wait(r"\[MENU\] open", 3000, seen), q.text()[-1500:]
                q.hold("green", False)
                q.hold("info", False)
                q.run(500)
                for k in (*moves, "ok", "menu"):
                    q.press(k, 120)
                    q.run(300)

            at = len(q.log)
            menu_ok_on_app("down")   # second in APPS.INI
            assert q.wait(r"\[LVHIST\] running", 3000, at), q.text()[-1500:]
            q.run(800)
            q.press("menu", 150)   # leave the control panel the GREEN+INFO hotkey opened
            q.run(800)
            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            assert q.wait(r"\[LVHIST\] drawn 10 frames", 8000, at), q.text()[-1500:]
            q.run(300)
            assert reg(0x540) & 1 and reg(0x100) & 3 == 3, "OSD0 is not on in live view"
            pixels = q.screendump(Path(td) / "lv.png")[2]
            strip, rise = bottom_edge(pixels), line(pixels)
            print(f"box on the LCD: its border at most {strip} bright; the line's heights {rise}")
            assert strip <= 120, "the box is not on the LCD (screendump)"
            assert None not in rise and all(b > a + 3 for a, b in zip(rise, rise[1:])), rise
            ours = reg(0x440)
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(600)
            assert not (reg(0x540) & 1 and reg(0x440) == ours), "the box stayed on outside live view"
            at = len(q.log)
            q.hold("movie")   # movie live view: the GUI keeps its own buffer (16:9 mask) on OSD0
            assert q.wait(r"\[LVHIST\] drawing into the GUI's OSD0 buffer", 20_000, at), q.text()[-1500:]
            q.hold("movie", False)
            assert q.wait(r"New Mode Id 1$", 8000, len(q.log)), q.text()[-1500:]
            q.run(800)
            at = len(q.log)
            menu_ok_on_app()
            assert q.wait(r"\[LVHIST\] stopped", 5000, at), q.text()[-1500:]
    print("qemu lvhist ok: started from the menu, on OSD0 in live view, hidden outside it, stopped from the menu")


if __name__ == "__main__":
    main()
