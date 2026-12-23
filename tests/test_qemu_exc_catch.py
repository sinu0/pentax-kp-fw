"""AGENT.KPHB exception catcher over the emulator link (QEMU): `crashtest` (a task faults in agent code) and `crashtest fw`
(a task faults inside a firmware function) each park only the faulting task; the agent keeps answering, the GUI keeps
running, the resident menu shows each fault on a blue screen (closed with MENU), [CRASH] lines reach the log ring and C:\\KPHB\\CRASH.TXT holds the last record. Then the stock path is unchanged
for what is not caught: no `Exception detected` dump appears. Run: .venv/bin/python -I tests/test_qemu_exc_catch.py.
Skips without a QEMU build."""
import os
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session
from tools import kp_app, kp_usb

if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
FW_PC = 0x406ED150   # the word `crashtest fw` faults in (fw 1.31)
with tempfile.TemporaryDirectory(prefix="kp-exc-") as td:
    root, sd = kp_app.prepare("launcher", Path(td))
    (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
    # two mods; patch32 rewrites the faulting firmware word with itself, so the record must name it
    shutil.copy2(ROOT / "mods/assets/kphb/patcher.kphb", sd / "KPHB/PATCHER.KPH")
    old = struct.unpack_from("<I", (root / "main.bin").read_bytes(), FW_PC - 0x40000000)[0]
    (sd / "KPHB/MODS.INI").write_text(f"zebra_high=235\r\npatch32={FW_PC:#x},{old:#x},{old:#x}\r\n")
    sock = Path(td) / "hl.sock"
    with Session(sdcard=sd, root=root, lens="kaf", args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
        assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
        assert any("exception catcher on" in l for _, l in q.log), q.text()[-1500:]
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            seen = []
            for arg, where in (("", "KPHB module"), ("fw", "firmware")):
                at = len(q.log)
                r = cam.kphb_cmd([f"crashtest {arg}".strip()]).strip()
                assert "ok task" in r, r
                tid = re.search(r"ok task (\d+)", r).group(1)
                assert q.wait(rf"\[CRASH\] task {tid} parked", 5000, at), q.text()[-2000:]
                head = next(l for _, l in q.log[at:] if "[CRASH] data abort" in l)
                print(head)
                dfar = int(re.search(r"dfar ([0-9a-f]{8})", head).group(1), 16)
                assert f"({where}) task {tid}" in head and dfar < 0x10000, head   # agent: 0x34; firmware: 0x30 + a field offset
                assert q.wait(r"\[MENU\] showing a caught crash", 3000, at), q.text()[-1500:]   # the blue screen
                q.run(500)
                if os.environ.get("KP_SHOTS"):
                    q.screendump(Path(os.environ["KP_SHOTS"]) / f"bsod-{arg or 'kphb'}.png")
                q.press("menu", 200)
                assert q.wait(r"\[MENU\] close", 3000, at), q.text()[-1500:]
                q.run(800)
                info = cam.kphb_info()                # the agent still answers, the GUI still runs
                # shortcut: the stock GUI also gets the MENU that closes the screen (as for the launcher menu) and opens
                # its own menu (74); MENU again leaves it
                if info["gui_mode"] == 74:
                    q.press("menu", 150)
                    q.run(800)
                    info = cam.kphb_info()
                assert info["gui_mode"] == 1, info
                seq, text = cam.kphb_log(0)
                seen.append(text.count("[CRASH] data abort"))
                record = text[text.rindex("[CRASH] data abort"):]
                assert "[CRASH] mods on: zebra_high, patch32" in record, record
                assert ("pc is in words patched by mod patch32" in record) == (arg == "fw"), record
            q.run(500)
            crash = (sd / "KPHB/CRASH.TXT").read_text()
            assert "(firmware)" in crash and "parked" in crash, crash
            assert "mods on: zebra_high, patch32" in crash and len(crash) < 1024, crash   # MENU copies 1023 bytes
            print(crash)
            assert "mods off at the next start" in crash and (sd / "KPHB/BOOTING").exists(), "a caught fault must leave the boot mark (safe mode next)"
        assert not any("Exception detected" in l for _, l in q.log), "the stock handler ran"
    assert seen == [1, 2], seen
    print("qemu exception catcher ok: a fault in agent code and one in firmware code each parked only their task; "
          "the agent answered after both; [CRASH] lines in the log ring; CRASH.TXT written")
