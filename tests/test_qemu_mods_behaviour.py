"""What `usb_normal` and `eye_af_side` change in the camera, not only the words they patch (test_qemu_mods.py checks
those). Both with AUTO_TEST_MODE / a face the QEMU KP does not have on its own:

- usb_normal: AUTO_TEST_MODE on (its getter FUN_40416e00 returns 1, as on the owner's KP), the cable plugged into the
  running camera (kp-keys `usb`, switch 0x1a). Stock: the scheduler takes BuildSubOrderAutoTest ("PC DEBUG") and
  restarts the GUI (modes 0, 259, 1). With the usb_normal words (tools/mods_patches.json, what the patcher writes) it
  takes BuildSubOrderExternal -> BuildSubOrderUsb (Setup default MSC): the GUI stops (mode 0) and the card is handed
  over ("Scheduler Poll BackEnd Finish", "card unmount ended normally"). The words go into main.bin, not through the
  patcher: a launcher card boots the TTL-script sub-order (5), and the scheduler's cable path (FUN_404e1db4) runs only
  in the Idle sub-order (3), so on a launcher boot a plug reaches neither path (docs/usb-live.md). icount, as the other mods tests (decision 35); ~80 s.
- eye_af_side: launcher card, the patcher with eye_af_side=1 (MODS.INI), AF area setting 0x8f = 2 (face detection),
  live view. QEMU has no face engine (0x24140000), so gdb puts one face with two eyes into the face data that
  ContrastAfService copies each frame (+0x13460, right after FUN_409abee4 in FUN_405cd97c). A half press then programs
  the AF detect unit's windows (0x20042400 + 0x80 i): stock (word 0x83A01003, poked back by the agent) 3 windows,
  face + eye 1 + eye 2; eye_af_side=1 two, face + eye 1; eye_af_side=2 (poked live) two, face + eye 2.
Which physical eye is "eye 1" is the face library's order and needs the KP. Skips without QEMU or gdb."""
import json
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session, check_sock_path  # noqa: E402
from tools import kp_app  # noqa: E402

PATCHES = json.loads((ROOT / "tools/mods_patches.json").read_text())
AUTO_TEST = 0x40416E00      # AUTO_TEST_MODE getter (CameraModeData +0x14), docs/developers-mode.md
EYE_WORD = 0x405CD638       # FUN_405cd5ec movhi r1, #3 (EyeDetectStatus 3 = both eyes); patcher.c EYE_BOTH_STATUS
AF_WIN = 0x20042400         # AF detect unit area i at + 0x80 i: +0x0c top, +0x10 left, +0x14 height, +0x18 width
# gdb: one face with two eyes (main face block of ContrastAfService, docs/features.md 6), in the 720 x 480 AF space times
# the service's scale (+0x15d60); offsets from the flag at +0x13460: face +4..+0x10, eye 1 +0x1c..+0x28, eye 2 +0x2c..+0x38
FACE = {0x13464: 200, 0x13468: 200, 0x1346C: 260, 0x13470: 140,
        0x1347C: 40, 0x13480: 30, 0x13484: 300, 0x13488: 190,
        0x1348C: 40, 0x13490: 30, 0x13494: 380, 0x13498: 190}
GDB_FACE = ("break *0x405cd9a4\ncommands\nsilent\nset $s = *(int*)($r7+0x15d60)\nif $s == 0\nset $s = 1\nend\n"
            "set *(unsigned char*)($r7+0x13460) = 1\n"
            + "".join(f"set *(int*)($r7+{off:#x}) = {v}*$s\n" for off, v in FACE.items()) + "continue\nend\n")


def usb_plug(tmp, on):
    """Boot with AUTO_TEST_MODE on (and the usb_normal words when `on`), plug the cable; the log lines after the plug."""
    root, sd = tmp / "root", tmp / "sd"
    root.mkdir(parents=True), sd.mkdir()
    (root / "res").symlink_to((ROOT / "unpacked/res").resolve())
    mb = bytearray((ROOT / "unpacked/main.bin").read_bytes())
    struct.pack_into("<2I", mb, AUTO_TEST - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    for _, addr, size, old, new in PATCHES["usb_normal"]["patches"] if on else ():
        assert struct.unpack_from("<I", mb, addr - 0x40000000)[0] == old and size == 4, hex(addr)
        struct.pack_into("<I", mb, addr - 0x40000000, new)
    (root / "main.bin").write_bytes(mb)
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.run(2500)   # the CC scans the switches from about 1.5 s
        at = len(q.log)
        q.hold("usb")
        q.run(5000)
        return [line.encode("latin-1").decode("shift_jis", "replace") for _, line in q.log[at:]]


def windows(q, n=4):
    """The AF detect unit's first n windows as (top, left, height, width); all 0 for an unused one."""
    out = []
    for i in range(n):
        words = [int(w, 16) for line in q.qmp.hmp(f"xp /8wx {AF_WIN + 0x80 * i:#x}").splitlines() for w in line.split()[1:]]
        out.append(tuple(words[3:7]))
    return out


def half_press(q):
    at = len(q.log)
    q.hold("sws")
    assert q.wait(r"liveview: contrast AF", 15_000, at, stub=True), q.text()[-1500:]
    win = windows(q)
    q.hold("sws", False)
    q.run(500)
    return win


def agent(q, sd, line):
    at = len(q.log)
    (sd / "KPHB/AGENT.IN").write_bytes(f"{line}\r\n".encode())
    assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-1500:]
    out = (sd / "KPHB/AGENT.OUT").read_text()
    assert "err" not in out, out
    return out


def eye_af(tmp):
    """{stock, 1, 2: AF windows of a half press on the injected face}."""
    root, sd = kp_app.prepare("launcher", tmp)
    (sd / "KPHB/MODS.OFF").unlink()   # the card starts with the mods switched off
    shutil.copy2(ROOT / "mods/assets/kphb/patcher.kphb", sd / "KPHB/PATCHER.KPHB")
    (sd / "KPHB/MODS.INI").write_text("eye_af_side=1\r\n")
    sock = tmp / "gdb"
    check_sock_path(sock)
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount", args=["-gdb", f"unix:{sock},server=on,wait=off"]) as q:
        assert (done := q.wait(r"\[PATCHER\] done: ok=\d+ err=\d+", 15_000)) and done.endswith("ok=1 err=0"), done
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.run(2500)
        agent(q, sd, "setting set 0x8f 2")   # contrast-AF area: face detection
        (tmp / "face.gdb").write_text(GDB_FACE)
        gdb = subprocess.Popen(["gdb", "-batch", "-nx", "-ex", "set architecture arm", "-ex", "set pagination off",
                                "-ex", f"target remote {sock}", "-x", str(tmp / "face.gdb"), "-ex", "continue"],
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            q.run(500)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(2000)
            res = {1: half_press(q)}
            agent(q, sd, f"poke32 {EYE_WORD:#x} 0x83A01002")   # eye_af_side=2, as the Mods tab applies it live
            res[2] = half_press(q)
            agent(q, sd, f"poke32 {EYE_WORD:#x} 0x83A01003")   # the stock word
            res["stock"] = half_press(q)
            q.hold("live", False)
        finally:
            gdb.kill()
            gdb.wait()
    return res


def main():
    if not QEMU.exists() or not shutil.which("gdb"):
        print("skip: needs QEMU and gdb")
        return
    with tempfile.TemporaryDirectory(prefix="kp-modsb-") as td:
        td = Path(td)
        logs = {on: usb_plug(td / f"usb{int(on)}", on) for on in (False, True)}
        for on, log in logs.items():
            modes = [line.rsplit(" ", 1)[1] for line in log if "New Mode Id" in line]
            backend = any("Poll BackEnd Finish" in line for line in log)
            unmount = any("カードアンマウント正常終了" in line for line in log)
            print(f"usb_normal {'on' if on else 'off'}, cable plugged: modes {modes}, card handed over {backend}, "
                  f"unmount {unmount}")
            if on:
                assert modes and modes[-1] == "0" and "259" not in modes and backend and unmount, log[-20:]
            else:
                assert modes[-2:] == ["259", "1"] and not backend, log[-20:]

        res = eye_af(td / "eye")
    for k, win in res.items():
        print(f"eye_af_side {k}: AF windows (top, left, height, width) {[w for w in win if any(w)]}")
    stock, one, two = res["stock"], res[1], res[2]
    face, eye1, eye2 = stock[:3]
    assert all(stock[:3]) and not any(stock[3]), f"stock: face + both eyes {stock}"
    assert eye2[1] - eye1[1] > 150, f"eye 2 right of eye 1 (80 AF px apart) {stock}"
    assert one[:3] == [face, eye1, (0, 0, 0, 0)], f"eye_af_side=1: face + eye 1 {one}"
    assert two[:3] == [face, eye2, (0, 0, 0, 0)], f"eye_af_side=2: face + eye 2 {two}"
    print("qemu mods behaviour ok: usb_normal hands a plugged cable to USB (MSC) under AUTO_TEST_MODE; "
          "eye_af_side 1/2 measure the face and one eye, stock both eyes")


if __name__ == "__main__":
    main()
