"""tests/test_soc_sdwriter_entry.py on QEMU (docs/mmio.md "Board version and the updater").

`main` jumps to the SD Writer only when DC P0.5 (shutter full press) and PD.1 (AF/AE-L) read low and, for board versions above
1, P9.1 (card door) reads low too. Checked for all 16 board versions and all 8 pin combinations (kp-gpio `board-ver` and
`held-pins`; the SD Writer banner or "New Mode Id 1" decides), then the CC's switch block for the same three pins on a running
machine. Not checked (the Python test does): the two P9.2 LED blinks. About 2 minutes.
"""
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from itertools import product
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

BLOCK = 0x41300020
PROP = "kp-gpio-held-pins"


def boot(ver, held):
    """True when `main` jumped to the SD Writer, False when the camera booted normally."""
    mask = sum(1 << i for i, down in enumerate(held) if down)
    with Session(args=["-global", f"kp-gpio.board-ver={ver}", "-global", f"kp-gpio.held-pins={mask}"]) as q:
        line = q.wait(r"SD Writer|New Mode Id 1(?!\d)", 15_000)
        assert line, (ver, held, q.text()[-800:])
        return "SD Writer" in line


def block(held):
    with Session() as q:
        assert q.wait(r"New Mode Id 1$", 15_000)
        q.run(1200)
        q.qom_set("/machine", PROP, sum(1 << i for i, down in enumerate(held) if down))
        q.run(400)  # afstart is debounced over several scans
        dump = q.qmp.hmp("xp /17bx 0x%x" % BLOCK)
    return bytes(int(b, 16) for b in re.findall(r"0x([0-9a-f]{2})\b", dump.split(":", 1)[1]))


def main():
    if not QEMU.exists():
        print("skip")
        return
    cases = list(product(range(16), product((0, 1), repeat=3)))
    with ThreadPoolExecutor(4) as pool:
        entries = list(pool.map(lambda c: boot(*c), cases))
    for (ver, held), entry in zip(cases, entries):
        want = held[0] and held[1] and (ver < 2 or held[2])  # P9.1 is tested only above version 1
        assert entry == bool(want), f"board version {ver}, held {held}: entry {entry}, expected {bool(want)}"
    assert sum(entries) == 16 + 2, sum(entries)
    print(f"16 versions x 8 pin combinations: {sum(entries)} entries (all three held: 16; shutter + AF/AE-L only: versions 0, 1); "
          "buttons released: normal boot on all 16 versions")

    idle, down = block((0, 0, 0)), block((1, 1, 1))
    assert len(idle) == len(down) == 17, (idle.hex(), down.hex())
    assert idle[5] & 3 == 3 and idle[7] & 4, idle.hex()
    assert down[5] & 3 == 0 and not down[7] & 4, down.hex()
    assert [b for i, b in enumerate(idle) if i not in (5, 7)] == [b for i, b in enumerate(down) if i not in (5, 7)]
    assert (idle[5] & ~3, idle[7] & ~4) == (down[5] & ~3, down[7] & ~4)
    print("CC switch block: P0.5 -> byte 5 bit 1, PD.1 -> byte 5 bit 0, P9.1 -> byte 7 bit 2; nothing else moves")


if __name__ == "__main__":
    main()
