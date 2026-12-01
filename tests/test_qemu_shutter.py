"""A shot by the agent's keys (KPHB_CMD async `hold sws`, `hold swr`, `release swr`, `release sws`, as KP Studio
sends it) leaves the camera as a shot by QEMU's own keys (kp-keys, the hardware path) does: the GUI goes 259 -> 4 -> 1
in about the same guest time, the file is on the card, and the physical keys work afterwards (QEMU MENU -> mode 74),
also after an agent `press menu`.
Before the fix the agent sent 1 for down and 0 for up and never ended the CC's emulation: `release swr` drove P0.5
low for ever (a held full press), the GUI stayed on 259 and no key worked (docs/kp-shots.md, "Shutter over PTP").
Skips without a QEMU build."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

SHOT = ["hold sws", "sleep 400", "hold swr", "sleep 150", "release swr", "release sws"]


def modes(q, at):
    return [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"New Mode Id (\d+)$", line))]


def shot(q, fire, what):
    """Fire, wait until the GUI is back on mode 1; the modes on the way and the guest ms it took."""
    at, t0 = len(q.log), q.guest_ms()
    fire()
    assert q.wait(r"New Mode Id 259$", 5_000, at), f"{what}: no capture\n{q.text()[-1500:]}"
    assert q.wait(r"New Mode Id 1$", 15_000, at), f"{what}: the GUI did not come back, modes {modes(q, at)}\n{q.text()[-1500:]}"
    ms = q.guest_ms() - t0
    q.run(1500)
    print(f"{what}: modes {modes(q, at)}, back on mode 1 after {ms} guest ms")
    return modes(q, at), ms


def menu_twice(q, what):
    at = len(q.log)
    q.press("menu", 150)
    assert q.wait(r"New Mode Id 74$", 3_000, at), f"{what}: QEMU MENU does nothing, modes {modes(q, at)}\n{q.text()[-1500:]}"
    q.run(500)
    q.press("menu", 150)
    assert q.wait(r"New Mode Id 1$", 3_000, at), f"{what}: QEMU MENU did not close the menu\n{q.text()[-1500:]}"
    q.run(500)


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-shutter-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link, mode="icount") as q:   # deterministic guest time: a loaded host starves MTTCG
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 20_000), q.text()[-1500:]
            q.run(2000, turbo=True)   # the CC scans keys from about 1.5 s of guest time

            def qemu_keys():
                q.hold("sws"); q.run(400); q.hold("swr"); q.run(150); q.hold("swr", False); q.hold("sws", False)
            hw, hw_ms = shot(q, qemu_keys, "QEMU keys")

            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                ag, ag_ms = shot(q, lambda: cam.kphb_cmd(SHOT, async_run=True), "agent keys")
                assert ag == hw == [259, 4, 1], (hw, ag)
                assert ag_ms < hw_ms * 1.5 + 1000, f"agent shot took {ag_ms} guest ms, QEMU keys {hw_ms}"
                out = cam.kphb_cmd(["ping"], timeout=300)
                assert "mode=1" in out, out
                menu_twice(q, "after the agent shot")

                at = len(q.log)
                assert "press ok menu" in cam.kphb_cmd(["press menu", "sleep 800", "press menu", "sleep 800"], timeout=300)   # host s: icount
                q.wait(r"New Mode Id 1$", 3_000, at)   # the menu closes some guest time after the agent's reply
                assert modes(q, at)[-2:] == [74, 1], modes(q, at)
                menu_twice(q, "after agent press menu")   # the agent's press did not leave MENU masked
        files = sorted(f"{p.parent.name}/{p.name}" for p in sd.rglob("IMGP*"))
        # one folder, as on the KP: a folder dated other than the clock's day made every shot open a new one (kp-stub-files FAT_DATE)
        assert files == ["100_0101/IMGP0001.JPG", "100_0101/IMGP0002.JPG"], files
    print(f"qemu shutter ok: agent keys 259 -> 4 -> 1 in {ag_ms} guest ms (QEMU keys {hw_ms}), 2 files in one folder, keys work after")


if __name__ == "__main__":
    main()
