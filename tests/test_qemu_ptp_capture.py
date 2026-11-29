"""QEMU evaluation of:
1. Firmware shutter-readiness flags (StateInformationService + ReleaseService) across PowerHold sleep/wake.
2. Stock Pentax vendor PTP capture ops: 0x9001 SetPentaxVendorMode, 0x9011 InitiatePentaxCapture
   (simple path P4=0 and full path P4=1), 0x9012 TerminatePentaxCapture, and 0x9008 GetPentaxMainImage.

Runs over the emulator hostlink (mode=icount for deterministic guest timing).
Skips without a QEMU build.
"""
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

REGISTRY = 0x41049D84      # CameraInformationServiceFactory; +0x08 StateInfo, +0x54 DspStateInfo
STATE_VT = 0x40E200FC      # StateInformationService vtable; bufs +0x04, idx +0x0c, 6 bytes
DSP_STATE_VT = 0x40E25340  # DspStateInformationService vtable; bufs +0x14, idx +0x1c, 15 bytes
REL_FACTORY = 0x410543AC   # ReleaseServiceFactory; +0x04 ReleaseService*
REL_VT = 0x40E07D40        # ReleaseService vtable; +0x38 busy, +0x39/+0x3a/+0x3b ready flags
VMODE = 0x4104D4D4         # PtpCameraModeControl; +0x18 vendor mode on
MODEL = 78380              # *0x412fff14, P2 of 0x9001


def u32(b, o=0):
    return struct.unpack_from("<I", b, o)[0]


def ptp(cam, code, params=(), send=None, poke_vmode=False):
    """Raw PTP transaction over the emulator hostlink.
    poke_vmode works around the emulator-link responder-reset artifact (see test_qemu_lvjpeg.py)."""
    if poke_vmode:
        cam.kphb_poke(VMODE + 0x18, b"\x01")
    cam.tid += 1
    cam._write(kp_usb.container(kp_usb.CMD, code, cam.tid, params))
    if send is not None:
        cam._write(kp_usb.container(kp_usb.DATA, code, cam.tid, payload=send))
    data = b""
    while True:
        kind, rcode, body, _tid = cam._read_container()
        if kind == kp_usb.DATA:
            data += body
        elif kind == kp_usb.RESP:
            return rcode, data


def peek_readiness(cam):
    reg = cam.kphb_peek(REGISTRY, 0x58)
    st_svc = u32(reg, 0x08)
    sh = cam.kphb_peek(st_svc, 16)
    assert u32(sh, 0) == STATE_VT, hex(u32(sh, 0))
    sidx = u32(sh, 12)
    sbuf = u32(sh, 4 + 4 * ((~sidx & 1) if (sidx & 0x8000) else (sidx & 1)))
    st = cam.kphb_peek(sbuf + 4, 6)

    ds_svc = u32(reg, 0x54)
    dh = cam.kphb_peek(ds_svc, 0x20)
    assert u32(dh, 0) == DSP_STATE_VT, hex(u32(dh, 0))
    didx = u32(dh, 0x1C)
    dbuf = u32(dh, 0x14 + 4 * ((~didx & 1) if (didx & 0x8000) else (didx & 1)))
    ds = cam.kphb_peek(dbuf + 4, 0x0F)

    rel_ptr = u32(cam.kphb_peek(REL_FACTORY + 4, 4))
    assert u32(cam.kphb_peek(rel_ptr, 4)) == REL_VT
    rel = cam.kphb_peek(rel_ptr + 0x38, 6)
    return {
        "state": st,
        "ph_on": bool(st[0] & 0x80),
        "af_ok": bool(st[0] & 0x20),
        "busy_11": bool(st[2] & 0x40),
        "cc_inhibit": bool(st[4] & 0x80),
        "lv_af": bool(st[5] & 0x40),
        "dsp_mode": ds[0],
        "dsp_1c": bool(ds[6] & 0x02),
        "rel_busy": rel[0],
        "rel_ready": (rel[1], rel[2], rel[3]),
        "rel_reenter": rel[4],
    }


def mode_after(q, cam, want, ms=5000):
    for _ in range(ms // 250):
        q.run(250)
        if cam.kphb_info()["gui_mode"] == want:
            return want
    return cam.kphb_info()["gui_mode"]


def sd_imgs(sd):
    return sorted(p.name for p in sd.rglob("IMGP*"))


def get_handles(cam):
    rc, data = ptp(cam, 0x1007, (0xFFFFFFFF, 0, 0))
    assert rc == 0x2001 and len(data) >= 4, (hex(rc), len(data))
    n = u32(data, 0)
    return [u32(data, 4 + i * 4) for i in range(n)]


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    tmp_parent = ROOT / "ext/tmp"
    tmp_parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kp-ptpcap-", dir=tmp_parent) as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link, mode="icount") as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 25_000), q.text()[-1500:]
            q.run(2000, turbo=True)
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                assert mode_after(q, cam, 1) == 1

                # --- Part 1: Firmware readiness signal across PowerHold sleep -> wake -> shot ---
                r_awake = peek_readiness(cam)
                assert r_awake["ph_on"] and r_awake["cc_inhibit"] and not r_awake["lv_af"], r_awake
                assert r_awake["rel_busy"] == 0 and r_awake["rel_ready"] == (1, 1, 1), r_awake
                print(f"[1] awake mode 1: ph_on={r_awake['ph_on']} cc_inhibit={r_awake['cc_inhibit']} rel={r_awake['rel_ready']}")

                at = len(q.log)
                assert q.wait(r"PH ON->OFF\.", 20_000, at), "QEMU did not reach PH ON->OFF"
                q.run(400)
                r_sleep = peek_readiness(cam)
                assert not r_sleep["ph_on"] and r_sleep["cc_inhibit"], r_sleep
                print(f"[1] asleep (PH off): ph_on={r_sleep['ph_on']} cc_inhibit={r_sleep['cc_inhibit']}")

                # Wake with hold sws and poll readiness until ph_on && !cc_inhibit && rel_ready
                at = len(q.log)
                cam.kphb_cmd(["hold sws"])
                r_wake = None
                for _ in range(20):
                    q.run(150)
                    r = peek_readiness(cam)
                    if r["ph_on"] and not r["cc_inhibit"] and not r["busy_11"] and r["rel_busy"] == 0 and r["rel_ready"] == (1, 1, 1):
                        r_wake = r
                        break
                assert r_wake is not None, f"readiness never cleared after hold sws: {peek_readiness(cam)}"
                print(f"[1] ready after hold sws: ph_on={r_wake['ph_on']} af_ok={r_wake['af_ok']} cc_inhibit={r_wake['cc_inhibit']}")

                # Fire release while sws is already held and ready
                at_shot = len(q.log)
                cam.kphb_cmd(["hold swr", "sleep 150", "release swr", "release sws"], async_run=True)
                assert q.wait(r"New Mode Id 259$", 5_000, at_shot), "key shot from sleep did not start"
                assert q.wait(r"New Mode Id 1$", 15_000, at_shot), "key shot did not return to mode 1"
                q.run(1000)
                imgs1 = sd_imgs(sd)
                assert len(imgs1) == 1, imgs1
                # Physical MENU works after key shot
                at_m = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 74$", 3_000, at_m), "MENU failed after key shot"
                q.run(500)
                at_m2 = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 1$", 3_000, at_m2)
                q.run(500)
                print(f"[1] key shot from PH-off + readiness poll OK: {imgs1}, physical MENU works")

                # --- Part 2: Stock PTP 0x9001 / 0x9011 / 0x9012 / 0x9008 ---
                # 2a. Vendor mode ON (simple path P4=0): kills LCD/GUI (mode 0) and physical keys
                rc, _ = ptp(cam, 0x9001, (0xD, MODEL, 1, 0, 0))
                assert rc == 0x2001, hex(rc)
                assert mode_after(q, cam, 0, 4000) == 0
                q.press("menu", 150)
                q.run(600)
                q.press("info", 150)
                q.run(600)
                assert cam.kphb_info()["gui_mode"] == 0, "keys unexpectedly worked in vendor mode"
                r_vend = peek_readiness(cam)
                assert r_vend["dsp_mode"] == 1 and r_vend["rel_ready"][0] == 0, r_vend

                # Simple path 0x9011 in mode 0: answers 0x2001 but takes no photo
                rc, _ = ptp(cam, 0x9011, (0, 0, 0, 0), poke_vmode=True)
                assert rc == 0x2001, hex(rc)
                q.run(2500)
                assert sd_imgs(sd) == imgs1, f"unexpected file from simple 0x9011 in mode 0: {sd_imgs(sd)}"
                print("[2a] 0x9001(P4=0) -> gui=0 (LCD/MENU/INFO dead, Rel+0x39=0); 0x9011 simple -> 0x2001, no shot")

                # Vendor mode OFF leaves GUI stuck on mode 0 until camctl_setcammode 0
                rc, _ = ptp(cam, 0x9001, (0xD, MODEL, 0, 0, 0), poke_vmode=True)
                assert rc == 0x2001, hex(rc)
                q.run(1000)
                q.press("menu", 150)
                q.run(600)
                assert cam.kphb_info()["gui_mode"] == 0, "GUI recovered on its own after vendor off"
                assert "setcammode complete" in cam.kphb_cmd(["shell camctl_setcammode 0"])
                assert mode_after(q, cam, 1, 4000) == 1
                at_m = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 74$", 3_000, at_m)
                q.run(500)
                at_m2 = len(q.log)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 1$", 3_000, at_m2)
                q.run(500)
                print("[2a] 0x9001 off leaves gui=0 dead; camctl_setcammode 0 restores gui=1 and MENU")

                # 2b. Full path (P4=1): mode 0 -> no shot; status screen (after camctl_setcammode 0)? check!
                rc, _ = ptp(cam, 0x9001, (0xD, MODEL, 1, 1, 0))
                assert rc == 0x2001, hex(rc)
                assert mode_after(q, cam, 0, 4000) == 0
                rc, _ = ptp(cam, 0x9011, (0, 2, 0, 0), poke_vmode=True)
                assert rc == 0x2001, hex(rc)
                q.run(1000)
                rc_t, _ = ptp(cam, 0x9012, (1,), poke_vmode=True)
                assert rc_t == 0x2001, hex(rc_t)
                q.run(2000)
                assert sd_imgs(sd) == imgs1, f"unexpected file from full 0x9011 in mode 0: {sd_imgs(sd)}"
                print("[2b] 0x9001(P4=1) + 0x9011 full (0,2) in mode 0 -> 0x2001, no shot")

                # 2c. Full path from status screen (restore gui=1 via camctl_setcammode 0 while vendor mode stays on)
                assert "setcammode complete" in cam.kphb_cmd(["shell camctl_setcammode 0"])
                assert mode_after(q, cam, 1, 4000) == 1
                at_s = len(q.log)
                rc, _ = ptp(cam, 0x9011, (0, 2, 0, 0), poke_vmode=True)
                q.run(1500)
                rc_t, _ = ptp(cam, 0x9012, (1,), poke_vmode=True)
                q.run(2500)
                imgs_after_st = sd_imgs(sd)
                assert len(imgs_after_st) == len(imgs1) + 1, (imgs1, imgs_after_st)
                print(f"[2c] 0x9011 full (0,2) from forced gui=1 -> {rc:#x}, 0x9012->{rc_t:#x}, gui={cam.kphb_info()['gui_mode']}, imgs={imgs_after_st}")

                # 2d. Full path from Remote LV (0xD035=1, mode 14) -> SHOOTS!
                rc_lv, _ = ptp(cam, 0x1016, (0xD035,), send=b"\x01", poke_vmode=True)
                assert rc_lv == 0x2001, hex(rc_lv)
                assert mode_after(q, cam, 14, 5000) == 14
                at_lv = len(q.log)
                rc, _ = ptp(cam, 0x9011, (0, 2, 0, 0), poke_vmode=True)
                assert rc == 0x2001, hex(rc)
                assert q.wait(r"New Mode Id 259$", 5_000, at_lv), "0x9011 full in remote LV did not fire"
                assert q.wait(r"New Mode Id 14$", 12_000, at_lv), "0x9011 full in remote LV did not return to mode 14"
                rc_t, _ = ptp(cam, 0x9012, (1,), poke_vmode=True)
                assert rc_t == 0x2001, hex(rc_t)
                q.run(1000)
                imgs_after_lv = sd_imgs(sd)
                assert len(imgs_after_lv) == len(imgs_after_st) + 1, (imgs_after_st, imgs_after_lv)
                print(f"[2d] 0x9011 full (0,2) in remote LV (mode 14) SHOT OK -> {imgs_after_lv}")

                # 2e. Check 0x9008 GetPentaxMainImage & 0x9007 GetPentaxSubImage on the captured handles!
                handles = get_handles(cam)
                print(f"[2e] 0x1007 GetObjectHandles: {[hex(h) for h in handles]}")
                main_results = []
                for h in handles:
                    rc_m, data_m = ptp(cam, 0x9008, (h,), poke_vmode=True)
                    rc_s, data_s = ptp(cam, 0x9007, (h,), poke_vmode=True)
                    rc_o, data_o = ptp(cam, 0x1009, (h,))
                    main_results.append((h, rc_m, len(data_m), data_m[:4].hex(), rc_s, len(data_s), rc_o, len(data_o)))
                    print(
                        f"  handle {h:#x}: 0x9008={rc_m:#x} ({len(data_m)}B head={data_m[:4].hex()}) "
                        f"0x9007={rc_s:#x} ({len(data_s)}B) 0x1009={rc_o:#x} ({len(data_o)}B head={data_o[:4].hex()})"
                    )
                # At least one handle should return the JPEG over 0x9008 or 0x1009
                got_9008 = [r for r in main_results if r[1] == 0x2001 and r[2] > 0 and r[3].startswith("ffd8")]
                got_1009 = [r for r in main_results if r[6] == 0x2001 and r[7] > 0]
                assert len(got_9008) == len(imgs_after_lv), main_results
                print(f"[2e] 0x9008 hits: {len(got_9008)}, 0x1009 hits: {len(got_1009)}")

                # Exit LV & vendor cleanly, recover GUI
                ptp(cam, 0x1016, (0xD035,), send=b"\x00", poke_vmode=True)
                q.run(1000)
                ptp(cam, 0x9001, (0xD, MODEL, 0, 1, 0), poke_vmode=True)
                q.run(1000)
                cam.kphb_cmd(["shell camctl_setcammode 0"])
                assert mode_after(q, cam, 1, 4000) == 1

            assert not re.search(r"Fatal|Data Abort|Prefetch Abort", q.text()), q.text()[-1500:]
    print("qemu ptp capture ok")


if __name__ == "__main__":
    main()
