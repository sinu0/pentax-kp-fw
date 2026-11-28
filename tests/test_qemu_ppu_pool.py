"""PPU memory pool (MemoryPool pool 1, 128 KB) across live-view half presses on the QEMU `kp` machine: the free total
must not shrink. PDSP register writes (FUN_403d9040, async) take two 0x8aa buffers from the pool and the SPI done
callback frees them; the PPU stub (kp-stub-ppu.c) once skipped that callback, so every write leaked 4.4 KB until
Alloc_2 gave NULL and FUN_403d9040 faulted at 0x403D907C (KPHB-caught abort in LiveViewSvc after ~30 AF runs).
Reads the uITRON free list like ref_mpl 0x4043e9e4. Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

POOLS = 0x41083B50     # MemoryPool table (FUN_4073d4e0), 0x18 per pool, +4 uITRON id (short)
MPLS = 0x40DA0774      # -> uITRON MPL control blocks, 0x20 each, id 1 first: +4 free list head, +0x14 unit
LEAK = 2 * 0x8AA       # one PDSP write's buffers


def free_blocks(q, pool=1):
    """(address, bytes) of each free block of MemoryPool `pool`, in free-list order."""
    w = lambda a: int(q.qmp.hmp(f"xp /1wx {a:#x}").split(":")[1], 16)  # noqa: E731
    cb = w(MPLS) + 0x20 * ((w(POOLS + 0x18 * pool + 4) & 0xFFFF) - 1)
    blocks, node = [], w(cb + 4)
    while node != cb + 4:
        blocks.append((node, w(node + 12) * w(cb + 0x14)))
        node = w(node)
    return blocks


def free_bytes(q, pool=1):
    return sum(n for _, n in free_blocks(q, pool))


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    with tempfile.TemporaryDirectory(prefix="kp-ppupool-") as td:
        with Session(sdcard=Path(td), lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.hold("live")
            assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
            q.run(1500)
            before = free_bytes(q)
            for _ in range(4):
                q.hold("sws")
                q.run(2500)
                q.hold("sws", False)
                q.run(1500)
            after = free_bytes(q)
    assert before - after < LEAK, f"PPU pool free {before} -> {after} after 4 half presses (leak)"
    print(f"qemu ppu pool ok: free {before} -> {after} bytes after 4 LV half presses")


if __name__ == "__main__":
    main()
