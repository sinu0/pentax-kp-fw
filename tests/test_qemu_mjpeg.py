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
4. The preset list (GREEN alone; GREEN+INFO is the launcher's), its choice kept in MJPEG.INI.
5. A restart of the LV task's VSYNC counter mid-clip (a "Frame Drop by Process") adds no spurious frames.
6. A card write that fails mid-clip: the clip keeps what reached the card, with a matching index, and says so.
7. Sound: every clip with a sound track has the microphone model's unbroken 1 kHz tone, as long as the picture; also a
   pre-recorded one, in movie live view, after the audio DMA died, and in a stock movie recorded afterwards.
8. Clean shutdown: restores SelectSensorDriveMode (0x406795CC) to stock 0xE3A04006.
"""
import array
import json
import os
import re
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets import qemu  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tests import test_qemu_movie as movie  # noqa: E402
from tests.test_qemu_motion import picture  # noqa: E402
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


def check_sound(path: Path, line: str, frames: int, fps: float) -> None:
    """Index, headers and sound of a finished clip; `snd=ms/silent ms` in its log line says that it has a sound track."""
    data = path.read_bytes()
    idx = 0xFFC + int.from_bytes(data[0xFF8:0xFFC], "little")
    end = idx + 8 + int.from_bytes(data[idx + 4:idx + 8], "little")
    torn = "WRITE ERROR" in line  # what a failed write left stays behind the index
    assert data[idx:idx + 4] == b"idx1" and (end <= len(data) if torn else end == len(data)), (idx, end, len(data))
    at, sizes = 4, {b"00dc": [], b"01wb": []}
    ahead = 0.0
    for o in range(idx + 8, end, 16):  # the index lists every chunk, in order, nothing between them
        cc, off, n = data[o:o + 4], int.from_bytes(data[o + 8:o + 12], "little"), int.from_bytes(data[o + 12:o + 16], "little")
        assert off == at and data[0xFFC + off:0xFFC + off + 8] == cc + n.to_bytes(4, "little"), (cc, off, at, n)
        sizes[cc].append(n)
        at += 8 + n + (n & 1)
        ahead = max(ahead, abs(sum(sizes[b"01wb"]) / 192000 - len(sizes[b"00dc"]) / fps)) if cc == b"01wb" else ahead
    assert at == idx - 0xFFC and len(sizes[b"00dc"]) == frames, (at, idx - 0xFFC, frames)
    snd = re.search(r" snd=(\d+)/(\d+)", line)
    st = json.loads(subprocess.run(["ffprobe", "-v", "error", "-show_streams", "-of", "json", str(path)],
                                   capture_output=True, text=True, check=True).stdout)["streams"]
    assert len(st) == (2 if snd else 1), st
    if not snd:
        assert not sizes[b"01wb"]
        return
    assert (st[1]["codec_name"], st[1]["sample_rate"], st[1]["channels"]) == ("pcm_s16le", "48000", 2), st[1]
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a", "-f", "s16le", "-"], capture_output=True, check=True)
    pcm = array.array("h", raw.stdout)
    assert not raw.stderr and len(pcm) * 2 == sum(sizes[b"01wb"]) == int.from_bytes(data[0x154:0x158], "little") * 4, raw.stderr
    off = len(pcm) / 96000 - frames / fps
    assert (-1 / fps - 0.03 if torn else -1 / fps) < off < 1 / fps, f"{path.name}: sound {off * 1000:.1f} ms longer than the picture ({frames} frames at {fps})"
    left, silent = pcm[::2], int(snd[2]) * 48
    tone = [i for i in range(48, len(left)) if left[i] != left[i - 48]]  # 1 kHz at 48 kHz: the same every 48 samples
    if silent:
        assert not any(pcm[-2 * silent + 96:]), f"{path.name}: {silent} silent samples not at the end"
    else:
        assert max(left) > 4000 and not tone and pcm[::2] == pcm[1::2], f"{path.name}: peak {max(left)}, {len(tone)} breaks, first {tone[:3]}"
    print(f"      sound of {path.name}: {len(pcm) // 96} ms ({silent // 48} silent), {off * 1000:+.1f} ms against the picture, "
          f"{len(sizes[b'01wb'])} chunks, at most {ahead * 1000:.0f} ms from their frame")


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
        f, dup = re.search(r" f=(\d+) .* dup=(\d+)", saved_line(log, path.name)).groups()
        exp_frames = int(f) - int(dup)
        assert exp_frames >= 2, f"{path.name}: {exp_frames} frames"
    assert st["codec_name"] == "mjpeg", st
    assert int(st["width"]) == exp_w, f"width {st['width']} != {exp_w}: {st}"
    assert int(st["height"]) == exp_h, f"height {st['height']} != {exp_h}: {st}"
    dup = int(re.search(r" dup=(\d+)", saved_line(log, path.name))[1])  # empty 00dc chunks for VDs no encode caught
    assert int(st["nb_frames"]) == exp_frames + dup, f"nb_frames {st['nb_frames']} != {exp_frames} + dup {dup}: {st}"
    cap, play = saved_fps(log, path.name)
    line = saved_line(log, path.name)
    assert " drop=0 " in line and "ERROR" not in line, f"{path.name}: frames dropped in an unloaded run: {line}"
    hdr = path.read_bytes()[:0x100]
    mpf, scale, rate = (int.from_bytes(hdr[o:o + 4], "little") for o in (0x20, 0x80, 0x84))
    # with sound the picture may take the sound's length (its own clock; the emulator's ms clock is up to 2 % off it)
    want = exp_fps or (play if " snd=" in line and abs(play - cap) < cap / 32 else cap)
    assert cap > 0, f"{path.name}: no measured capture fps in the log"
    assert abs(play - want) < 0.011, f"{path.name}: play {play} != {want} (cap {cap})"
    assert abs(rate / scale - want) < 0.011, f"{path.name}: strh rate/scale {rate}/{scale} != {want}"
    assert abs(1e6 / mpf - want) < 0.05 * want, f"{path.name}: avih {mpf} us/frame != {want} fps"
    num, den = (int(x) for x in st["r_frame_rate"].split("/"))
    assert abs(num / den - want) < 0.011, f"ffprobe fps {st['r_frame_rate']} != {want}"

    check_sound(path, line, exp_frames + dup, rate / scale)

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


def main(*groups):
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
            "preset=0\r\nquality_pct=100\r\nslowmo_out_fps=24\r\nmax_frames=3\r\noverride_sensor=1\r\n",
            newline="",
        )
        clip = Path(td) / "testsrc.mp4"
        make_test_clip(clip)

        def ignore_xfsz(die=qemu._die_with_parent):  # run_error_steps' file size limit: write() fails, no signal
            die()
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        qemu._die_with_parent = ignore_xfsz

        # icount where frame timing matters: in real time a busy host starves 100/200 Hz live view (the GUI and RAW presses
        # with it) and loses guest ms ticks, so cap= reads high. name a group to run only that one;
        # test_qemu_mjpeg_clips.py and test_qemu_mjpeg_sound.py run the last three, so that each file ends well inside run.py's time limit.
        for steps, mode in ((run_steps, "icount"), (run_ring_burst_steps, "mttcg"), (run_error_steps, "icount"),
                            (run_prerec_steps, "icount"), (run_motion_steps, "icount"), (run_sound_steps, "icount")):
            if steps.__name__ not in (sys.argv[1:] or groups):
                continue
            with Session(sdcard=sd, root=root, lens="kaf", mode=mode) as q:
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

    print("qemu mjpeg ok: presets and list, slow-mo, HW bench, clean restore, writer ring, RAM burst, counter restart, card error, sound")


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


def press_raw(q: Session) -> None:
    """RAW held until the app acts on it: a 150 ms tap fell between two polls of a starved app (real-time runs, 100 Hz LV)."""
    at = len(q.log)
    q.hold("raw")
    seen = q.wait(r"\[MJPEG\] REC (START|refused)|\[MJPEG BENCH\]", 15_000, at)
    q.run(100)
    q.hold("raw", False)
    assert seen, "RAW pressed for 15 s: no clip\n" + q.text()[-2500:]


def pick_preset(q: Session, downs: int, rights: int = 0) -> None:
    """The preset list: GREEN opens it, DOWN / RIGHT move the preset / quality, OK takes them."""
    at = len(q.log)
    q.press("green", 150)
    assert q.wait(r"\[MJPEG\] list open", 8000, at), q.text()[-1500:]
    q.run(200)
    for key, n in (("down", downs), ("right", rights)):
        for _ in range(n):
            q.press(key, 150)
            q.run(150)
    q.press("ok", 150)
    # 8 s: under -j 3 load (VMS_CHANGE_TIME_OVER_ERROR) the app saw the press after 3 s once
    assert q.wait(r"\[MJPEG\] preset -> ", 8000, at), q.text()[-1500:]
    q.run(150)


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
    press_raw(q)
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0001\.AVI", 30_000, at), q.text()[-2500:]
    avi1 = sd / "KPHB/MJPEG/MJP_0001.AVI"
    st = verify_avi(avi1, 2000, 1120, 3, None, q.text())
    cap = saved_fps(q.text(), avi1.name)[0]
    assert abs(cap - 24) < 1, f"2K 24p: first frame not at a VSYNC, cap {cap}"
    print(f"  ok  MJP_0001.AVI (2K 24p Cinema): 2000x1120 @ measured {st['r_frame_rate']}, 3 frames, "
          f"{avi1.stat().st_size} B")

    # Helper to switch preset cleanly on status screen, enter LV, record & verify
    def test_preset(steps: int, exp_word: int, seq: int, label: str, w: int, h: int, fps: float | None, diag: str = ""):
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
        q.run(500)
        if steps:
            pick_preset(q, steps)
        w32 = read_u32(q, 0x406795CC)
        assert w32 == exp_word, f"{label}: expected 0x{exp_word:08x}, got 0x{w32:08x}"
        at_lv = len(q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 25_000, at_lv), q.text()[-2000:]
        q.run(800)
        if diag:  # sensor_diag() line ~1.5 s after LV entry: what the sensor really runs
            # 20 s: at 200 Hz under a -j 3 suite the guest took over 8 s to log it (passes alone in ~2 s)
            assert q.wait(diag, 20_000, at_lv), q.text()[-2000:]
            # the last of its three lines: a RAW press while the app writes them to the card was missed on a loaded host
            assert q.wait(r"\[MJPEG\] yw ctl=", 10_000, at_lv), q.text()[-2000:]
            q.run(300)
            print(f"  ok  {label}: sensor diag matches {diag!r}")
        at_rec = len(q.log)
        press_raw(q)
        name = f"MJP_{seq:04d}.AVI"
        assert q.wait(rf"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\{name}", 35_000, at_rec), q.text()[-2500:]
        avi = sd / "KPHB/MJPEG" / name
        st = verify_avi(avi, w, h, 3, fps, q.text())
        assert q.wait(r"\[MJPEG\] yw ctl=", 10_000, at_lv), q.text()[-2000:]  # every entry's diag lines, for the checks at the end
        print(f"  ok  {name} ({label}): {w}x{h} @ {st['r_frame_rate']}, 3 frames, {avi.stat().st_size} B")

    # 3. Preset 2: 2.5K Scope 1:1 unbinned (mode 0x09 -> 6000x1200 -> 2560x1088 @ 30p)
    test_preset(2, 0xE3A04009, 2, "2.5K Scope 1:1", 2560, 1088, None)

    # 4. Preset 3: 3K 16:9 15p (eDebugLV=6 -> mode 0x24 -> 3000x2000 -> 2992x1680, stock SG timing with div=1).
    #    Picked inside LV first: SetupLiveView has already run, so the sensor keeps its mode and RAW records nothing
    #    (KP: such a "3K" clip was the stock 2000x800 frame); after LV is left and entered again it is real 3K.
    pick_preset(q, 1)
    q.run(500)
    at = len(q.log)
    press_raw(q)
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
    pick_preset(q, 2)
    word = read_u32(q, 0x406795CC)
    assert word == 0xE3A04006, f"expected 0xE3A04006 for HW Bench, got 0x{word:08x}"

    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
    q.run(800)

    at = len(q.log)
    press_raw(q)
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
    lvae = re.search(r"\[MJPEG\] lvae svr=\d+ shr=\d+ lva=(\d+,){10}\d+", log_text)  # the LV AE line after each sensor line
    assert lvae, log_text[-1500:]
    print(f"  ok  {lvae.group(0)}")
    # Check 3K AE VD times: 22p ~44560 us and 24p ~41710 us (the firmware's div=2 double count gave 133452 us)
    for ms in (41, 44):
        assert re.search(rf"\[MJPEG\] lvae .* lva=(\d+,){{8}}{ms}\d{{3}},\d+,1 lvcap=1 max=1vd", log_text), log_text[-2500:]
    print("  ok  3K LV AE VD time exact (22p ~44.6ms, 24p ~41.7ms)")
    # Exposure cap (on by default, no lv_cap in the INI): at most one sensor frame (LVA+0x6974) in every recording preset;
    # the bench preset leaves still LV's 6
    limits = re.findall(r"\[MJPEG\] lvae .* lva=(?:\d+,){10}(\d+) lvcap=1", log_text)
    assert limits.count("1") >= 6 and set(limits) <= {"1", "6"}, limits
    print(f"  ok  LV AE exposure at most one frame in {limits.count('1')} LV entries ({limits})")
    # Only the 3K entries have the debug mode's 6096x4144 YCC slots (48 MB apart); leaving the preset gives the slot
    # size back (the firmware never does), so the later LV entries have 6080x1334 slots (15 MB) again
    slots = [[int(x, 16) for x in m.split(",")] for m in re.findall(r"\[MJPEG\] yw .* slots=([0-9a-f,]{35})", log_text)]
    gaps = [min(abs(a - b) for a, b in zip(s, s[1:])) >> 20 for s in slots]
    assert gaps.count(48) == 3 and gaps[gaps.index(48) + 1] == 15, gaps  # the run ends in 3K LV
    print(f"  ok  LV slot size back to stock after the 3K preset (slot gaps MB per LV entry: {gaps})")

    ini = (sd / "KPHB/MJPEG.INI").read_text()
    assert ini.startswith("preset=12\n") and ini.count("preset=") == 1 and "max_frames=3\n" in ini, ini
    print("  ok  the list's choice is in MJPEG.INI, the other settings are kept")

    # 6. Exit LV and stop [MJPEG Video] cleanly; verify stock instruction restored
    q.hold("live", False)
    assert q.wait(r"New Mode Id 1$", 10_000, len(q.log)), q.text()[-1500:]
    q.run(500)
    at = len(q.log)
    toggle()
    assert q.wait(r"\[MJPEG\] stopped", 5000, at), q.text()[-1500:]
    assert len(re.findall(r"\[MJPEG\] list open", q.text())) == len(re.findall(r"\[MJPEG\] preset -> ", q.text())) == 8, \
        "GREEN+INFO (the launcher) must not open the preset list"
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
    (sd / "KPHB/MJPEG").mkdir(exist_ok=True)
    for n in range(1, 9):  # run alone: the clips here still start at MJP_0009
        (sd / f"KPHB/MJPEG/MJP_{n:04d}.AVI").touch()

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
    press_raw(q)
    assert q.wait(r"\[MJPEG\] SAVED C:\\KPHB\\MJPEG\\MJP_0009\.AVI", 180_000, at), q.text()[-2500:]
    avi = sd / "KPHB/MJPEG/MJP_0009.AVI"
    st = verify_avi(avi, 1920, 800, 400, None, q.text())
    assert int(re.search(r" blk=(\d+)", saved_line(q.text(), avi.name)).group(1)) > 4, "ring did not wrap"
    print(f"  ok  MJP_0009.AVI (1080p60, writer task): 400 frames @ {st['r_frame_rate']}, "
          f"{avi.stat().st_size} B, {saved_line(q.text(), avi.name).split(' drop=')[1]}")

    # 8. RAM burst (Preset 9, 360p200 slow-mo, burst_s=2) in the same live view (list: 5 -> 9; the source
    #    stays 2000x800): frames into an IMAGE pool block, then to the card; the block is freed (pool free total
    #    back to its value before the clip)
    at_p = len(q.log)
    pick_preset(q, 4)
    assert q.wait(r"\[MJPEG\] preset -> 9 ", 1000, at_p), q.text()[-1500:]
    q.run(500)

    def burst_clip(seq: int, how: str, why: str, stop=None):
        at_rec = len(q.log)
        press_raw(q)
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
    press_raw(q)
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
    press_raw(q)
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


def card_full(q: Session, sd: Path, record, seq: int) -> None:
    limit = 9 << 20
    hard = resource.prlimit(q.proc.pid, resource.RLIMIT_FSIZE)[1]
    line = record(seq, lambda: resource.prlimit(q.proc.pid, resource.RLIMIT_FSIZE, (limit, hard)), "card")
    resource.prlimit(q.proc.pid, resource.RLIMIT_FSIZE, (hard, hard))
    assert "WRITE ERROR" in line, line
    assert abs(float(re.search(r" cap=([\d.]+)", line)[1]) - 23.97) < 0.5, line  # the rate, not kept frames / time
    avi = sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI"
    frames = int(re.search(r" f=(\d+)", line)[1])
    data = avi.read_bytes()
    assert frames > 3 and len(data) <= limit, (line, len(data))
    check_sound(avi, line, frames, int.from_bytes(data[0x84:0x88], "little") / 1000)
    dec = subprocess.run(["ffmpeg", "-v", "error", "-i", str(avi), "-f", "null", "-"], capture_output=True, text=True)
    assert dec.returncode == 0 and not dec.stderr.strip(), dec.stderr
    n = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-count_packets", "-show_entries", "stream=nb_read_packets",
                        "-of", "csv=p=0", str(avi)], capture_output=True, text=True, check=True).stdout.strip()
    assert int(n) == frames, f"{n} pictures played, {frames} in the index: torn data behind the index"
    print(f"  ok  card write failed mid-clip: {frames} frames kept, index matches, decodes; {line.split(' stop=')[1]}")


def run_error_steps(q: Session, sd: Path, clip: Path) -> None:
    """3K 24p (timed start): the VSYNC counter restarts mid-clip, then a card write fails mid-clip."""
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(clip))
    shutil.rmtree(sd / "KPHB/MJPEG", ignore_errors=True)
    (sd / "KPHB/MJPEG.INI").write_text("preset=12\r\n", newline="")
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] started preset=12", 5000), q.text()[-1500:]
    q.press("menu", 150)
    q.run(500)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-2000:]
    q.run(1500)

    def record(seq: int, during, why: str) -> str:
        at = len(q.log)
        press_raw(q)
        assert q.wait(r"REC START", 10_000, at), q.text()[-1500:]
        during()
        assert q.wait(rf"\[MJPEG\] SAVED .*MJP_{seq:04d}\.AVI", 60_000, at), q.text()[-2500:]
        line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
        assert f" stop={why}" in line, line
        return line

    # 1. FUN_4067B11C sets the counter (LV service +0x7E8) to 0 and the expected value (+0x7EA) to 1 when the LV task
    #    missed a VSYNC. Three of these used to add 3 x 24 repeated frames (KP MJP_0069: 474).
    lv = read_u32(q, 0x410543EC)

    def restart_counter():
        q.run(1000)
        for _ in range(3):
            at = len(q.log)
            (sd / "KPHB/AGENT.IN").write_bytes(f"poke32 {lv + 0x7E8:#x} 0x10000\r\n".encode())
            assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-1500:]
            assert "ok" in (sd / "KPHB/AGENT.OUT").read_text()
            q.run(700)
        q.press("raw", 150)

    line = record(1, restart_counter, "raw")
    f, cap, dup, rst, miss = re.search(r" f=(\d+) cap=([\d.]+)fps .* dup=(\d+) rst=(\d+) .* miss=(\d+)", line).groups()
    assert int(rst) >= 3, line
    assert int(dup) <= int(miss) + 1, line   # one empty chunk per sensor frame lost, none for the restart itself
    assert abs(float(cap) - 23.97) < 0.5, line
    verify_avi(sd / "KPHB/MJPEG/MJP_0001.AVI", 2992, 1680, None, None, q.text())
    print(f"  ok  VSYNC counter restarted mid-clip: rst={rst} f={f} dup={dup} miss={miss}, cap {cap} fps")

    # 2. The card refuses data past 9 MB (EFBIG here, a full card on the KP): the third 4 MB block fails
    seq = 2
    card_full(q, sd, record, seq)
    seq += 1

    q.run(500)
    line = record(seq, lambda: (q.run(1000), q.press("raw", 150)), "raw")
    assert "ERROR" not in line, line
    verify_avi(sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI", 2992, 1680, None, None, q.text())
    print("  ok  the next clip is fine")

    # 3. The app stops while a clip runs: the clip is closed, the exposure limit and the sensor settings are back
    at = len(q.log)
    press_raw(q)
    assert q.wait(r"REC START", 10_000, at), q.text()[-1500:]
    q.run(500)
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] stopped", 10_000, at), q.text()[-1500:]
    line = saved_line(q.text(), f"MJP_{seq + 1:04d}.AVI")
    assert re.search(r" stop=(app|lv|src)\b", line) and "ERROR" not in line, line  # INFO of the combo leaves the LV mode
    # INFO ended live view, so the app leaves the limit alone: the next LV entry has to write it again
    q.hold("live", False)
    q.run(1500)
    at = len(q.log)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 25_000, at), q.text()[-1500:]
    q.run(1500)
    assert read_u32(q, read_u32(q, lv + 0xAA4) + 0x6974) == 6, "LV AE frame limit not back after a new LV entry"
    assert read_u32(q, read_u32(q, 0x410543FC) + 0x0C) >> 24 == 0, "eDebugLV still on"
    print("  ok  launcher opened and app stopped mid-clip: clip closed, exposure limit and eDebugLV restored")
    no_firmware_errors(q)


def run_prerec_steps(q: Session, sd: Path, clip: Path) -> None:
    """prerec_s=1: RAW arms a loop in RAM, 3 s later RAW writes the last second (loop logic: test_mjpeg_prerec.py)."""
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(clip))
    shutil.rmtree(sd / "KPHB/MJPEG", ignore_errors=True)
    (sd / "KPHB/MJPEG.INI").write_text("preset=12\r\nprerec_s=1\r\n", newline="")
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] started preset=12", 5000), q.text()[-1500:]
    q.press("menu", 150)
    q.run(500)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-2000:]
    q.run(1500)
    for seq, key, why, most in ((1, "raw", "raw", 24), (2, "sws", "shutter", 72)):
        at = len(q.log)
        press_raw(q)
        assert q.wait(r"REC START .* burst=1x", 10_000, at), q.text()[-1500:]
        q.run(3400)
        q.press(key, 150)
        assert q.wait(rf"\[MJPEG\] SAVED .*MJP_{seq:04d}\.AVI", 60_000, at), q.text()[-2500:]
        line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
        f, cap = re.search(r" f=(\d+) cap=([\d.]+)fps", line).groups()
        assert f" stop={why}" in line and "ERROR" not in line, line
        assert most - 6 <= int(f) <= most and abs(float(cap) - 23.97) < 0.5, line
        freed = re.findall(r"buffer freed: pool free (\d+) -> (\d+)", q.text())[-1]
        assert freed[0] == freed[1], freed
        verify_avi(sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI", 2992, 1680, None, None, q.text())
        print(f"  ok  pre-record, {key} after 3.4 s: the last {f} frames kept, cap {cap} fps, {line.split(' stop=')[1]}")
        q.run(1500)
        if seq == 1:  # the list: INFO steps the pre-record time, 1 -> 3 s
            at = len(q.log)
            q.press("green", 150)
            assert q.wait(r"\[MJPEG\] list open", 8000, at), q.text()[-1500:]
            q.run(200)
            for k in ("info", "ok"):
                q.press(k, 150)
                q.run(200)
            assert q.wait(r"\[MJPEG\] preset -> 12 .* pre=3s \(same\)", 8000, at), q.text()[-1500:]
            assert "prerec_s=3\n" in (sd / "KPHB/MJPEG.INI").read_text()
            q.run(500)

    # "5 s + ON" in the list (5, 10, then that): RAW keeps what came before and goes on, the next RAW ends the clip
    at = len(q.log)
    q.press("green", 150)
    assert q.wait(r"\[MJPEG\] list open", 8000, at), q.text()[-1500:]
    q.run(200)
    for k in ("info", "info", "info", "ok"):
        q.press(k, 150)
        q.run(200)
    assert q.wait(r"\[MJPEG\] preset -> 12 .* pre=5s goes on \(same\)", 8000, at), q.text()[-1500:]
    ini = (sd / "KPHB/MJPEG.INI").read_text()
    assert "prerec_s=5\n" in ini and "prerec_go=1\n" in ini and "motion=0\n" in ini, ini
    q.run(500)
    press_raw(q)
    assert q.wait(r"REC START .* burst=1x", 10_000, at), q.text()[-1500:]
    q.run(3000)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] goes on: \d+ frames", 5000, at), q.text()[-1500:]
    before = int(re.findall(r"goes on: (\d+) frames", q.text())[-1])
    q.run(3000)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] SAVED .*MJP_0003\.AVI", 60_000, at), q.text()[-2500:]
    line = saved_line(q.text(), "MJP_0003.AVI")
    f, cap = re.search(r" f=(\d+) cap=([\d.]+)fps", line).groups()
    assert " stop=raw" in line and " go " in line and " drop=0 " in line and "ERROR" not in line, line
    assert 60 <= before <= 90 and before + 66 <= int(f) <= before + 90 and abs(float(cap) - 23.97) < 0.5, (before, line)
    freed = re.findall(r"buffer freed: pool free (\d+) -> (\d+)", q.text())[-1]
    assert int(freed[1]) >= int(freed[0]) - 65536, freed
    verify_avi(sd / "KPHB/MJPEG/MJP_0003.AVI", 2992, 1680, None, None, q.text())
    print(f"  ok  pre-record that goes on: {before} frames before RAW, {f} in the clip, cap {cap} fps, {line.split(' stop=')[1]}")
    no_firmware_errors(q)


def run_motion_steps(q: Session, sd: Path, clip: Path) -> None:
    """prerec_s=3, motion=5: nothing while the picture stands still or gets brighter; a thing that moves ends the clip 1 s
    later, the clip starts before it, and the next one is armed by itself until RAW."""
    td = clip.parent
    still, bright = picture(td / "still.ppm"), picture(td / "bright.ppm", plus=25)
    things = [picture(td / f"{i}.ppm", at) for i, at in enumerate(((120, 200), (400, 150)))]

    def show(p):
        q.qom_set("/machine/kp-framesrc", "source", p)
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    show(still)
    shutil.rmtree(sd / "KPHB/MJPEG", ignore_errors=True)
    (sd / "KPHB/MJPEG.INI").write_text("preset=12\r\nprerec_s=3\r\nmotion=5\r\n", newline="")
    toggle_app(q)
    assert q.wait(r"\[MJPEG\] started preset=12", 5000), q.text()[-1500:]
    q.press("menu", 150)
    q.run(500)
    q.hold("live")
    assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-2000:]
    q.run(1500)
    at = len(q.log)
    press_raw(q)
    for seq, thing in enumerate(things, 1):
        assert q.wait(rf"REC START .*MJP_{seq:04d}\.AVI", 20_000, at), q.text()[-1500:]
        q.run(3000)
        if seq == 1:
            show(bright)
            q.run(1000)
        assert not q.wait(r"\[MJPEG\] motion", 100, at), "a still or brighter picture counted as movement"
        show(thing)
        t0 = q.guest_ms()
        assert q.wait(r"\[MJPEG\] motion", 3000, at), q.text()[-1500:]
        t_seen = q.guest_ms() - t0
        at = len(q.log)
        assert q.wait(rf"\[MJPEG\] SAVED .*MJP_{seq:04d}\.AVI .* stop=motion", 60_000, at), q.text()[-2500:]
        line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
        f = int(re.search(r" f=(\d+)", line)[1])
        assert 60 <= f <= 72 and "ERROR" not in line, line
        avi = sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI"
        verify_avi(avi, 2992, 1680, None, None, q.text())
        raw = subprocess.run(["ffmpeg", "-v", "error", "-i", str(avi), "-vf", "scale=48:32", "-pix_fmt", "gray", "-f", "rawvideo", "-"],
                             capture_output=True, check=True).stdout
        pics = [raw[i:i + 1536] for i in range(0, len(raw), 1536)]
        # the first picture that is not the clip's first one: the movement, a second before the end
        new = next(i for i, p in enumerate(pics) if max(abs(a - b) for a, b in zip(p, pics[0])) > 40)
        assert 15 <= len(pics) - new <= 45, (new, len(pics))
        print(f"  ok  movement seen after {t_seen} ms, clip {seq}: {len(pics)} frames, {new} of them before it")
    assert q.wait(r"REC START .*MJP_0003\.AVI", 20_000, at), "not armed again"
    q.run(1500)
    at = len(q.log)
    q.press("raw", 150)
    assert q.wait(r"\[MJPEG\] SAVED .*MJP_0003\.AVI .* stop=raw", 60_000, at), q.text()[-2500:]
    q.run(1500)
    assert not q.wait(r"REC START", 100, at), "RAW must end it"
    print("  ok  armed again after each clip, RAW ends it")
    no_firmware_errors(q)


def run_sound_steps(q: Session, sd: Path, clip: Path) -> None:
    """The sound track (verify_avi checks it in every clip) and the state of the audio input afterwards."""
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1800)
    q.qom_set("/machine/kp-framesrc", "source", str(clip))
    svc = read_u32(q, read_u32(q, 0x408D6598) + 4)
    drv, listener = read_u32(q, svc + 0xC0), read_u32(q, svc + 0xC8)
    seq = 0

    def state() -> int:
        return read_u32(q, svc + 0x3C) >> 16 & 0xFF

    def poke(cmd: str) -> None:
        at = len(q.log)
        (sd / "KPHB/AGENT.IN").write_bytes(cmd.encode() + b"\r\n")
        assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-1500:]
        assert "ok" in (sd / "KPHB/AGENT.OUT").read_text()

    def app(ini: str, lever: str) -> None:
        """Start the app with this INI, then live view."""
        q.hold(lever, False)
        q.run(1500)
        if seq:
            toggle_app(q)
            q.run(1000)
        at = len(q.log)
        (sd / "KPHB/MJPEG.INI").write_text(ini, newline="")
        toggle_app(q)
        assert q.wait(r"\[MJPEG\] started preset", 5000, at), q.text()[-1500:]
        q.press("menu", 150)
        q.run(500)
        at = len(q.log)
        q.hold(lever)
        assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-2000:]
        q.run(1500)

    def record(w: int, h: int, what: str, during, snd: str = r" snd=\d+/0 ") -> str:
        nonlocal seq
        seq += 1
        at = len(q.log)
        press_raw(q)
        assert q.wait(r"REC START", 10_000, at), q.text()[-1500:]
        during()
        name = f"MJP_{seq:04d}.AVI"
        assert q.wait(rf"\[MJPEG\] SAVED .*{name}", 60_000, at), q.text()[-2500:]
        line = saved_line(q.text(), name)
        assert re.search(snd, line), line
        assert read_u32(q, svc + 0xC8) == listener and state() == 1, "audio input not given back"
        freed = re.findall(r"buffer freed: pool free (\d+) -> (\d+)", q.text())[-1]
        assert freed[0] == freed[1], freed
        verify_avi(sd / "KPHB/MJPEG" / name, w, h, None, None, q.text())
        print(f"  ok  {what}: {line.split(' f=')[1][:22]} {line.split('wmax=')[1]}")
        return line

    def for_ms(ms: int, key: str = "raw"):
        return lambda: (q.run(ms), q.press(key, 150))

    # 1080p60 to the card: a frame (16.7 ms) is shorter than a sound chunk (30 ms)
    app("preset=5\r\n", "live")
    assert state() == 1, state()
    record(1920, 800, "1080p60 with sound", for_ms(3000))
    # The record DMA dies (its interrupt finds the driver "not recording"): every frame is kept, silence follows, and the
    # input still ends up idle
    flags = read_u32(q, drv + 0x5C)
    line = record(1920, 800, "audio DMA dead after 1 s", lambda: (
        q.run(1000), poke(f"poke32 {drv + 0x5C:#x} {flags & 0xFFFF00FF:#x}"), q.run(1000), q.press("raw", 150)), r" snd=\d+/[1-9]\d+ ")
    assert " drop=0 " in line, line
    record(1920, 800, "sound again in the next clip", for_ms(1000))
    app("preset=5\r\nprerec_s=1\r\n", "live")
    record(1920, 800, "pre-record 1080p60, the last second of 3.4", for_ms(3400))
    app("preset=6\r\nburst_s=1\r\nslowmo_out_fps=0\r\n", "live")
    record(1280, 720, "100 fps burst played at 100 fps", lambda: None)
    app("preset=5\r\nsound=0\r\n", "live")
    record(1920, 800, "sound=0", for_ms(700), r"wmax=\d+ms stop=raw")

    # Movie live view: the stock level meter runs there; the clip takes the input over and gives it back
    app("preset=5\r\n", "movie")
    assert state() == 12, state()
    at = len(q.log)
    press_raw(q)
    assert q.wait(r"REC START", 10_000, at), q.text()[-1500:]
    q.run(1500)
    q.press("raw", 150)
    seq += 1
    assert q.wait(rf"\[MJPEG\] SAVED .*MJP_{seq:04d}\.AVI", 60_000, at), q.text()[-2500:]
    line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
    assert re.search(r" snd=\d+/0 ", line), line
    q.run(3000)
    assert state() == 12, f"level meter not running again after the clip: {state()}"
    verify_avi(sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI", 1920, 800, None, None, q.text())
    print(f"  ok  clip in movie live view, the level meter is back: {line.split('wmax=')[1]}")
    movies = [movie.record(q, 1000)]            # the stock recorder, the app still on
    # A full press while a clip runs: the clip ends and the stock movie starts, with sound
    q.run(3000)
    press_raw(q)
    q.run(1000)
    movies.append(movie.record(q, 1000))
    seq += 1
    line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
    assert " stop=shutter" in line and re.search(r" snd=\d+/0 ", line), line
    q.run(1000)
    movs = sorted(sd.rglob("*.MOV"))
    assert len(movs) == 2, movs
    for mov, log in zip(movs, movies):
        movie.check(mov, log, red=False)
    print("  ok  stock movies after a clip, and out of a running one: sound unbroken")
    assert read_u32(q, svc + 0xC8) == listener

    # The power switch mid-clip: the clip is finished before the supply goes
    q.run(3000)
    press_raw(q)
    q.run(1000)
    at = len(q.log)
    q.hold("main", False)
    assert q.wait(r"PPU and DC/DC Shut Down", 15_000, at), q.text()[-1500:]
    seq += 1
    line = saved_line(q.text(), f"MJP_{seq:04d}.AVI")
    assert re.search(r" snd=\d+/0 ", line), line
    verify_avi(sd / f"KPHB/MJPEG/MJP_{seq:04d}.AVI", 1920, 800, None, None, q.text())
    print(f"  ok  power switch mid-clip: {line.split('wmax=')[1]}")
    no_firmware_errors(q)


if __name__ == "__main__":
    main("run_steps", "run_ring_burst_steps", "run_error_steps")
