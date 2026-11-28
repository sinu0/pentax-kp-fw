"""KAF lens ROM 0x13..0x2d (docs/soc.md "KAF lens ROM"): `lens=kaf:HEX` with 46 bytes (HD DA 16-85 DC WR from a KP photo, byte 7 bit 5
set so the CC reads the rest) must land at the lens object's this+0xe4 (0x41049B38 + 0xe4): lens id 0xc8 at +0x13, byte 0x14 bit 5 set.
With the default test ROM (19 bytes, rest zero) +0x13 stays 0. Run: .venv/bin/python -I tests/test_qemu_lens_rom.py. Skips without QEMU."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

ROM_AT = 0x41049B38 + 0xE4   # the lens object is static in CC RAM (found by searching RAM for the ROM)
HEAD = bytes([0x18, 0xD4, 0x2D, 0xB5, 0x86, 0x03, 0x4F, 0x61, 0x51, 0x28, 0x89, 0x3C, 0x01, 0x11, 0xA6, 0xFB, 0, 0, 0])   # test ROM, byte 7 bit 5
TAIL = bytes.fromhex("c8216542 8c10b799 00000010 00bfb3c8 f8009000 307f0200 000100".replace(" ", ""))   # HD DA 16-85 DC WR, 0x13..0x2d


def rom_byte(q, n):
    return int(q.qmp.hmp(f"xp /1xb {ROM_AT + n:#x}").split(":")[1], 16)


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    assert len(HEAD + TAIL) == 46
    for lens, want in (("kaf:" + (HEAD + TAIL).hex(), (0xC8, 0x21)), ("kaf", (0, 0))):
        with Session(mode="icount", lens=lens) as q:
            assert q.wait(r"New Mode Id 1$", 40_000), q.text()[-1500:]
            q.run(1500, turbo=True)
            got = (rom_byte(q, 0x13), rom_byte(q, 0x14))
            print(lens[:8], "ROM 0x13, 0x14 =", got, "| log lines on lens/AF/errors:",
                  [l for l in q.text().splitlines() if re.search(r"lens|Lens|AfLens|ERROR|Exception", l)][-5:])
            assert got == want, (lens[:8], got)
    print("ok")


if __name__ == "__main__":
    main()
