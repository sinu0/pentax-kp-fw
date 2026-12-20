"""Relocated KPHB modules (QEMU): the firmware's memory pool also hands out the old fixed app slots 0x48000000..
0x49C00000 (on the KP movie buffers overwrote MENU's code there, 2026-11-27), so the RAM loader moves itself, AGENT
and MENU into pool blocks (KPHB_FLAG_RELOC). Checks: the agent's `kphb` table puts all three outside the old slots;
`./kp e2e` finds the fault catcher and the code through it (c_catcher, module_intact); MENU opens in movie standby
and closes again; LV -> movie -> LV, which hung the emulator while the modules sat in the slots, runs on and leaves
their code unchanged. Run: .venv/bin/python -I tests/test_qemu_kphb_reloc.py. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_e2e, kp_usb  # noqa: E402

if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
SLOTS = range(0x48000000, 0x49C00000)
with tempfile.TemporaryDirectory(prefix="kp-reloc-") as td:
    root, sd = kp_app.prepare("launcher", Path(td))
    (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
    sock = Path(td) / "hl.sock"
    with Session(sdcard=sd, root=root, lens="kaf", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
        assert q.wait(r"\[MENU\] resident", 30_000), q.text()[-1500:]
        assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            kp_e2e.cmd = lambda *lines: cam.kphb_cmd(list(lines))
            kp_e2e.card_file = lambda path: (sd / path.split("\\", 1)[1].replace("\\", "/")).read_bytes()
            shared, mods = kp_e2e.kphb_where()
            assert {"LOADER", "AGENT", "MENU"} <= set(mods), mods
            for name, (base, size) in mods.items():
                assert base % 0x10000 == 0 and base not in SLOTS and base + size - 1 not in SLOTS, (name, hex(base))
            assert shared not in SLOTS, hex(shared)
            print("  modules:", ", ".join(f"{k} {b:#x}" for k, (b, _) in mods.items()))
            print("  catcher:", kp_e2e.c_catcher())

            def intact():
                for name in ("AGENT", "MENU"):
                    ok, where = kp_e2e.module_intact(name, f"{name}.KPHB")
                    assert ok, where
            intact()

            def lever(key, mode=3):
                at = len(q.log)
                q.hold(key)
                assert q.wait(rf"New Mode Id {mode}$", 20_000, at), q.text()[-1500:]
                q.run(1500)
            lever("live")                        # LV -> movie -> LV: hung QEMU with the modules in the slots
            q.hold("live", False)
            lever("movie")
            at = len(q.log)                      # the menu in movie standby (crashed on the KP)
            q.hold("green"); q.hold("afstart")
            assert q.wait(r"\[MENU\] open", 4000, at), q.text()[-1500:]
            q.hold("green", False); q.hold("afstart", False)
            q.run(1000)
            q.hold("menu"); q.run(300); q.hold("menu", False)
            assert q.wait(r"\[MENU\] close", 5000, at), q.text()[-1500:]
            q.run(1000)
            q.hold("movie", False)
            lever("live")
            q.hold("live", False)
            assert q.wait(r"New Mode Id 1$", 20_000, len(q.log) - 50), q.text()[-1500:]
            q.run(1000)
            assert "[CRASH]" not in q.text(), q.text()[-2000:]
            assert "ok" in kp_e2e.cmd("ping"), "the agent stopped answering"
            intact()
print("qemu kphb reloc ok: loader, AGENT and MENU in pool blocks, catcher and code found through `kphb`, "
      "menu in movie standby, LV -> movie -> LV with the modules unchanged")
