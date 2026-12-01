"""KAF lens ROM 0x13..0x2d (docs/soc.md "KAF lens ROM"): `lens=kaf:HEX` with 46 bytes (HD DA 16-85 DC WR from a KP photo, byte 7 bit 5
set so the CC reads the rest) must land at the lens object's this+0xe4 (0x41049B38 + 0xe4): lens id 0xc8 at +0x13, byte 0x14 bit 5 set.
With the default test ROM (19 bytes, rest zero) +0x13 stays 0. The 64-byte lens page (tag 0x207 bytes 64..127, lens command 0xc0,
`FUN_400ba5cc`) must land at this+0x114, and its flag bits at +0xd6 (page byte 0x0f bits 1, 0 -> bits 5, 6) and +0xdc (bytes 0x10 and
0x24 bit 7 -> bits 0, 1). The page here is synthetic, laid out as the two KP photos' pages: 42 bytes (0x2a) with both "more" flags set, then
zeros. Run: .venv/bin/python -I tests/test_qemu_lens_rom.py. Skips without QEMU."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

ROM_AT = 0x41049B38 + 0xE4   # the lens object is static in CC RAM (found by searching RAM for the ROM)
HEAD = bytes([0x18, 0xD4, 0x2D, 0xB5, 0x86, 0x03, 0x4F, 0x61, 0x51, 0x28, 0x89, 0x3C, 0x01, 0x11, 0xA6, 0xFB, 0, 0, 0])   # test ROM, byte 7 bit 5
TAIL = bytes.fromhex("c8216542 8c10b799 00000010 00bfb3c8 f8009000 307f0200 000100".replace(" ", ""))   # HD DA 16-85 DC WR, 0x13..0x2d
PAGE = bytearray((i * 37 + 5) & 0x7F for i in range(0x2A)) + bytes(64 - 0x2A)
PAGE[0x0F], PAGE[0x10], PAGE[0x24] = 0x03, 0x80 | PAGE[0x10], 0x80 | PAGE[0x24]


def rom_byte(q, n):
    return int(q.qmp.hmp(f"xp /1xb {ROM_AT + n:#x}").split(":")[1], 16)


def lens_bytes(q, off, n):   # from the lens object (this = ROM_AT - 0xe4)
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})\b", q.qmp.hmp(f"xp /{n}xb {ROM_AT - 0xE4 + off:#x}")))


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    assert len(HEAD + TAIL) == 46
    for lens, want, page in (("kaf:" + (HEAD + TAIL + PAGE).hex(), (0xC8, 0x21), PAGE), ("kaf", (0, 0), bytes(64))):
        with Session(mode="icount", lens=lens) as q:
            assert q.wait(r"New Mode Id 1$", 40_000), q.text()[-1500:]
            q.run(1500, turbo=True)
            got = (rom_byte(q, 0x13), rom_byte(q, 0x14))
            print(lens[:8], "ROM 0x13, 0x14 =", got, "| log lines on lens/AF/errors:",
                  [l for l in q.text().splitlines() if re.search(r"lens|Lens|AfLens|ERROR|Exception", l)][-5:])
            assert got == want, (lens[:8], got)
            block, d6, dc = lens_bytes(q, 0x114, 64), lens_bytes(q, 0xD6, 1)[0], lens_bytes(q, 0xDC, 1)[0]
            print(" page at +0x114 ok:", block == page, f"+0xd6 {d6:#x} +0xdc {dc:#x}")
            assert block == page, block.hex()
            assert (d6 & 0x60, dc & 3) == ((0x60, 3) if any(page) else (0, 0)), (d6, dc)
    print("ok")


if __name__ == "__main__":
    main()
