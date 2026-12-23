"""The agent's controls and guards over the emulator link (docs/usb-live.md, "Keys, levers and dials" and "Agent guards"):
- `live` and `movie` are positions of the still / LV / movie lever (levels, not buttons): `hold live` enters live view
  (2 -> 3) and it stays, `release live` gives the lever back to the hardware (still: mode 1); `hold movie` enters movie
  standby without recording; with composition adjustment on (setting 0x98 = 1) `hold live` opens mode 12 first.
- `dial md N` / `dial sfd N` hold the position only until the physical dial moves (QEMU's dial), then the agent ends the
  CC's record (0xFF) and the physical dial owns it again; `dial rd 1` steps still work.
- KPHB_POKE refuses a range that crosses the end of DRAM before writing any of it; an FS_WRITE left open is closed by
  the next FS_WRITE; `usbstop` + `usbstart` over PTP answer at once and restart the session after the reply; CMD_RES
  keeps the PTP result when an AGENT.IN script runs after it; KPHB_FRAME's OSD hash follows a screen change and then
  settles (0 OSD bytes); `framebench` and `osdstat` answer.
Skips without a QEMU build."""
import re
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

BLOCK = 0x41300020   # the switch block the CC sends the DC (emu/kp/keys.py)


def modes(q, at):
    q.run(200)   # collect the log
    return [int(m.group(1)) for _, line in q.log[at:] if (m := re.search(r"New Mode Id (\d+)$", line))]


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-agentctl-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 20_000), q.text()[-1500:]
            q.run(2000)   # the CC scans keys from about 1.5 s of guest time
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                mode = lambda: cam.kphb_info()["gui_mode"]  # noqa: E731

                # 1. The lever: live view while `live` is held, back to the lever's position (still) on release
                at = len(q.log)
                assert "hold ok live" in cam.kphb_cmd(["hold live", "sleep 6000"])
                assert modes(q, at) == [2, 3] and mode() == 3, modes(q, at)
                q.run(10_000)
                assert mode() == 3 and modes(q, at) == [2, 3], f"live view did not stay: {modes(q, at)}"
                assert cam.kphb_frame(0x01)["lv_len"], "no LV picture while held"
                at = len(q.log)
                assert "release ok live" in cam.kphb_cmd(["release live", "sleep 2000"])
                assert modes(q, at) == [1] and mode() == 1, modes(q, at)
                at = len(q.log)
                cam.kphb_cmd(["hold movie", "sleep 6000"])
                movie = modes(q, at)
                assert movie and movie[-1] == 3 and mode() == 3, movie
                cam.kphb_cmd(["release movie", "sleep 2000"])
                assert mode() == 1, modes(q, at)
                print(f"lever ok: hold live 2 -> 3 for 16 s, release -> 1; hold movie {movie}, release -> 1")

                # 2. Mode dial and smart function dial: held until QEMU's (physical) dial moves
                q.qom_set("/machine/kp-keys", "dial", 1)   # P
                q.run(300)
                out = cam.kphb_cmd(["dial md 4", "sleep 300"])   # the firmware's index 4 = Av (code 6)
                assert "until the physical dial moves" in out, out
                assert cam.kphb_peek(BLOCK + 2, 1)[0] & 0xF == 6, cam.kphb_peek(BLOCK + 2, 1).hex()
                q.run(500)
                assert cam.kphb_peek(BLOCK + 2, 1)[0] & 0xF == 6, "agent md did not hold"
                at = len(q.log)
                q.qom_set("/machine/kp-keys", "dial", 15)   # M by hand
                assert q.wait(r"\[AGENT\] dial 0x0e: physical dial moved", 2000, at), q.text()[-1500:]
                q.run(300)
                assert cam.kphb_peek(BLOCK + 2, 1)[0] & 0xF == 15, "physical dial masked after the agent's md"
                q.qom_set("/machine/kp-keys", "dial", 1)
                q.run(300)
                assert cam.kphb_peek(BLOCK + 2, 1)[0] & 0xF == 1
                sfd0 = cam.kphb_peek(BLOCK + 11, 1)[0]
                assert "until the physical dial moves" in cam.kphb_cmd(["dial sfd 5", "sleep 300"])   # 5 = HDR (SW_sfd takes a function, not a position)
                assert cam.kphb_peek(BLOCK + 11, 1)[0] != sfd0
                at = len(q.log)
                q.qom_set("/machine/kp-keys", "sfd", 3)
                assert q.wait(r"\[AGENT\] dial 0x2f: physical dial moved", 2000, at), q.text()[-1500:]
                q.qom_set("/machine/kp-keys", "sfd", 7)
                q.run(300)
                assert cam.kphb_peek(BLOCK + 11, 1)[0] == sfd0, "physical sfd masked"
                assert "dial ok rd 1" in cam.kphb_cmd(["dial rd 1"])
                print("dials ok: md and sfd held until the physical dial moved, then hardware again; rd steps")

                # 3. KPHB_POKE: a range crossing the end of DRAM is refused whole (two receive chunks)
                addr = 0x80000000 - 0x10000
                before = cam.kphb_peek(addr, 0x100)
                try:
                    cam.call("KphbPoke", (addr, 1), send=b"\xa5" * 0x20000, timeout=30_000)
                    raise AssertionError("POKE across 0x80000000 was accepted")
                except kp_usb.PtpError as e:
                    assert "0x200f" in str(e), e
                assert cam.kphb_peek(addr, 0x100) == before, "POKE wrote part of a refused range"

                # 4. FS_WRITE whose data phase never came: the next FS_WRITE closes the handle
                cam.kphb_fs_path("C:\\KPHB\\LEFT.BIN", 0)
                cam.tid += 1
                cam._write(kp_usb.container(kp_usb.CMD, kp_usb.OP["KphbFsWrite"], cam.tid, (0, 0)), timeout=5000)
                at = len(q.log)
                try:
                    cam.call("KphbFsWrite", (0, 0), send=b"left", timeout=10_000)   # drops the orphan's response (tid check)
                except kp_usb.PtpError:
                    pass
                assert q.wait(r"\[AGENT\] closed a leftover FS_WRITE handle", 3000, at), q.text()[-1500:]
                cam.kphb_fs_write("C:\\KPHB\\LEFT.BIN", b"after")
                assert cam.kphb_fs_read("C:\\KPHB\\LEFT.BIN") == b"after"
                cam.kphb_fs_delete("C:\\KPHB\\LEFT.BIN")

                # 5. CMD_RES keeps the PTP result while an AGENT.IN script runs after it
                assert "id ptp-1" in cam.kphb_cmd(["id ptp-1"])
                at = len(q.log)
                (sd / "KPHB/AGENT.IN").write_bytes(b"id file-1\r\n")
                assert q.wait(r"\[AGENT\] done", 5000, at), q.text()[-1500:]
                _, res = cam.call("KphbCmdRes", (0, 0x8000))
                assert res.startswith(b"id ptp-1"), res

                # 5b. `setting get` reads the store all UserDataService instances share. A change in the control panel
                #     (Custom Image, 0xe6) goes through the GUI's instance; the copy of factory + 4, which the getter
                #     reads by default, lags until the scheduler's next sync (about 0.1 s).
                def u32(a):
                    return int.from_bytes(cam.kphb_peek(a, 4), "little")
                svc = u32(0x4105C808 + 4)
                store, copy, at = u32(svc + 0x10), svc + 0x18, 0x97A + 0xE6   # slot 0 = P
                assert (store, u32(svc + 0x58E4)) == (0x410844AC, 0x4100FE9C), "kphb_setting.h"
                old = cam.kphb_peek(store + at, 1)[0]
                out = cam.kphb_cmd(["press info", "sleep 1200", "dial rd 1"]
                                   + ["setting get 0xe6", f"peek {copy + at:#x} 1", "sleep 4"] * 60)
                got = [int(v) for v in re.findall(r"setting ok 0x\w+ \((\d+)\)", out)]
                copies = [int(v, 16) for v in re.findall(r"^\s+[0-9a-fA-F]{8}: (\w\w)", out, re.M)]
                new = got[-1]
                assert len(got) == len(copies) == 60 and new != old and copies[-1] == new, out
                stale = sum(g == new and c == old for g, c in zip(got, copies))
                assert stale, f"no stale copy seen: {list(zip(got, copies))}"
                assert got == sorted(got, key=lambda v: v == new) and got.index(new) < copies.index(new), list(zip(got, copies))
                cam.kphb_cmd(["dial rd -1", "sleep 500", "press info", "sleep 1200"])
                assert cam.kphb_peek(store + at, 1)[0] == old and mode() == 1
                q.qom_set("/machine/kp-keys", "dial", 2)   # U1: its own block (slot 2)
                q.run(1500)
                u1 = cam.kphb_peek(store + 2 * 0x70E + at, 1)[0]
                assert u1 != old and f"({u1})" in cam.kphb_cmd(["setting get 0xe6"]), (old, u1)
                frame = cam.call("KphbFrame", (0x80, 0, 0))[1]   # the exposure trailer: 8 settings of the mode in use at +19
                block = cam.kphb_peek(store + 2 * 0x70E + 0x97A, 0x1AE)
                want = bytes(block[i] for i in (0x32, 0x69, 0x8F, 0xD2, 0xD3, 0xD6, 0xD7, 0xE6))
                assert frame[5] & 2 and frame[-28] & 32 and frame[-9:-1] == want, (frame[-28:].hex(), want.hex())
                q.qom_set("/machine/kp-keys", "dial", 1)
                q.run(1500)
                assert f"({old})" in cam.kphb_cmd(["setting get 0xe6"])
                print(f"settings ok: panel change {old} -> {new} read at once, the instance's copy was stale in {stale} of 60 samples")

                # 6. KPHB_LOG is fed by the agent loop alone and still carries the firmware's lines
                _, text = cam.kphb_log(0)
                assert "New Mode Id" in text, text[-500:]

                # 7. KPHB_FRAME: the OSD hash follows a change and settles again
                f = cam.kphb_frame(0x0E)
                h0, h1 = f["osd0_hash"], f["osd1_hash"]
                assert cam.kphb_frame(0x0E, h0, h1)["bytes"] == 48
                cam.kphb_cmd(["press menu", "sleep 1000"])
                f = cam.kphb_frame(0x0E, h0, h1)
                assert f["osd0_len"] or f["osd1_len"], "menu opened, no OSD sent"
                for _ in range(10):
                    f = cam.kphb_frame(0x0E, f["osd0_hash"], f["osd1_hash"])
                assert f["bytes"] == 48, "OSD hash did not settle"
                cam.kphb_cmd(["press menu", "sleep 800"])
                print(cam.kphb_cmd(["framebench", "osdstat"]).strip())

                # 8. usbstop + usbstart over PTP: the reply first, then the restart
                at = len(q.log)
                t0 = time.monotonic()
                out = cam.kphb_cmd(["usbstop", "usbstart"])
                assert out.count("ok deferred") == 2 and time.monotonic() - t0 < 5, out
                assert q.wait(r"\[AGENT\] USB PTP session ended", 8000, at), q.text()[-1500:]
                assert q.wait(r"\[AGENT\] USB PTP session start", 8000, at), q.text()[-1500:]
                q.run(500)
                assert cam.kphb_info()["usb_state"] == 1

                # 9. Composition adjustment on (setting 0x98, per user mode): the lever opens mode 12 first. Last: QEMU
                #    does not model the sensor shift, so the GUI stays in mode 12 (active mode 0) and OK does nothing.
                at = len(q.log)
                cam.kphb_cmd(["setting set 0x98 1", "hold live", "sleep 3000"])
                assert 12 in modes(q, at), f"composition adjust on: {modes(q, at)}"
                cam.kphb_cmd(["release live", "setting set 0x98 0"])
        movies = sorted(p.name for p in sd.rglob("*") if p.suffix.upper() in (".MOV", ".MP4", ".AVI"))
        assert not movies, f"the movie lever recorded: {movies}"
    print("qemu agent ctl ok: lever, dials handed back, POKE range, FS_WRITE leftover, CMD_RES, log, OSD hash, usbstop over PTP")


if __name__ == "__main__":
    main()
