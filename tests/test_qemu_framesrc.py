"""Q4: the live-view frame source (qemu/hw/misc/kp-framesrc.c) on `-M kp-devtest` + qtest; skips without a QEMU build or ffmpeg.

An ffmpeg `testsrc` video and a picture go into a temporary media-dir; through qom-set/qom-get on /machine/kp-framesrc and
the machine's `grab` property (frame into RAM): two frames of the video differ, a picture gives a frame, a missing file
and a broken one give an error message (QEMU keeps running), `sources` lists the media-dir files.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import Qmp  # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
FS, GRAB_ADDR, W, H = "/machine/kp-framesrc", 0x40100000, 64, 48
SIZE = W * H * 3 // 2


def wait(check, what, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if (got := check()):
            return got
        time.sleep(0.05)
    raise AssertionError(what)


def run(tmp):
    media = tmp / "media"
    media.mkdir()
    ff = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", f"testsrc=size={W}x{H}:rate=10"]
    subprocess.run([*ff, "-t", "3", "-c:v", "mpeg4", str(media / "clip.mp4")], check=True)
    subprocess.run([*ff, "-frames:v", "1", str(media / "pic.png")], check=True)
    (media / "bad.mp4").write_bytes(b"not a video" * 100)
    (media / "notes.txt").write_text("not a source")
    srv = socket.socket(socket.AF_UNIX)
    srv.bind(str(tmp / "qtest"))
    srv.listen(1)
    proc = subprocess.Popen([str(QEMU), "-M", "kp-devtest", "-accel", "qtest", "-qtest", f"unix:{tmp / 'qtest'}",
                             "-qtest-log", "/dev/null", "-display", "none", "-monitor", "none", "-serial", "none",
                             "-global", f"kp-framesrc.media-dir={media}", "-qmp", f"unix:{tmp / 'qmp'},server=on,wait=off"])
    qtest = srv.accept()[0].makefile("rw")
    qmp = Qmp(tmp / "qmp")
    try:
        def prop(name, path=FS):
            return qmp.call("qom-get", path=path, property=name)

        def put(name, value, path=FS):
            return qmp.call("qom-set", path=path, property=name, value=value)

        def grab():
            put("grab", f"{W}x{H}", "/machine")
            if prop("grab", "/machine") == "0":
                return None
            qtest.write(f"read {GRAB_ADDR:#x} {SIZE:#x}\n")
            qtest.flush()
            reply = qtest.readline().split()
            assert reply[0] == "OK", reply
            return bytes.fromhex(reply[1][2:])

        specs = [s["spec"] for s in json.loads(prop("sources"))]
        assert specs[0] == "test:" and [Path(s).name for s in specs if s.startswith(str(media))] == ["bad.mp4", "clip.mp4", "pic.png"], specs
        assert prop("source") == "test:" and prop("error") == ""

        assert put("source", str(media / "clip.mp4")) == {}
        first = wait(grab, "no frame from the video")
        assert len(first) == SIZE and any(first)
        wait(lambda: grab() != first, "the video frame never changed")

        assert put("source", str(media / "pic.png")) == {}
        pic = wait(grab, "no frame from the picture")
        assert pic != first and prop("error") == ""
        assert wait(grab, "picture frame gone") == pic

        reply = put("source", str(tmp / "missing.mp4"))
        assert "error" not in reply or "no such file" in reply["desc"], reply
        assert "missing.mp4: no such file" in prop("error") and prop("source") == str(media / "pic.png")

        assert put("source", str(media / "bad.mp4")) == {}
        wait(lambda: prop("error") and not grab(), "no error for a broken file")
        assert "bad.mp4" in prop("error")
        assert proc.poll() is None
        assert put("source", "test:") == {} and prop("error") == ""
        wait(grab, "no test picture")
    finally:
        proc.kill()
        proc.wait()


def main():
    if not QEMU.exists() or b"kp-devtest" not in subprocess.run([str(QEMU), "-M", "help"], capture_output=True).stdout \
            or not shutil.which("ffmpeg"):
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        run(Path(tmp))
    print("ok")


if __name__ == "__main__":
    main()
