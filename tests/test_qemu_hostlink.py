"""Emulator link (qemu/hw/misc/kp-hostlink.c): kp_usb's Camera talks PTP to AGENT.KPHB in QEMU over a unix socket,
the same containers as USB bulk on the real KP (docs/usb-live.md, "Emulator link").
- The launcher card has C:\\KPHB\\HOSTLINK.ON; the agent finds the kp machine's RAM marker, starts the link task and
  the PTP session (order 0x19, 8 MB send buffer) as usbstart does.
- Stock GetDeviceInfo through the PtpInstanceHolder; KPHB_INFO (proto v2); `ls C:\\KPHB`; KPHB_FRAME twice (the second
  with the returned hashes sends 0 OSD bytes); `key menu` -> GUI mode 74; put/get/rm read-back under C:\\KPHB.
- In live view (`hold live`, the lever): prints the KPHB_FRAME rate over the link (raw OSD every frame, and RLE + hash cache).
"""
import os
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402


def main():
    kp_usb.selftest()
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-hostlink-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        big = os.urandom(20 << 20)   # larger than the 8 MB send buffer: stock GetObject needs the chunk loop
        (sd / "DCIM/100PENTX").mkdir(parents=True, exist_ok=True)
        (sd / "DCIM/100PENTX/IMGP9999.PEF").write_bytes(big)
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] hostlink on", 15_000), q.text()[-1500:]
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 15_000), q.text()[-1500:]
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                di = kp_usb.parse_device_info(cam.call("GetDeviceInfo")[1])
                assert "KP" in di["model"] and 0x1001 in di["ops"], di
                inf = cam.kphb_info()
                assert inf and inf["proto_ver"] == 2 and inf["send_buf_max"] >= 4 << 20, inf
                names = {name for _, _, name in cam.kphb_fs_ls("C:\\KPHB")}
                assert {"AGENT.KPH", "HOSTLINK.ON", "APPS"} <= names, names   # 8.3 name (tools/zeroflash_sd.py put_kphb)

                got = cam.stock_get("DCIM/100PENTX/IMGP9999.PEF")
                assert len(got) == len(big) and got == big, (len(got), len(big))
                print(f"stock GetObject of {len(big) >> 20} MB over the link ok")

                fr = cam.kphb_frame(0x0F)
                sent = [n for i, n in enumerate(("osd0", "osd1")) if fr["flags"] & (2 << i)]
                assert sent, fr["flags"]
                fr2 = cam.kphb_frame(0x0F, fr["osd0_hash"], fr["osd1_hash"])
                assert fr2["osd0_len"] == fr2["osd1_len"] == 0 and fr2["bytes"] == 48 + fr2["lv_len"], fr2["flags"]
                print(f"KPHB_FRAME first {fr['bytes']} B ({'+'.join(sent)}), with hashes {fr2['bytes']} B")

                out = cam.kphb_cmd(["press menu"])
                assert "press ok menu" in out, out
                for _ in range(30):
                    if cam.kphb_info()["gui_mode"] == 74:
                        break
                    time.sleep(0.1)
                assert cam.kphb_info()["gui_mode"] == 74

                body = bytes(range(256)) * 400   # 100 KB: two 60 KB write chunks
                cam.kphb_fs_write("C:\\KPHB\\HLTEST.BIN", body)
                assert cam.kphb_fs_read("C:\\KPHB\\HLTEST.BIN") == body
                assert (sd / "KPHB/HLTEST.BIN").read_bytes() == body
                cam.kphb_fs_delete("C:\\KPHB\\HLTEST.BIN")
                assert cam.kphb_fs_stat("C:\\KPHB\\HLTEST.BIN")[0] is False
                try:
                    cam.kphb_fs_path("C:\\FWDC232B.BIN", 1)
                    raise AssertionError("FWDC* delete must be refused")
                except kp_usb.PtpError as e:
                    assert "0x200f" in str(e), e

                def feed(flags, cache, seconds=2.0):
                    h0 = h1 = frames = nbytes = lv = 0
                    t0 = time.perf_counter()
                    while time.perf_counter() - t0 < seconds:
                        f = cam.kphb_frame(flags, h0, h1, decode=False)
                        frames, nbytes, lv = frames + 1, nbytes + f["bytes"], lv + bool(f["lv_len"])
                        if cache:
                            h0, h1 = f["osd0_hash"], f["osd1_hash"]
                    dt = time.perf_counter() - t0
                    print(f"feed flags {flags:#x}{' + hash cache' if cache else ''}: {frames / dt:.1f} FPS, "
                          f"{nbytes / dt / 1e6:.1f} MB/s, {nbytes // frames} B/frame, LV in {lv}/{frames}")
                    return lv

                # menu off; `live` is a lever position (a level): live view while it is held
                cam.kphb_cmd(["press menu", "sleep 300", "hold live", "sleep 4000"])
                feed(0x07, False)   # LV + raw OSD0/OSD1 every frame: the link's bandwidth
                assert feed(0x0F, True), "live view did not come up"   # what KP Studio polls
                assert cam.kphb_info()["gui_mode"] == 3, "not in live view"
                cam.kphb_cmd(["release live"])
    print("qemu hostlink ok: GetDeviceInfo, KPHB_INFO v2, ls, KPHB_FRAME hash cache, key menu -> 74, put/get/rm, FWDC refused")


if __name__ == "__main__":
    main()
