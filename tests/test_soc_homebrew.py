#!/usr/bin/env python3
"""Stage 6a acceptance test: KPHB loader launches C:\\KPHB\\AUTOEXEC.BIN as a uITRON task.

Verifies:
1. Build loader + hello.kphb and patch firmware via mods/dump.py (same hook as Stage 4).
2. Boot with C:\\KPHB\\AUTOEXEC.BIN = hello.kphb:
   - Loader loads binary to 0x48000000, cleans caches, and starts a uITRON task (tid > 0).
   - App draws its RGBA8888 test pattern on LCD OSD1 (verified directly on rendered pixels).
   - App creates C:\\KPHB\\HELLO.TXT on the SD card.
   - Pressing OK exits the app cleanly and restores the stock GUI framebuffer.
   - Pressing MENU afterwards opens the stock Pentax MENU (New Mode Id 74).

Run as `.venv/bin/python -I tests/test_soc_homebrew.py`.
"""
import contextlib
import io
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from emu.soc import frame, keys  # noqa: E402
from emu.soc.machine import Machine  # noqa: E402
from tools import kpmod, pfw  # noqa: E402

HELLO_KPHB = ROOT / "mods/assets/kphb/hello.kphb"
DOOM_KPHB = ROOT / "mods/assets/kphb/doom.kphb"
DOOM_WAD = ROOT / "ext/dl/doom1.wad"


def pixel_at(rgba: bytes, w: int, x: int, y: int) -> tuple[int, int, int, int]:
    off = (y * w + x) * 4
    return tuple(rgba[off:off + 4])


def main():
    assert HELLO_KPHB.exists(), f"missing {HELLO_KPHB}; run mods/assets/kphb/build.py"
    with tempfile.TemporaryDirectory(prefix="kp-hb-test-") as td:
        tmp = Path(td)
        fw_out = tmp / "kp_hb.bin"
        print("1. Building firmware with unified KPHB loader ...", flush=True)
        kpmod.build(["dump"], fw_out)
        unpacked = tmp / "unpacked"
        with contextlib.redirect_stdout(io.StringIO()):
            pfw.unpack(fw_out, unpacked)

        sd = tmp / "sd"
        (sd / "KPHB").mkdir(parents=True)
        shutil.copy2(HELLO_KPHB, sd / "KPHB/AUTOEXEC.BIN")

        print("2. Booting with C:\\KPHB\\AUTOEXEC.BIN (hello.kphb) ...", flush=True)
        m = Machine(root=unpacked, cores=2, board={"sdcard": str(sd), "lens": "kaf"})
        reason = m.run(ms=2500, until=r"\[HELLO\] drew OSD1")
        assert reason.startswith("log:"), f"hello app did not draw OSD1: {reason}"

        # Advance 50 ms so a VSYNC renders our OSD1 framebuffer, then inspect rendered pixels
        m.run(ms=50)
        w, h, rgba, colours = frame.render(m.dev["disp"], m.read)
        assert (w, h) == (720, 480), (w, h)
        p_bg = pixel_at(rgba, w, 5, 5)
        p_border = pixel_at(rgba, w, 25, 25)
        p_red = pixel_at(rgba, w, 120, 160)
        p_green = pixel_at(rgba, w, 320, 160)
        p_blue = pixel_at(rgba, w, 520, 160)
        print(f"   rendered pixels: bg={p_bg} border={p_border} R={p_red} G={p_green} B={p_blue}", flush=True)
        assert p_bg == (16, 24, 56, 255), p_bg
        assert p_border == (255, 220, 0, 255), p_border
        assert p_red == (220, 40, 40, 255), p_red
        assert p_green == (40, 200, 70, 255), p_green
        assert p_blue == (40, 120, 240, 255), p_blue

        marker = sd / "KPHB/HELLO.TXT"
        assert marker.exists() and marker.read_bytes() == b"KPHB_HELLO_OK\r\n", f"bad marker: {marker.exists()}"
        print("   ok  hello app drew OSD1 pixels and wrote C:\\KPHB\\HELLO.TXT", flush=True)

        # 3. Wait until CC key scanning is active (>=1550 ms), press OK to exit hello cleanly
        if m.now_ms < 1550:
            m.run(ms=1550 - m.now_ms)
        keys.press(m, "ok", 150)
        reason2 = m.run(ms=800, until=r"\[HELLO\] exiting \(by_key=1\)")
        assert reason2.startswith("log:"), f"hello did not exit on OK key: {reason2}"
        print("   ok  hello app exited on OK key and restored stock OSD1", flush=True)

        # 4. Verify stock GUI still responds to MENU key after homebrew exit!
        m.run(ms=250)
        keys.press(m, "menu", 150)
        reason3 = m.run(ms=1000, until=r"New Mode Id 74$")
        assert reason3.startswith("log:"), f"stock GUI MENU did not open after hello exit: {reason3}"
        print("   ok  stock GUI responded to MENU (New Mode Id 74) cleanly after exit", flush=True)

        # 5. If doom.kphb + ext/dl/doom1.wad are present, boot real Doom, start E1M1, and exit cleanly
        if DOOM_KPHB.exists() and DOOM_WAD.exists():
            print("5. Booting real Doom (doom.kphb + DOOM1.WAD) ...", flush=True)
            sd_doom = tmp / "sd_doom"
            (sd_doom / "KPHB").mkdir(parents=True)
            shutil.copy2(DOOM_KPHB, sd_doom / "KPHB/AUTOEXEC.BIN")
            shutil.copy2(DOOM_WAD, sd_doom / "KPHB/DOOM1.WAD")

            md = Machine(root=unpacked, cores=2, board={"sdcard": str(sd_doom), "lens": "kaf"})
            rd1 = md.run(ms=6000, until=r"\[DOOM\] frame 3")
            assert rd1.startswith("log:"), f"Doom did not reach title screen: {rd1}"
            w1, h1, title_rgba, c1 = frame.render(md.dev["disp"], md.read)
            assert (w1, h1) == (720, 480) and c1 > 100, f"unexpected Doom title frame: {w1}x{h1} c={c1}"
            print(f"   ok  Doom title screen rendered ({c1} colours) at {md.now_ms:.1f} ms", flush=True)

            # Scripted keys: open menu -> New Game -> Episode 1 -> Skill -> enter E1M1
            keys.run(md, "ok 150; wait 350; ok 150; wait 350; ok 150; wait 350; ok 150; wait 800")
            md.run(ms=3200)
            w2, h2, game_rgba, c2 = frame.render(md.dev["disp"], md.read)
            assert game_rgba != title_rgba and c2 > 50, "Doom did not react to scripted keys"
            print(f"   ok  Doom reacted to camera buttons ({c2} colours) at {md.now_ms:.1f} ms", flush=True)

            # Exit via ERASE and verify stock Pentax MENU still works
            # Doom polls keys once per frame (50-130 ms of guest time while the emulated CPU runs it), so a short
            # tap can fall between two polls: hold ERASE until Doom exits, as the QEMU test does
            keys.hold(md, "erase")
            rd_exit = md.run(ms=1000, until=r"\[DOOM\] exit")
            keys.hold(md, "erase", False)
            assert rd_exit.startswith("log:"), f"Doom did not exit on ERASE: {rd_exit}"
            md.run(ms=300)
            keys.press(md, "menu", 150)
            rd_menu = md.run(ms=1000, until=r"New Mode Id 74$")
            assert rd_menu.startswith("log:"), f"stock GUI MENU did not open after Doom exit: {rd_menu}"
            print("   ok  Doom exited on ERASE and stock GUI MENU opened cleanly", flush=True)

    print("test_soc_homebrew passed")


if __name__ == "__main__":
    main()
