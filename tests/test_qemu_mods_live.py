"""Runtime mods turned on and off live (QEMU), as `./kp e2e mods` does on the KP: a stock boot (no MODS.INI), then over
the emulator link every mod of tools/mods_patches.json but the boot-only ones is turned on with the agent's poke32
(each word checked to hold stock first, read back after), then all at once; the camera still reaches live view and
takes a picture with them on; then every mod off again, RAM back to stock. What a mod changes in a picture is not
checked here (that needs camera settings: docs/kp-e2e.md). Run: .venv/bin/python -I tests/test_qemu_mods_live.py.
Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_e2e, kp_usb, mods_ini  # noqa: E402

if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
mods = [m for m in mods_ini.live() if m[0] not in kp_e2e.BOOT_ONLY]
assert len(mods) >= 14, [m[0] for m in mods]   # 14 since movie_progressive was retired
with tempfile.TemporaryDirectory(prefix="kp-modlive-") as td:
    root, sd = kp_app.prepare("launcher", Path(td))
    (sd / "KPHB/MODS.INI").unlink()   # no mods at boot: this test turns them on live
    (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
    sock = Path(td) / "hl.sock"
    with Session(sdcard=sd, root=root, lens="kaf", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
        assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            kp_e2e.cmd = lambda *lines: cam.kphb_cmd(list(lines))   # the e2e helpers over the emulator link
            for key, _, _, patches in mods:
                assert kp_e2e.mod_state(patches) == "off", key
                kp_e2e.mod_set(patches, True)
                assert kp_e2e.mod_state(patches) == "on", key
                kp_e2e.mod_set(patches, False)
                assert kp_e2e.mod_state(patches) == "off", key
            for _, _, _, patches in mods:
                kp_e2e.mod_set(patches, True)
            at = len(q.log)
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
            q.run(1000)
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 8000, at), q.text()[-1500:]
            q.run(800)
            at = len(q.log)
            q.hold("sws"); q.run(800); q.hold("swr"); q.run(300); q.hold("swr", False); q.hold("sws", False)
            assert q.wait(r"New Mode Id 4$", 30_000, at), q.text()[-1500:]
            q.run(2500)
            for key, _, _, patches in mods:
                kp_e2e.mod_set(patches, False)
                assert kp_e2e.mod_state(patches) == "off", key
            assert cam.kphb_info()["gui_mode"] in (1, 4), cam.kphb_info()
    assert len(list(sd.rglob("*.JPG"))) == 1
print(f"qemu mods live ok: {len(mods)} mods each on and off live, all on through live view and a shot, all off again")
