"""End-to-end QEMU test of hardware JPEG live view compression (KPHB_FRAME P1 0x40, flags_out 0x100).

Proves that AGENT.KPHB compresses 720x480 LV frames via stock JpegCodecPipeService (opcode 0x00C00001)
in normal lever Live View (GUI Mode 3) while:
  1. Keeping the camera LCD ON (main_trg & 3 == 3) and physical MENU key working (unlike Mode 14).
  2. Producing valid baseline 720x480 JPEGs (~15-60 KB vs 518,400 B raw NV12) matching the live NV12 scene.
  3. Working with OSD RLE + hash caching (KPHB_FRAME 0x4F) and kp_usb.grab_screen_png(..., jpeg=True).
  4. Coexisting safely on JpegPipeSrv's REALOS Mailbox with a real still capture (DCIM JPEG write)
     and resuming HW JPEG live view cleanly afterward with zero aborts or asserts.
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


def jpeg_size(b: bytes) -> tuple[int, int]:
    assert b[:2] == b"\xff\xd8" and b.rstrip(b"\0")[-2:] == b"\xff\xd9", b[:16].hex()
    at = 2
    while at + 9 <= len(b) and b[at] == 0xFF:
        m = b[at + 1]
        ln = (b[at + 2] << 8) | b[at + 3]
        if 0xC0 <= m <= 0xCF and m not in (0xC4, 0xC8, 0xCC):
            h, w = struct.unpack(">HH", b[at + 5:at + 9])
            return w, h
        at += 2 + ln
    raise AssertionError("no SOF frame header in JPEG")


def mode_after(q, cam, want: int, ms: int = 8000) -> int:
    for _ in range(ms // 250):
        q.run(250)
        if cam.kphb_info()["gui_mode"] == want:
            return want
    return cam.kphb_info()["gui_mode"]


def nv12_to_rgba(w: int, h: int, nv12: bytes) -> bytes:
    y_raw = nv12[:w * h]
    c_raw = nv12[w * h:]
    out = bytearray(w * h * 4)
    do = 0
    for row in range(h):
        yo = row * w
        co = (row >> 1) * w
        for col in range(w):
            yv = y_raw[yo + col]
            ci = co + (col & ~1)
            cb = c_raw[ci] - 128
            cr = c_raw[ci + 1] - 128
            r = yv + ((359 * cr) >> 8)
            g = yv - ((88 * cb + 183 * cr) >> 8)
            b = yv + ((454 * cb) >> 8)
            out[do] = 0 if r < 0 else (255 if r > 255 else r)
            out[do + 1] = 0 if g < 0 else (255 if g > 255 else g)
            out[do + 2] = 0 if b < 0 else (255 if b > 255 else b)
            out[do + 3] = 255
            do += 4
    return bytes(out)


def dcim_jpegs(cam) -> list[str]:
    out = []
    try:
        folders = cam.kphb_fs_ls("C:\\DCIM")
    except kp_usb.PtpError:
        return []
    for kind, _sz, name in folders:
        if kind == "D" and name not in (".", ".."):
            for fk, _fsz, fn in cam.kphb_fs_ls(f"C:\\DCIM\\{name}"):
                if fk != "D" and fn.upper().endswith(".JPG"):
                    out.append(f"C:\\DCIM\\{name}\\{fn}")
    return sorted(out)


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-lvjpeg-hw-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 30_000), q.text()[-1500:]
            with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
                assert mode_after(q, cam, 1) == 1

                # 1. Enter normal lever Live View (GUI Mode 3) — LCD ON, NOT Mode 14
                cam.kphb_cmd(["hold live"])
                assert mode_after(q, cam, 3, 10_000) == 3, "lever live view did not start"
                q.run(1500)
                inf = cam.kphb_info()
                assert inf["gui_mode"] == 3 and (inf["main_trg"] & 3) == 3, inf

                # 2. Agent `jpegbench` command
                jb = cam.kphb_cmd(["jpegbench"])
                print("jpegbench:", jb.strip())
                assert "jpegbench ok " in jb and "(720x480)" in jb, jb

                # 3. Compare raw NV12 vs HW JPEG KPHB_FRAME in lever LV
                raw_fr = cam.kphb_frame(0x01)
                jpg_fr = cam.kphb_frame(0x01 | kp_usb.LV_JPEG)
                assert (raw_fr["flags"] & 0x101) == 0x001, hex(raw_fr["flags"])
                assert (jpg_fr["flags"] & 0x101) == 0x101, hex(jpg_fr["flags"])
                assert raw_fr["lv_wh"] == ((480 << 16) | 720)
                assert jpg_fr["lv_wh"] == ((480 << 16) | 720)
                assert raw_fr["lv_len"] == 720 * 480 * 3 // 2
                assert 2048 <= jpg_fr["lv_len"] <= 98304, f"unexpected JPEG size {jpg_fr['lv_len']}"
                jw, jh = jpeg_size(jpg_fr["lv"])
                assert (jw, jh) == (720, 480), (jw, jh)

                # Visual accuracy check: decoded JPEG matches raw NV12 LV
                raw_rgba = nv12_to_rgba(720, 480, raw_fr["lv"])
                dw, dh, jpg_rgba = kp_usb.decode_jpeg_rgba(jpg_fr["lv"])
                assert (dw, dh) == (720, 480)
                # Sample every 17th channel byte for speed
                mae = sum(abs(a - b) for a, b in zip(raw_rgba[::17], jpg_rgba[::17])) / (len(raw_rgba[::17]))
                ratio = raw_fr["lv_len"] / jpg_fr["lv_len"]
                print(f"lever LV HW-JPEG: {jpg_fr['lv_len']} B vs {raw_fr['lv_len']} B raw "
                      f"({ratio:.1f}x smaller), 720x480, RGB MAE={mae:.2f}")
                assert mae < 18.0, f"decoded JPEG diverges from raw LV (MAE={mae:.2f})"

                # 4. Composite frame (LV_JPEG + OSD RLE + hash cache) and grab_screen_png(--jpeg)
                c1 = cam.kphb_frame(0x0F | kp_usb.LV_JPEG)
                assert (c1["flags"] & 0x101) == 0x101 and c1["lv_len"] <= 98304
                c2 = cam.kphb_frame(0x0F | kp_usb.LV_JPEG, c1["osd0_hash"], c1["osd1_hash"])
                assert (c2["flags"] & 0x101) == 0x101 and c2["osd0_len"] == 0 and c2["osd1_len"] == 0
                pw, ph, png = kp_usb.grab_screen_png(cam, "composite", jpeg=True)
                assert (pw, ph) == (720, 480) and png.startswith(b"\x89PNG\r\n\x1a\n")

                # 5. Physical keys & MENU still work while in Mode 3!
                cam.kphb_cmd(["press menu"])
                assert mode_after(q, cam, 74, 4000) == 74, "MENU did not open in Mode 3"
                cam.kphb_cmd(["press menu"])
                assert mode_after(q, cam, 3, 4000) == 3, "MENU did not return to Mode 3"
                q.run(500)
                after_menu = cam.kphb_frame(0x01 | kp_usb.LV_JPEG)
                assert (after_menu["flags"] & 0x101) == 0x101 and jpeg_size(after_menu["lv"]) == (720, 480)

                # 6. Sustained streaming (10 consecutive HW-JPEG frames with OSD cache)
                h0, h1 = c1["osd0_hash"], c1["osd1_hash"]
                for _ in range(10):
                    fr = cam.kphb_frame(0x0F | kp_usb.LV_JPEG, h0, h1, decode=False)
                    assert (fr["flags"] & 0x101) == 0x101 and 2048 <= fr["lv_len"] <= 98304
                    h0, h1 = fr["osd0_hash"], fr["osd1_hash"]

                # 7. Coexistence with real still capture on shared JpegCodecPipeService!
                # (Note: QEMU does not model LiveviewApertureControl for Mode-3 shots, so we return
                # to Mode 1 for the still capture — both 0x00C00001 LV-JPEG and 0x00C00003 still-JPEG
                # share the exact same JpegCodecPipeService & JpegCodecService singleton.)
                cam.kphb_cmd(["release live"])
                assert mode_after(q, cam, 1, 6000) == 1, "did not return to Mode 1"
                before_shots = set(dcim_jpegs(cam))
                cam.kphb_cmd(["hold sws", "sleep 400", "hold swr", "sleep 150", "release swr", "release sws"])
                new_shot = None
                for _ in range(40):
                    q.run(250)
                    diff = set(dcim_jpegs(cam)) - before_shots
                    if diff:
                        new_shot = sorted(diff)[0]
                        break
                assert new_shot, "still capture produced no DCIM JPEG"
                assert mode_after(q, cam, 1, 8000) == 1, "did not settle back to Mode 1 after still shot"
                q.run(300)
                jpg_bytes = cam.kphb_fs_read(new_shot)
                assert jpg_bytes[:2] == b"\xff\xd8" and len(jpg_bytes) > 4096, (len(jpg_bytes), jpg_bytes[:16].hex())

                # Re-enter lever LV (Mode 3) and verify HW-JPEG LV resumes cleanly after still JPEG!
                cam.kphb_cmd(["hold live"])
                assert mode_after(q, cam, 3, 10_000) == 3, "did not re-enter Mode 3 after still shot"
                q.run(1000)
                after_shot = cam.kphb_frame(0x01 | kp_usb.LV_JPEG)
                assert (after_shot["flags"] & 0x101) == 0x101 and jpeg_size(after_shot["lv"]) == (720, 480)
                print(f"still capture coexistence ok: {new_shot} ({len(jpg_bytes)} B) written, HW-JPEG LV resumed ({after_shot['lv_len']} B)")

                # Verify LCD stayed ON in Mode 3
                assert (cam.kphb_info()["main_trg"] & 3) == 3

            log = q.text()
            assert not re.search(r"Fatal|Data Abort|Prefetch Abort", log), log[-2000:]
            assert not re.search(r"JpegCodec.*assert|assert.*JpegCodec", log, re.I), log[-2000:]
    print("qemu lvjpeg_hw ok")


if __name__ == "__main__":
    main()
