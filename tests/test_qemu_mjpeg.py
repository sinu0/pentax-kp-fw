#!/usr/bin/env python3
"""MJPEG Video (`mjpeg.kphb`) end-to-end acceptance test on QEMU.

Verifies:
1. Full-resolution ColorProcess NV12 capture + hardware JPEG (JpegCodecService::EncodeProcess)
   + RIFF/AVI (MJPG + idx1) recording validated with ffprobe and ffmpeg (0 decode errors).
2. Reversible sensor drive mode switching across factory IMX271 modes:
   - Preset 0: 2K 24p Cinema (sensor mode 0x01 -> 2000x1126 -> 2000x1120 @ 24 fps)
   - Preset 6: 720p100 Slow-Mo (stock mode 6, sync entry 0xA -> 0xF (100 Hz) -> 2000x800 -> 1280x720 @ 24 fps slow-mo)
   - Preset 8: 480p200 Slow-Mo (sensor mode 0x13 -> 2000x572 -> 848x480 @ 24 fps slow-mo)
3. Built-in HW Bench (Preset 10): logs HW JPEG ms/frame and sequential SD write MB/s to MJPEG.LOG.
4. Clean shutdown: restores SelectSensorDriveMode (0x406795CC) to stock 0xE3A04006.
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402


def make_test_clip(path: Path) -> None:
    """Create a 640x480 15fps colorful test pattern clip for kp-framesrc."""
    subprocess.run(
        [
            "ffmpeg", "-loglevel", "error", "-y",
            "-f", "lavfi", "-i", "testsrc2=size=640x480:rate=15:duration=10",
            "-pix_fmt", "yuv420p", str(path),
        ],
        check=True,
    )


def read_u32(q: Session, addr: int) -> int:
    out = q.qmp.hmp(f"xp /1wx 0x{addr:08x}")
    m = re.search(r":\s*0x([0-9a-fA-F]+)", out)
    assert m, f"xp failed for 0x{addr:08x}: {out!r}"
    return int(m.group(1), 16)


def saved_line(log: str, name: str) -> str:
    m = re.search(rf"SAVED C:\\KPHB\\MJPEG\\{re.escape(name)} .*", log)
    assert m, f"no SAVED line for {name}"
    return m.group(0)


def saved_fps(log: str, name: str) -> tuple[float, float]:
    """(cap, play) fps from the clip's `[MJPEG] SAVED` line."""
    m = re.search(r" cap=([\d.]+)fps play=([\d.]+)fps", saved_line(log, name))
    assert m, f"no cap/play in the SAVED line for {name}"
    return float(m.group(1)), float(m.group(2))


def verify_avi(path: Path, exp_w: int, exp_h: int, exp_frames: int | None, exp_fps: float | None, log: str) -> dict:
    """exp_fps None: a normal preset, whose AVI rate must be the measured capture rate (cap= in the log)."""
    assert path.exists(), f"missing AVI: {path}"
    size = path.stat().st_size
    assert size > 4096, f"AVI too small ({size} bytes): {path}"

    probe = subprocess.run(
        [
            "ffprobe", "-v", "error",
            "-show_entries", "format=format_name:stream=codec_name,width,height,nb_frames,r_frame_rate",
            "-of", "json", str(path),
        ],
        capture_output=True, text=True, check=True,
    )
    info = json.loads(probe.stdout)
    assert info["format"]["format_name"] == "avi", info
    st = info["streams"][0]
    if exp_frames is None:  # a burst: as many as the log says
        exp_frames = int(re.search(r" f=(\d+) ", saved_line(log, path.name)).group(1))
        assert exp_frames >= 2, f"{path.name}: {exp_frames} frames"
    assert st["codec_name"] == "mjpeg", st
    assert int(st["width"]) == exp_w, f"width {st['width']} != {exp_w}: {st}"
    assert int(st["height"]) == exp_h, f"height {st['height']} != {exp_h}: {st}"
    m_dup = re.search(r" dup=(\d+)", saved_line(log, path.name))  # 3K: empty 00dc chunks for VDs no encode caught
    dup = int(m_dup.group(1)) if m_dup else 0
    assert int(st["nb_frames"]) == exp_frames + dup, f"nb_frames {st['nb_frames']} != {exp_frames} + dup {dup}: {st}"
    cap, play = saved_fps(log, path.name)
    line = saved_line(log, path.name)
    assert " drop=0 " in line and "ERROR" not in line, f"{path.name}: frames dropped in an unloaded run: {line}"
    hdr = path.read_bytes()[:0x100]
    mpf, scale, rate = (int.from_bytes(hdr[o:o + 4], "little") for o in (0x20, 0x80, 0x84))
    want = cap if exp_fps is None else exp_fps
    assert cap > 0, f"{path.name}: no measured capture fps in the log"
    assert abs(play - want) < 0.011, f"{path.name}: play {play} != {want} (cap {cap})"
    assert abs(rate / scale - want) < 0.011, f"{path.name}: strh rate/scale {rate}/{scale} != {want}"
    assert abs(1e6 / mpf - want) < 0.05 * want, f"{path.name}: avih {mpf} us/frame != {want} fps"
    num, den = (int(x) for x in st["r_frame_rate"].split("/"))
    assert abs(num / den - want) < 0.011, f"ffprobe fps {st['r_frame_rate']} != {want}"

    # Full frame-by-frame decode check (zero errors/warnings)
    dec = subprocess.run(
        ["ffmpeg", "-v", "error", "-i", str(path), "-f", "null", "-"],
        capture_output=True, text=True, check=True,
    )
    assert dec.stderr.strip() == "", f"ffmpeg decode errors for {path.name}: {dec.stderr}"
    # Every frame shows the test pattern: an unwritten LV buffer encodes to one flat colour that decodes cleanly
    # (KP: pink 0xFF frames from a ring slot the ISP never writes in still LV; the stub feeds bank 0 only there)
    raw = subprocess.run(
        ["ffmpeg", "-v", "error", "-i", str(path), "-vf", "scale=32:18,format=gray", "-f", "rawvideo", "-"],
        capture_output=True, check=True,
    ).stdout
    flat = [i for i in range(len(raw) // 576) if max(raw[576 * i:576 * (i + 1)]) - min(raw[576 * i:576 * (i + 1)]) < 32]
    assert not flat, f"{path.name}: {len(flat)} flat frames (first {flat[:5]}), an LV buffer that was never written"
    return st


def main():
    if not QEMU.exists() or not shutil.which("ffmpeg") or not shutil.which("ffprobe"):
        print("skip: needs QEMU, ffmpeg, and ffprobe")
        return

    with tempfile.TemporaryDirectory(prefix="kp-mjpeg-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/APPS.INI").write_text(
            "[MJPEG Video]\r\nbin=C:\\KPHB\\APPS\\MJPEG.KPHB\r\nbg=1\r\ndesc=MJPEG Video\r\n",
            newline="",
        )
        (sd / "KPHB/MJPEG.INI").write_text(
            "preset=0\r\nquality_pct=100\r\nslowmo_out_fps=24\r\nmax_frames=3\r\noverride_sensor=1\r\nlv_cap=1\r\n",
            newline="",
        )
        clip = Path(td) / "testsrc.mp4"
        make_test_clip(clip)

        for steps in (run_steps, run_ring_burst_steps):
            with Session(sdcard=sd, root=root, lens="kaf") as q:
                dump = Path(tempfile.gettempdir()) / f"test_qemu_mjpeg.{steps.__name__}.log"
                try:
                    steps(q, sd, clip)
                except AssertionError:
                    keep = dump.with_suffix(".clips")
                    shutil.rmtree(keep, ignore_errors=True)
                    shutil.copytree(sd / "KPHB", keep)
                    print(f"guest log: {dump}, card files: {keep}")
                    raise
                finally:
                    dump.write_text(q.text())

    print("qemu mjpeg ok: 2K 24p, 720p100 slow-mo, 480p200 slow-mo, HW bench, clean restore, writer ring, RAM burst")


def toggle_app(q: Session) -> None:
    """Launcher (GREEN+INFO): OK on MJPEG Video starts or stops it, MENU closes."""
    at_m = len(q.log)
    q.hold("green")
    q.hold("info")
    assert q.wait(r"\[MENU\] open", 3000, at_m), q.text()[-1500:]
    q.hold("green", False)
    q.hold("info", False)
    q.run(400)
    for k in ("ok", "menu"):
        q.press(k, 120)
        q.run(300)


def no_firmware_errors(q: Session) -> None:
    full_log = q.text()
    for bad in ("ASSERT", "Data Abort", "Prefetch Abort", "Undefined"):
        assert bad not in full_log, f"firmware error {bad!r} in log:\n{full_log[-2500:]}"


def run_steps(q: Session, sd: Path, clip: Path) -> None:
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(clip))

    def toggle():
        toggle_app(q)

    def cycle_presets(count: int):
        for _ in range(count):
            at_p = len(q.log)
            q.press("green", 150)
            # 8 s: under -j 3 load (VMS_CHANGE_TIME_OVER_ERROR) the app saw the press after 3 s once; no second press,
            # a late one would then skip a preset
            assert q.wait(r"\[MJPEG\] preset -> ", 8000, at_p), q.text()[-1500:]
            q.run(150)

    # 1. Start [MJPEG Video] on status screen (Preset 0: 2K 24p Cinema, mode 0x01)
    at = len(q.log)
    toggle()
    assert q.wait(r"\[MJPEG\] started preset=0", 5000, at), q.text()[-1500:]
    q.run(500)
    q.press("menu", 150)
    q.run(500)

    word = read_u32(q, 0x406795CC)
    assert word == 0xE3A04001, f"expected 0xE3A04001 for mode 0x01, got 0x{word:08x}"
    print(f"  ok  Preset 0 patched SelectSensorDriveMode: 0x{word:08x}")

    # 2. Preset 0: 2K 24p Cinema (mode 0x01 -> 2000x1126 -> 2000x1120 @ 24p)
    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
    q.run(800)

    at = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0001\.AVI", 30_000, at), q.text()[-2500:]
    avi1 = sd / "KPHB/MJPEG/MJP_0001.AVI"
    st = verify_avi(avi1, 2000, 1120, 3, None, q.text())
    print(f"  ok  MJP_0001.AVI (2K 24p Cinema): 2000x1120 @ measured {st['r_frame_rate']}, 3 frames, "
          f"{avi1.stat().st_size} B")

    # Helper to switch preset cleanly on status screen, enter LV, record & verify
    def test_preset(steps: int, exp_word: int, seq: int, label: str, w: int, h: int, fps: float | None, diag: str = ""):
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
        q.run(500)
        cycle_presets(steps)
        w32 = read_u32(q, 0x406795CC)
        assert w32 == exp_word, f"{label}: expected 0x{exp_word:08x}, got 0x{w32:08x}"
        at_lv = len(q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 25_000, at_lv), q.text()[-2000:]
        q.run(800)
        if diag:  # sensor_diag() line ~1.5 s after LV entry: what the sensor really runs
            # 20 s: at 200 Hz under a -j 3 suite the guest took over 8 s to log it (passes alone in ~2 s)
            assert q.wait(diag, 20_000, at_lv), q.text()[-2000:]
            print(f"  ok  {label}: sensor diag matches {diag!r}")
        at_rec = len(q.log)
        q.press("raw", 150)
        name = f"MJP_{seq:04d}.AVI"
        assert q.wait(rf"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\{name}", 35_000, at_rec), q.text()[-2500:]
        avi = sd / "KPHB/MJPEG" / name
        st = verify_avi(avi, w, h, 3, fps, q.text())
        print(f"  ok  {name} ({label}): {w}x{h} @ {st['r_frame_rate']}, 3 frames, {avi.stat().st_size} B")

    # 3. Preset 2: 2.5K Scope 1:1 unbinned (mode 0x09 -> 6000x1200 -> 2560x1088 @ 30p)
    test_preset(2, 0xE3A04009, 2, "2.5K Scope 1:1", 2560, 1088, None)

    # 4. Preset 3: 3K 16:9 15p (eDebugLV=6 -> mode 0x24 -> 3000x2000 -> 2992x1680, stock SG timing with div=1).
    #    Picked inside LV first: SetupLiveView has already run, so the sensor keeps its mode and RAW records nothing
    #    (KP: such a "3K" clip was the stock 2000x800 frame); after LV is left and entered again it is real 3K.
    cycle_presets(1)
    q.run(500)
    at = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] REC refused: sensor mode 9, preset 3 needs 36", 5000, at), q.text()[-1500:]
    assert not (sd / "KPHB/MJPEG/MJP_0003.AVI").exists()
    print("  ok  3K picked inside LV: no clip until LV is entered again")
    test_preset(0, 0xE3A04006, 3, "3K 16:9 15p", 2992, 1680, None, r"sensor mode=36 sync=25 hd=758 vd=63(46|48|50) .* dbg=1:6")
    armed = re.findall(r"\[MJPEG\] eDebugLV=6 armed, LV session live=(\d)", (sd / "KPHB/MJPEG.LOG").read_text())
    assert armed == ["0"], armed  # written once, after the LV session ended

    # 5. Preset 4: 1080p50 True (mode 0x10 -> 2000x1334 -> 1920x1088 @ 50p); also proves lvbm restored from 6096x4144
    at_p4 = len(q.log)
    test_preset(1, 0xE3A04010, 4, "1080p50 True", 1920, 1088, None)
    m_slot = re.search(r"LV slots [0-9a-fx ]+\(\+(\d+)\)", q.text()[at_p4:])
    assert m_slot and int(m_slot.group(1)) < 12_000_000, f"lvbm not restored after 3K: {m_slot and m_slot.group(0)}"
    print(f"  ok  LiveViewBufferManager restored to stock 6080x1334 slots after 3K ({m_slot.group(1)} B)")

    # 6. Preset 6: 720p100 Slow-Mo (stock mode 6, sync entry 0xA -> 0xF: 540 x 1334 = 100 Hz, no .text patch)
    # vd: the display phase lock (FUN_409fa2b4) toggles VD by 2 lines now that the stub's VSYNC follows the SG (KP: 890 for 888)
    test_preset(2, 0xE3A04006, 5, "720p100 Slow-Mo", 1280, 720, 24, r"sensor mode=6 sync=10 hd=540 vd=133[46] ")

    # 7. Preset 8: 480p200 Slow-Mo (mode 0x13 -> 2000x572 -> 848x480 @ 24p slow-mo)
    test_preset(2, 0xE3A04013, 6, "480p200 Slow-Mo", 848, 480, 24, r"sensor mode=19 sync=17 hd=540 vd=66[68] ")

    # 8. Exit LV, switch to Preset 10 (HW Bench, stock mode 0x06), run benchmark
    q.hold("live", False)
    assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
    q.run(500)
    cycle_presets(2)
    word = read_u32(q, 0x406795CC)
    assert word == 0xE3A04006, f"expected 0xE3A04006 for HW Bench, got 0x{word:08x}"

    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
    q.run(800)

    at = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"SD write:", 40_000, at), q.text()[-2500:]
    log_text = (sd / "KPHB/MJPEG.LOG").read_text()
    assert "[MJPEG BENCH]" in log_text, log_text
    assert "JPEG 640x368:" in log_text, log_text
    assert "JPEG 1920x800:" in log_text, log_text
    assert "SD write:" in log_text, log_text
    print("  ok  HW Bench logged JPEG timings and SD write speed to MJPEG.LOG")

    # 9. Preset 11: 3K 3:2 22p (2992x2000 @ 22.44p, stock line time 758, V-blank trimmed)
    test_preset(1, 0xE3A04006, 7, "3K 3:2 22p", 2992, 2000, None, r"sensor mode=36 sync=25 hd=758 vd=42(40|42) .* dbg=1:6")

    # 10. Preset 12: 3K 16:9 24p (2992x1680 @ 23.98p, line time 708, vd=4248)
    test_preset(1, 0xE3A04006, 8, "3K 16:9 24p", 2992, 1680, None, r"sensor mode=36 sync=25 hd=708 vd=42(48|50) .* dbg=1:6")

    log_text = (sd / "KPHB/MJPEG.LOG").read_text()
    lvae = re.search(r"\[MJPEG\] lvae svr=\d+ shr=\d+ lva=(\d+,){9}\d+", log_text)  # the LV AE line after each sensor line
    assert lvae, log_text[-1500:]
    print(f"  ok  {lvae.group(0)}")
    # Check 3K AE VD times: 22p ~44560 us and 24p ~41710 us (the firmware's div=2 double count gave 133452 us)
    assert re.search(r"\[MJPEG\] lvae .* lva=\d+,\d+,\d+,\d+,41\d{3},\d+,\d+,\d+,41\d{3},\d+ lvcap=1 max=vd", log_text), log_text[-2500:]
    assert re.search(r"\[MJPEG\] lvae .* lva=\d+,\d+,\d+,\d+,44\d{3},\d+,\d+,\d+,44\d{3},\d+ lvcap=1 max=vd", log_text), log_text[-2500:]
    print("  ok  3K LV AE VD time exact (22p ~44.6ms, 24p ~41.7ms) with lv_cap=1 max=vd")
    # lv_cap=1 on the 3K (x3), 100 Hz (redirect) and 200 Hz (mode 0x13) presets
    capped = re.findall(r"\[MJPEG\] lvae .* lvcap=1 max=vd", log_text)
    assert len(capped) >= 5, re.findall(r"\[MJPEG\] lvae.*", log_text)
    print(f"  ok  lv_cap=1: LV AE max exposure capped to one frame in {len(capped)} high-rate/3K LV entries")
    # Only the 3K entries have the debug mode's 6096x4144 YCC slots (48 MB apart); leaving the preset gives the slot
    # size back (the firmware never does), so the later LV entries have 6080x1334 slots (15 MB) again
    slots = [[int(x, 16) for x in m.split(",")] for m in re.findall(r"\[MJPEG\] yw .* slots=([0-9a-f,]{35})", log_text)]
    gaps = [min(abs(a - b) for a, b in zip(s, s[1:])) >> 20 for s in slots]
    assert gaps.count(48) == 3 and gaps[gaps.index(48) + 1] == 15, gaps  # the run ends in 3K LV
    print(f"  ok  LV slot size back to stock after the 3K preset (slot gaps MB per LV entry: {gaps})")

    # 6. Exit LV and stop [MJPEG Video] cleanly; verify stock instruction restored
    q.hold("live", False)
    assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
    q.run(500)
    at = len(q.log)
    toggle()
    assert q.wait(r"\[MJPEG\] stopped", 5000, at), q.text()[-1500:]
    word = read_u32(q, 0x406795CC)
    assert word == 0xE3A04006, f"sensor mode not restored on stop: 0x{word:08x}"
    print(f"  ok  Clean stop restored SelectSensorDriveMode to stock 0x{word:08x}")

    no_firmware_errors(q)


def run_ring_burst_steps(q: Session, sd: Path, clip: Path) -> None:
    """A fresh boot and one live-view entry: the LV stub fills every recipe it has seen since boot, also those of
    earlier LV sessions whose buffers the firmware freed, and so overwrote the ring when it got such a block."""
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(clip))

    # 7. Preset 5 (1080p60, stock LV mode), a clip longer than the ring (ring_mb=8: 4 x 2 MB):
    #    the writer task drains 2 MB blocks while the capture goes on
    (sd / "KPHB/MJPEG.INI").write_text("preset=5\r\nmax_frames=400\r\nring_mb=8\r\nburst_s=2\r\n", newline="")
    at = len(q.log)
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] started preset=5", 5000, at), q.text()[-1500:]
    q.run(500)
    q.press("menu", 150)
    q.run(500)
    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
    q.run(800)
    at = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0009\.AVI", 180_000, at), q.text()[-2500:]
    avi = sd / "KPHB/MJPEG/MJP_0009.AVI"
    st = verify_avi(avi, 1920, 800, 400, None, q.text())
    assert int(re.search(r" blk=(\d+)", saved_line(q.text(), avi.name)).group(1)) > 4, "ring did not wrap"
    print(f"  ok  MJP_0009.AVI (1080p60, writer task): 400 frames @ {st['r_frame_rate']}, "
          f"{avi.stat().st_size} B, {saved_line(q.text(), avi.name).split(' drop=')[1]}")

    # 8. RAM burst (Preset 9, 360p200 slow-mo, burst_s=2) in the same live view (GREEN x4: 5 -> 9; the source
    #    stays 2000x800): frames into an IMAGE pool block, then to the card; the block is freed (pool free total
    #    back to its value before the clip)
    for _ in range(4):
        at_p = len(q.log)
        q.press("green", 150)
        assert q.wait(r"\[MJPEG\] preset -> ", 3000, at_p), q.text()[-1500:]
        q.run(200)
    assert q.wait(r"\[MJPEG\] preset -> 9 ", 1000, at_p), q.text()[-1500:]
    q.run(500)

    def burst_clip(seq: int, how: str, why: str, stop=None):
        at_rec = len(q.log)
        q.press("raw", 150)
        assert q.wait(r"REC START .* burst=1x", 5000, at_rec), q.text()[-2500:]
        if stop:
            q.run(700)
            stop()
        name = f"MJP_{seq:04d}.AVI"
        assert q.wait(rf"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\{name}", 60_000, at_rec), q.text()[-2500:]
        freed = q.wait(r"\[MJPEG\] buffer freed: pool free (\d+) -> (\d+)", 5000, at_rec)
        assert freed, q.text()[-1500:]
        before, after = (int(x) for x in re.search(r"pool free (\d+) -> (\d+)", freed).groups())
        assert before == after, f"{name}: pool free {before} -> {after}: burst buffer not freed"
        avi = sd / "KPHB/MJPEG" / name
        line = saved_line(q.text(), name)
        assert " burst" in line and f" stop={why}" in line, line
        st = verify_avi(avi, 640, 368, None, 24, q.text())
        print(f"  ok  {name} (burst, {how}): 640x368 {st['nb_frames']} frames @ 24 fps, {line.split(' f=')[1][:22]}, "
              f"pool free {after} restored")

    burst_clip(10, "stops after burst_s=2", "time")
    burst_clip(11, "shutter half press mid-burst", "shutter", lambda: q.press("sws", 150))

    # The lever mid-burst (KP: the LCD-plane fallback source, "vsync" = ms tick, kept a junk clip going at ~500 fps
    # until the block was full): the clip ends on LV or on the source change, with sane frame counts
    q.run(1000)  # let clip 11's half press settle: a RAW press while it does is swallowed (failed once)
    at_rec = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"REC START .* burst=1x", 5000, at_rec), q.text()[-2500:]
    q.run(700)
    q.hold("live", False)
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0012\.AVI", 60_000, at_rec), q.text()[-2500:]
    line = saved_line(q.text(), "MJP_0012.AVI")
    frames = int(re.search(r" f=(\d+)", line)[1])
    assert re.search(r" stop=(lv|src)\b", line) and 0 < frames < 200, line
    verify_avi(sd / "KPHB/MJPEG/MJP_0012.AVI", 640, 368, None, 24, q.text())
    print(f"  ok  MJP_0012.AVI (burst, lever leaves LV): {frames} frames, {line.split(' stop=')[1]}")
    assert q.wait(r"New Mode Id 1$", 10_000, at_rec), q.text()[-1500:]
    q.run(500)
    at = len(q.log)
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] stopped", 5000, at), q.text()[-1500:]

    # 9. 4-slot rotating 3K (3k_rot=1: CreateRecipeSequence type 2 at 0x4067495C -> Ch0 rotates across all 4 slots,
    #    f4c=0, rot=1, zero 28 ms timed wait, zero tear/seam across 3 full frames = 125 ms)
    (sd / "KPHB/MJPEG.INI").write_text("preset=12\r\nmax_frames=6\r\n3k_rot=1\r\nlv_cap=1\r\n", newline="")
    at = len(q.log)
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] started preset=12", 5000, at), q.text()[-1500:]
    q.run(500)
    q.press("menu", 150)
    q.run(500)
    w_rot = read_u32(q, 0x4067495C)
    assert w_rot == 0xE3A05002, f"3k_rot=1 did not patch 0x4067495C: 0x{w_rot:08x}"
    print(f"  ok  3k_rot=1 patched CreateRecipeSequence 0x4067495C -> 0x{w_rot:08x}")
    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
    assert q.wait(r"\[MJPEG\] yw ctl=", 15_000, at), q.text()[-2000:]
    log_tail = (sd / "KPHB/MJPEG.LOG").read_text()[-1500:]
    assert re.search(r"sensor mode=36 sync=25 hd=708 vd=42(48|50) .* dbg=1:6 f4c=0", log_tail), log_tail
    print("  ok  3K 4-slot rotating active in LV: mode=36 sync=25 hd=708 vd=4248 dbg=1:6 f4c=0")
    at_rec = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"REC START .* 2992x1680 \(src 3000x2000 rot 1\)", 10_000, at_rec), q.text()[-2500:]
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0013\.AVI", 60_000, at_rec), q.text()[-2500:]
    avi = sd / "KPHB/MJPEG/MJP_0013.AVI"
    line = saved_line(q.text(), "MJP_0013.AVI")
    assert "k3=" not in line and "pink=0" in line, line  # rotating 4-slot uses cpw=, NOT 1-slot k3= timed start!
    st = verify_avi(avi, 2992, 1680, 6, None, q.text())
    print(f"  ok  MJP_0013.AVI (3K 24p 4-slot rot=1): 2992x1680 6 frames @ {st['r_frame_rate']}, {avi.stat().st_size} B, {line.split(' enc=')[1]}")
    q.hold("live", False)
    assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
    q.run(500)
    at = len(q.log)
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] stopped", 5000, at), q.text()[-1500:]
    w_rest = read_u32(q, 0x4067495C)
    assert w_rest == 0x13A05002, f"0x4067495C not restored on stop: 0x{w_rest:08x}"
    print(f"  ok  Clean stop restored CreateRecipeSequence 0x4067495C -> 0x{w_rest:08x}")

    no_firmware_errors(q)


if __name__ == "__main__":
    main()
