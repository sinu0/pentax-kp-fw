"""Every runtime mod of patcher.kphb (C:\\KPHB\\MODS.INI) on a zero-flash launcher card in QEMU, on and off, as the
owner's camera boots it (the loader runs PATCHER.KPHB while MODS.INI exists; `./kp card --mode launcher --mods`).
Debug mode is on, as on a camera unlocked with `--enable-script-mode` ([DEBUG_MODE EN]), so the firmware draws its
"DebugMode" label.

- on: all keys (the generic patch32/patch16 are in test_qemu_patcher.py). Every patched word reads back the new value;
  the label is gone from its stock place and a "." sits in the bottom-right corner (screendump); with Highlight Alert
  (setting 0x8e) on, live view programs the LCD luminance alarm with high 235 and low 16 (YWTH); the camera still
  reaches mode 1, live view (mode 3), takes a picture (instant review, mode 4) and opens MENU (mode 74).
- off: the same keys commented out, as the menu's Mods tab saves them. The patcher applies nothing, every word keeps
  the stock firmware's value, the stock label box is drawn, YWTH is the stock 254 / off, and the same camera steps work.
Not checked here: what the bitrate, 25-minute and movie-AF words change in a recording (not modelled in QEMU); eye-AF
and usb_normal with a face and a cable plug are in test_qemu_mods_behaviour.py. The two boots run side by side. Skips without QEMU or magick."""
import shutil
import struct
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.armenc import AL, EQ, movw  # noqa: E402
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app  # noqa: E402

DEBUG_MODE = (0x40416D24, 0x40416D50)   # the two DEBUG_MODE flag getters (IsDebugMode 0x4071c3d8 calls the first)
YWTH_LCD = 0x200C4310       # LCD interface main layer luminance alarm thresholds (emu/kp/frame.py)
MODS = ["bitrate_factor_pct=150", "no_25min_limit=1", "zebra_high=235", "zebra_low=16", "movie_af_speed=1250",
        "movie_af_wobble_pct=75", "eye_af_side=1", "usb_normal=1", "debug_banner=."]


def w(op):
    return struct.unpack("<I", op)[0]


# address -> the word with all of MODS on (patcher.c)
PATCHED = {
    0x409AAA2C: w(movw(4, 31500, AL)), 0x409AAA18: w(movw(4, 21000, EQ)), 0x409AAA24: w(movw(4, 12000, EQ)),
    0x408E7524: 0x7FFFFFFF, 0x408E910C: 0x7FFFFFFF,
    0x4052255C: w(movw(2, 235, AL)), 0x40527260: w(movw(2, 235, AL)),
    0x40522554: w(movw(3, 16, AL)), 0x40527258: w(movw(3, 16, AL)),
    0x406CA02C: w(movw(5, 800, AL)), 0x406CA0D4: w(movw(5, 800, AL)),
    0x4091E7B0: struct.unpack("<I", struct.pack("<f", 956.25))[0],
    0x405CD638: 0x83A01001,
    0x404E66E8: 0xE3A00000, 0x404E66EC: 0xE12FFF1E,
    0x40E31370: 0x2E, 0x40E31374: 0, 0x40E31378: 0, 0x40A60C30: 0, 0x405B3D70: 0xE30002AC, 0x405B3D80: 0xE30001B0,
}
PATCHED16 = {0x40AAA740: 800, 0x40AAA750: 800, 0x40AAA758: 800, 0x40AAA760: 800}   # movie AF period, 1e6 / 1250 us
N_PATCHES = len(PATCHED) + len(PATCHED16)


def card(base, on):
    root, sd = kp_app.prepare("launcher", base)
    (sd / "KPHB/MODS.OFF").unlink()   # the card starts with the mods switched off
    mb = bytearray((root / "main.bin").read_bytes())
    for getter in DEBUG_MODE:
        struct.pack_into("<2I", mb, getter - 0x40000000, 0xE3A00001, 0xE12FFF1E)   # mov r0, #1; bx lr
    (root / "main.bin").write_bytes(mb)
    shutil.copy2(ROOT / "mods/assets/kphb/patcher.kphb", sd / "KPHB/PATCHER.KPHB")
    (sd / "KPHB/MODS.INI").write_text("".join(("" if on else "#") + m + "\r\n" for m in MODS))
    return root, sd


def word(q, addr, size=4):
    return int(q.qmp.hmp(f"xp /1{'w' if size == 4 else 'h'}x {addr:#x}").split(":")[1], 16)


def label(pixels):
    """Pixels of the label's red (255, 51, 51) in the stock DebugMode panel (264x48 at 456,384) and in the corner where
    the "." goes (x 715..717, y 467..472)."""
    step = len(pixels) // (720 * 480)
    def red(x0, y0, x1, y1):
        return sum(pixels[(y * 720 + x) * step:(y * 720 + x) * step + 3] == b"\xff33" for y in range(y0, y1)
                   for x in range(x0, x1))
    return red(456, 384, 720, 432), red(700, 455, 720, 480)


def agent(q, sd, lines):
    at = len(q.log)
    (sd / "KPHB/AGENT.IN").write_bytes("".join(f"{line}\r\n" for line in lines).encode())
    assert q.wait(r"\[AGENT\] done", 8000, at), q.text()[-1500:]
    return (sd / "KPHB/AGENT.OUT").read_text()


def boot(on, tmp):
    root, sd = card(tmp, on)
    stock = (root / "main.bin").read_bytes()
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount") as q:
        done = q.wait(r"\[PATCHER\] done: ok=\d+ err=\d+", 15_000)
        assert done, q.text()[-1500:]
        assert done.endswith(f"ok={N_PATCHES if on else 0} err=0"), done
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        q.run(max(0, 2500 - q.guest_ms()))   # the CC scans keys from about 1.5 s; the screen settles
        for addr, new in PATCHED.items():
            want = new if on else struct.unpack_from("<I", stock, addr - 0x40000000)[0]
            assert word(q, addr) == want, f"{'on' if on else 'off'}: {addr:#x} = {word(q, addr):#x}, not {want:#x}"
        for addr, new in PATCHED16.items():
            want = new if on else struct.unpack_from("<H", stock, addr - 0x40000000)[0]
            assert word(q, addr, 2) == want, f"{'on' if on else 'off'}: {addr:#x} = {word(q, addr, 2)}, not {want}"

        box, corner = label(q.screendump(tmp / "status.png")[2])

        assert "setting ok" in agent(q, sd, ["setting set 0x8e 1"]), "Highlight Alert on"
        at = len(q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
        q.run(1500)
        ywth = word(q, YWTH_LCD)
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 8000, at), q.text()[-1500:]
        q.run(800)

        at = len(q.log)
        q.hold("sws")
        q.run(800)
        q.hold("swr")
        q.run(300)
        q.hold("swr", False)
        q.hold("sws", False)
        assert q.wait(r"New Mode Id 4$", 30_000, at), q.text()[-1500:]
        q.run(2500)
        at = len(q.log)
        q.press("menu", 150)
        assert q.wait(r"New Mode Id 74$", 8000, at), [line for _, line in q.log if "Mode Id" in line or "IMGP" in line]
    assert len(list(sd.rglob("*.JPG"))) == 1, list(sd.rglob("*"))
    log = (sd / "KPHB/PATCHER.LOG").read_text()
    assert f"TOTAL ok={N_PATCHES if on else 0} err=0" in log, log
    return box, corner, ywth


def main():
    if not QEMU.exists() or not shutil.which("magick"):
        print("skip: needs QEMU and magick")
        return
    with tempfile.TemporaryDirectory(prefix="kp-mods-") as td:
        with ThreadPoolExecutor(2) as pool:
            on, off = pool.map(boot, (True, False), (Path(td) / "on", Path(td) / "off"))
    for name, (box, corner, ywth) in (("on", on), ("off", off)):
        print(f"mods {name}: label red px {box} in the DebugMode panel, {corner} in the corner; live view YWTH {ywth:#010x}")
    assert off[0] > 1000 and off[1] == 0, "stock: DebugMode in its panel"
    assert on[0] == 0 and 5 <= on[1] <= 40, "debug_banner=.: no panel, a dot in the corner"
    assert on[2] == (16 << 8) << 16 | 235 << 8 | 0xFF, f"zebra: YWTH {on[2]:#x}"
    assert off[2] & 0xFFFF == 254 << 8 | 0xFF and off[2] >> 16 == 0, f"stock zebra: YWTH {off[2]:#x}"
    print(f"qemu mods ok: {N_PATCHES} patches on and read back, all off = stock words; zebra in live view, "
          "label, live view, shot and MENU with both")


if __name__ == "__main__":
    main()
