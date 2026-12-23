"""Live-view face detection on the QEMU `kp` machine (kp-stub-face.c). Synthetic faces are drawn here and their places
given to /machine/kp-framesrc `faces`; everything read below is the firmware's own: FaceDetectionService's face count
(+0xf0), the main face and eyes in LiveViewServiceAeAfAwb (+0x3458, docs/features.md 6), the yellow face frame on the LCD
and the AF detect unit's windows (0x20042400 + 0x80 i) at a half press. AF area setting 0x8f = 2 (face detection):
- a face in the picture but not in `faces`: none reported, no yellow frame, 15 AF areas;
- given: reported where it is, framed, and a half press puts 3 AF areas on the face, eye 1 and eye 2, in focus;
- the next picture with a face elsewhere and a smaller second one: two reported, the frame follows the big one;
- the first picture again without setting `faces`: none, no frame (the faces belong to the picture they were set for);
- 0x8f = 6 (multiple areas) with the face given: no frame, the LCD above the exposure row and the AF areas are the same
  as without it. The firmware still detects the face there and exposes for it: the live-view AE gain drops.
icount, ~2 min. Skips without QEMU, ffmpeg or magick."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

SRC = "/machine/kp-framesrc"
FACTORY = 0x4054C764   # literal: &LiveViewServiceFactory; +4 LiveViewService, +0xaa4 LiveViewServiceAeAfAwb
AF = 0x20042000        # AF detect unit: +8 bits 7.. areas in use, +0x28 field width; windows at +0x400 + 0x80 i
ROWS = 572             # the AF field's height during a half press (ContrastAfService+0x3d6c)
W, H = 720, 480
BIG, SMALL = (.25, .4), (.12, .2)


def draw(path, faces):
    """A picture with a drawn face in each (x, y, w, h); [(face, eye 1, eye 2)], all in fractions."""
    cmds, out = [], []
    for x, y, w, h in faces:
        cx, cy, ey = x + w / 2, y + h / 2, y + h * .38
        cmds.append(f"fill #d8a888 ellipse {cx * W},{cy * H} {w / 2 * W},{h / 2 * H} 0,360")
        cmds.append(f"fill #803030 ellipse {cx * W},{(y + h * .75) * H} {w * .2 * W},{h * .04 * H} 0,360")
        eyes = [(x + w * f - w * .12, ey - h * .075, w * .24, h * .15) for f in (.3, .7)]
        for ex, ey0, ew, eh in eyes:
            cmds.append(f"fill white ellipse {(ex + ew / 2) * W},{ey * H} {ew / 2 * W},{eh / 3 * H} 0,360")
            cmds.append(f"fill #302010 circle {(ex + ew / 2) * W},{ey * H} {(ex + ew / 2 + w * .03) * W},{ey * H}")
        out.append(((x, y, w, h), *eyes))
    subprocess.run(["magick", "-size", f"{W}x{H}", "gradient:#506070-#304030", "-draw", " ".join(cmds), str(path)], check=True)
    return out


def words(q, addr, n):
    return [int(w, 16) for line in q.qmp.hmp(f"xp /{n}wx {addr:#x}").splitlines() for w in line.split()[1:]]


def reported(q):
    """What the firmware knows: (number of faces, main face and eyes as fractions of the frame or None)."""
    lva, = words(q, words(q, words(q, FACTORY, 1)[0] + 4, 1)[0] + 0xAA4, 1)
    m, size = words(q, lva + 0x3458, 15), words(q, lva + 0x850, 2)
    rects = [(x / size[0], y / size[1], w / size[0], h / size[1]) for w, h, x, y in (m[1:5], m[7:11], m[11:15])]
    return words(q, words(q, lva + 0x28, 1)[0] + 0xF0, 1)[0], rects if m[0] & 0xFF else None


def frame(q, path):
    """The LCD's pixels and the box around its yellow ones (the face frame) in fractions, or None. The
    status icons in the top eighth have yellow too."""
    w, h, px, _ = q.screendump(path)
    step = len(px) // (w * h)
    at = [i for i in range(w * h // 8, w * h) if px[i * step] > 200 and px[i * step + 1] > 200 and px[i * step + 2] < 60]
    if not at:
        return px, None
    xs, ys = [i % w for i in at], [i // w for i in at]
    return px, (min(xs) / w, min(ys) / h, (max(xs) + 1 - min(xs)) / w, (max(ys) + 1 - min(ys)) / h)


def half_press(q):
    """AF windows in use as (centre x, centre y, width, height) fractions, and the AF result line."""
    at = len(q.log)
    q.hold("sws")
    line = q.wait(r"liveview: contrast AF", 15_000, at, stub=True)
    assert line, q.text()[-1500:]
    n = (words(q, AF + 8, 1)[0] >> 7).bit_count()
    cols, = words(q, AF + 0x28, 1)
    win = [((x + w / 2) / cols, (y + h / 2) / ROWS, w / cols, h / ROWS)
           for y, x, h, w in (words(q, AF + 0x400 + 0x80 * i, 8)[3:7] for i in range(n))]
    q.hold("sws", False)
    q.run(700)
    return win, line


def near(a, b, tol):
    return len(a) == len(b) and all(abs(x - y) <= tol for x, y in zip(a, b))


def agent(q, sd, line):
    at = len(q.log)
    (sd / "KPHB/AGENT.IN").write_bytes(f"{line}\r\n".encode())
    assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-1500:]
    assert "err" not in (sd / "KPHB/AGENT.OUT").read_text()


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg") or not shutil.which("magick"):
        print(f"skip: needs {QEMU}, ffmpeg and magick")
        return
    with tempfile.TemporaryDirectory(prefix="kp-face-") as td:
        td = Path(td)
        root, sd = kp_app.prepare("launcher", td)
        pics = {"a": draw(td / "a.png", [(.25, .25, *BIG)]),
                "b": draw(td / "b.png", [(.2, .2, *SMALL), (.52, .35, *BIG)])}

        with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
            def show(name, faces=()):
                q.qom_set(SRC, "source", str(td / f"{name}.png"))
                if faces:
                    q.qom_set(SRC, "faces", ";".join(",".join(f"{v:.5f}" for r in f for v in r) for f in faces))
                q.run(1000)

            def look(step):
                n, main_face = reported(q)
                px, box = frame(q, td / "lcd.png")
                print(f"{step}: {n} face(s), main {main_face and [round(v, 3) for v in main_face[0]]}, "
                      f"frame {box and [round(v, 3) for v in box]}")
                return n, main_face, px, box

            def found(step, count, face):
                n, rects, _, box = look(step)
                assert n == count and rects, f"{step}: {n} faces, {rects}"
                assert all(near(r, want, .005) for r, want in zip(rects, face)), f"{step}: {rects}, drawn {face}"
                assert box and near(box, face[0], .012), f"{step}: LCD frame {box}, face {face[0]}"

            def nothing(step):
                n, rects, px, box = look(step)
                assert n == 0 and rects is None and box is None, f"{step}: {n} faces, {rects}, frame {box}"
                return px

            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.run(2500)
            agent(q, sd, "setting set 0x8f 2")
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            show("a")
            nothing("face not given")
            win, _ = half_press(q)
            assert len(win) == 15 and near(win[7][:2], (.5, .5), .01), f"15 areas around the centre: {win}"

            show("a", pics["a"])
            found("face given", 1, pics["a"][0])
            win, line = half_press(q)
            print(f"half press: {line.removeprefix('qemu: ')}, AF areas {[[round(v, 3) for v in w] for w in win]}")
            centres = [(x + w / 2, y + h / 2) for x, y, w, h in pics["a"][0]]
            assert len(win) == 3 and all(near(w[:2], c, .02) for w, c in zip(win, centres)), f"{win}, drawn {centres}"
            assert all(w[2] <= r[2] + .01 and w[3] <= r[3] + .01 for w, r in zip(win, pics["a"][0])), f"areas too big {win}"
            assert "in focus" in line, line

            show("b", pics["b"])
            found("moved, with a second face", 2, pics["b"][1])

            show("a")
            nothing("another picture")

            agent(q, sd, "setting set 0x8f 6")
            q.run(1000)
            half_press(q)   # hides the "OK LV zoom" guide, which goes away on its own at some point
            without = nothing("multiple areas, no face")
            gain = q.qom_get("/machine/kp-liveview", "ae-gain")
            areas = half_press(q)[0]
            show("a", pics["a"])
            _, _, px, box = look("multiple areas, face given")
            rows = len(px) * 7 // 8   # below: the exposure
            assert box is None and px[:rows] == without[:rows], "the LCD shows the face with another AF area"
            lit = q.qom_get("/machine/kp-liveview", "ae-gain")
            print(f"live-view AE gain {gain / 0x2000:.2f}x without the face, {lit / 0x2000:.2f}x with it")
            assert lit < .95 * gain, "the AE does not follow the (bright) face"
            assert half_press(q)[0] == areas and len(areas) == 15, "the face moved the AF areas of another mode"
            bad = [line for _, line in q.log if "[FDS]" in line or "[FDLS]" in line]
            assert not bad, bad[:5]
    print("qemu face ok")


if __name__ == "__main__":
    main()
