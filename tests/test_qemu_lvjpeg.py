"""Live view JPEG from the hardware encoder (docs/usb-live.md, "Live view JPEG (hardware encoder)"), over the emulator
link (qemu/hw/misc/kp-hostlink.c; the JPEG stub encodes with ImageMagick).
- Lever live view (StartLiveView kind 0) runs no JPEG encode.
- (a) Stock vendor path: SetPentaxVendorMode(0xD, 78380, 1, 0, 0) -> GUI mode 0; SetDevicePropValue(0xD035, u8 1)
  -> SetCameraMode 6 -> mode 14 (WLanLiveViewMode, remote LV); GetLiveViewFrameData 0x9006 returns bare JPEG frames;
  0xD035 = 0 -> mode 1; vendor off -> mode 0, which stays until `camctl_setcammode 0` -> mode 1.
- (b) Without vendor mode: dispatcher sink 2 (USB), frame store on (PtpFileService +0x324), `shell camctl_setcammode 6` -> mode 14, frames,
  `shell camctl_setcammode 0` -> mode 1, MENU works.
Emulator-link artifact: the agent dispatches PTP ops itself, so ExternalOperationService's event loop never handles a
transaction; every frame post (event 0x2000) ends a batch with result 0 and the loop resets the responders, which
clears the vendor flag (PtpCameraModeControl +0x18) -> 0x9006 answers 0x2017. The test sets the flag again before each
0x9006. Real USB goes through that loop with each transaction (not checked on the KP).
"""
import re
import struct
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

PFS = 0x4104D1A8      # PtpFileService (FUN_409e7ce8); +0x324 frame store on, +0x314 frame, +0x318 size
VMODE = 0x4104D4D4    # PtpCameraModeControl (FUN_406ad388); +0x18 vendor mode on
DISP_PTR = 0x409388A8 # literal: the remote-LV frame dispatcher (FUN_40938770); +8 sink 0 none, 1 Wi-Fi, 2 USB PTP
MODEL = 78380         # *0x412fff14, P2 of SetPentaxVendorMode (compared /10)


def ptp(cam, code, params=(), send=None):
    """One raw transaction (kp_usb.Camera.call allows only its own op list); (response code, data)."""
    if code == 0x9006:
        cam.kphb_poke(VMODE + 0x18, b"\x01")   # the emulator-link artifact above
    cam.tid += 1
    cam._write(kp_usb.container(kp_usb.CMD, code, cam.tid, params))
    if send is not None:
        cam._write(kp_usb.container(kp_usb.DATA, code, cam.tid, payload=send))
    data = b""
    while True:
        kind, rcode, body = cam._read_container()
        if kind == kp_usb.DATA:
            data += body
        elif kind == kp_usb.RESP:
            return rcode, data


def jpeg_size(b):
    """(width, height) from the SOF0 segment of a baseline JPEG."""
    assert b[:2] == b"\xff\xd8" and b.rstrip(b"\0")[-2:] == b"\xff\xd9", b[:16].hex()
    i = b.index(b"\xff\xc0")
    h, w = struct.unpack(">HH", b[i + 5:i + 9])
    return w, h


def mode_after(q, cam, want, ms=6000):
    for _ in range(ms // 250):
        q.run(250)
        if cam.kphb_info()["gui_mode"] == want:
            return want
    return cam.kphb_info()["gui_mode"]


def frames(q, cam, seconds):
    n = nbytes = 0
    first = None
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < seconds:
        rc, data = ptp(cam, 0x9006)
        if rc == 0x2001:
            n, nbytes, first = n + 1, nbytes + len(data), first or data
        else:
            assert rc in (0xA008, 0x2017), hex(rc)   # no frame yet, or a post reset the flag after the poke
            q.run(20)
    dt = time.perf_counter() - t0
    return first, n / dt, nbytes // max(n, 1)


def encodes(q):
    return sum(1 for _, line in q.log if "jpeg: encoded" in line)


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvjpeg-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                assert mode_after(q, cam, 1) == 1

                before = encodes(q)
                cam.kphb_cmd(["hold live"])
                assert mode_after(q, cam, 3, 8000) == 3, "lever live view did not start"
                q.run(2000)
                assert encodes(q) == before, "lever live view ran the JPEG encoder"
                cam.kphb_cmd(["release live"])
                assert mode_after(q, cam, 1) == 1

                # (a) stock vendor path
                assert ptp(cam, 0x9001, (0, 0, 1, 0, 0))[0] == 0x201D   # kp_usb's old `remote on` params
                assert ptp(cam, 0x9001, (0xD, MODEL, 1, 0, 0))[0] == 0x2001
                assert mode_after(q, cam, 0) == 0
                cam.kphb_cmd(["press menu"])
                assert mode_after(q, cam, 74, 1500) == 0, "keys work in vendor mode"
                assert ptp(cam, 0x1016, (0xD035,), send=b"\x01")[0] == 0x2001
                assert mode_after(q, cam, 14) == 14
                first, fps, size = frames(q, cam, 3.0)
                assert first, "no frame from GetLiveViewFrameData"
                w, h = jpeg_size(first)
                print(f"(a) vendor: {fps:.1f} FPS, {size} B/frame, {w}x{h}")
                cam.kphb_poke(VMODE + 0x18, b"\x01")
                assert ptp(cam, 0x1016, (0xD035,), send=b"\x00")[0] == 0x2001
                assert mode_after(q, cam, 1) == 1
                assert ptp(cam, 0x9001, (0xD, MODEL, 0, 0, 0))[0] == 0x2001
                assert mode_after(q, cam, 0) == 0
                assert mode_after(q, cam, 1, 3000) == 0, "the GUI came back by itself after vendor off"
                assert "setcammode complete" in cam.kphb_cmd(["shell camctl_setcammode 0"])
                assert mode_after(q, cam, 1) == 1

                # (b) agent path, no vendor mode (the flag poke in ptp() stands in for the agent reading the frame)
                cam.kphb_poke(VMODE + 0x18, b"\x00")
                disp = int.from_bytes(cam.kphb_peek(DISP_PTR, 4), "little")
                assert cam.kphb_peek(disp + 8, 1) == b"\x00"   # the vendor LV stop set it to 0
                cam.kphb_poke(disp + 8, b"\x02")    # as ExtComApp's start does
                cam.kphb_poke(PFS + 0x324, b"\x01")   # before the first post: a dropped post is never released
                assert "setcammode complete" in cam.kphb_cmd(["shell camctl_setcammode 6"])
                assert mode_after(q, cam, 14) == 14
                first, fps, size = frames(q, cam, 3.0)
                assert first, "no frame without vendor mode"
                w2, h2 = jpeg_size(first)
                print(f"(b) camctl_setcammode 6: {fps:.1f} FPS, {size} B/frame, {w2}x{h2}")
                assert "setcammode complete" in cam.kphb_cmd(["shell camctl_setcammode 0"])
                assert mode_after(q, cam, 1) == 1
                cam.kphb_cmd(["press menu"])
                assert mode_after(q, cam, 74) == 74
                cam.kphb_cmd(["press menu"])
                assert mode_after(q, cam, 1) == 1
            assert not re.search(r"Fatal|Data Abort|Prefetch Abort", q.text()), q.text()[-1500:]
    print("qemu lvjpeg ok: lever LV no encode; vendor 0x9001/0xD035/0x9006 JPEG; camctl_setcammode 6/0 JPEG without vendor mode")


if __name__ == "__main__":
    main()
