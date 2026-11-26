#!/usr/bin/env python3
"""Stage 6 KPHB homebrew loader (hello.kphb + real Doom) acceptance test on QEMU MTTCG.

Skips without a QEMU build. Run as `.venv/bin/python -I tests/test_qemu_homebrew.py`.
"""
import contextlib
import io
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu import png  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kpmod, pfw  # noqa: E402

HELLO_KPHB = ROOT / "mods/assets/kphb/hello.kphb"
DOOM_KPHB = ROOT / "mods/assets/kphb/doom.kphb"
DOOM_WAD = ROOT / "ext/dl/doom1.wad"


def pixel_at(rgba: bytes, w: int, x: int, y: int) -> tuple[int, int, int, int]:
    off = (y * w + x) * 4
    return tuple(rgba[off : off + 4])


def grab_rgba(q: Session, path: Path) -> tuple[int, int, bytes, int]:
    w, h, _, colours = q.screendump(path)
    pw, ph, pixels, pal = png.read(path)
    assert (pw, ph) == (w, h)
    rgba = b"".join(bytes(pal[i]) for i in pixels) if pal else pixels
    return w, h, rgba, colours


def main():
    if not QEMU.exists():
        print("skip")
        return
    assert HELLO_KPHB.exists(), f"missing {HELLO_KPHB}; run mods/assets/kphb/build.py"

    with tempfile.TemporaryDirectory(prefix="kp-qemu-hb-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_hb.bin"
        kpmod.build(["dump"], fw_out)
        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        # 1. hello.kphb: OSD1 pixels, SD write, OK exit, stock MENU
        sd_hello = tmp / "sd_hello"
        (sd_hello / "KPHB").mkdir(parents=True)
        shutil.copy2(HELLO_KPHB, sd_hello / "KPHB/AUTOEXEC.BIN")
        with Session(sdcard=sd_hello, root=unpacked, lens="kaf") as q:
            assert q.wait(r"\[HELLO\] drew OSD1", 10_000), q.text()[-1500:]
            q.run(100)
            w, h, rgba, _ = grab_rgba(q, tmp / "hello.png")
            assert (w, h) == (720, 480)
            assert pixel_at(rgba, w, 5, 5) == (16, 24, 56, 255)
            assert pixel_at(rgba, w, 25, 25) == (255, 220, 0, 255)
            assert pixel_at(rgba, w, 120, 160) == (220, 40, 40, 255)
            assert pixel_at(rgba, w, 320, 160) == (40, 200, 70, 255)
            assert pixel_at(rgba, w, 520, 160) == (40, 120, 240, 255)
            marker = sd_hello / "KPHB/HELLO.TXT"
            assert marker.exists() and marker.read_bytes() == b"KPHB_HELLO_OK\r\n"

            # Wait until CC key scanning is active (>= 1600 ms guest) before pressing OK
            if q.guest_ms() < 1600:
                q.run(1650 - q.guest_ms())
            q.press("ok", 180)
            assert q.wait(r"\[HELLO\] exiting \(by_key=1\)", 5000), q.text()[-1500:]
            q.run(300)
            q.press("menu", 150)
            assert q.wait(r"New Mode Id 74$", 5000), q.text()[-1500:]
        print("  ok  QEMU hello.kphb (OSD1 pixels + HELLO.TXT + OK exit + MENU Mode 74)", flush=True)

        # 2. Real Doom (doom.kphb + DOOM1.WAD) in real-time MTTCG
        if DOOM_KPHB.exists() and DOOM_WAD.exists():
            sd_doom = tmp / "sd_doom"
            (sd_doom / "KPHB").mkdir(parents=True)
            shutil.copy2(DOOM_KPHB, sd_doom / "KPHB/AUTOEXEC.BIN")
            shutil.copy2(DOOM_WAD, sd_doom / "KPHB/DOOM1.WAD")
            with Session(sdcard=sd_doom, root=unpacked, lens="kaf") as q:
                assert q.wait(r"\[DOOM\] frame 3", 12_000), q.text()[-1500:]
                w1, h1, title_rgba, c1 = grab_rgba(q, tmp / "doom_title.png")
                assert (w1, h1) == (720, 480) and c1 > 100, (w1, h1, c1)
                print(f"  ok  QEMU Doom title screen ({c1} colours, guest={q.guest_ms()} ms)", flush=True)

                # Wait until CC key scanning is active, then start E1M1 and exit cleanly via ERASE
                if q.guest_ms() < 1650:
                    q.run(1700 - q.guest_ms(), turbo=True)
                for _ in range(4):
                    q.press("ok", 150)
                    q.run(350)
                q.run(500)
                _, _, game_rgba, c2 = grab_rgba(q, tmp / "doom_game.png")
                assert game_rgba != title_rgba and c2 > 50, "Doom did not react to camera keys on QEMU"
                print(f"  ok  QEMU Doom E1M1 gameplay ({c2} colours, guest={q.guest_ms()} ms)", flush=True)

                # Press MENU + SWS + SWR while in Doom and verify stock camera GUI/shutter stays silent!
                log_before = len(q.text())
                q.press("menu", 150)
                q.run(250)
                q.press("menu", 150)
                q.run(250)
                q.press("sws", 150)
                q.run(150)
                q.press("swr", 150)
                q.run(400)
                during_log = q.text()[log_before:]
                assert "New Mode Id 74" not in during_log, f"stock MENU leaked during Doom:\n{during_log}"
                assert "[DOOM] frame" in during_log, f"Doom stopped rendering after SWR/MENU:\n{during_log}"
                print("  ok  QEMU Doom isolated from stock GUI/shutter (MENU+SWS+SWR caused zero camera mode switch or hang)", flush=True)

                q.hold("erase", True)
                try:
                    assert q.wait(r"\[DOOM\] exit\(0\)", 5000), q.text()[-1500:]
                finally:
                    q.hold("erase", False)
                q.run(300)
                q.press("menu", 150)
                assert q.wait(r"New Mode Id 74$", 5000), q.text()[-1500:]
            print("  ok  QEMU Doom exited on ERASE and stock GUI MENU opened cleanly", flush=True)

    print("qemu homebrew ok")


if __name__ == "__main__":
    main()
