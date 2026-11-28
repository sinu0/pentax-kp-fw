"""IMAGE pool (MemoryPool pool 0) across live view -> movie standby -> live view lever cycles on the QEMU `kp` machine:
the pool's free total must be the same in every live view and every movie standby, so no stub in the movie path keeps
a block (the way kp-stub-ppu.c once leaked PPU pool buffers, tests/test_qemu_ppu_pool.py). The lowest free-block end is
printed, not asserted: the firmware's first-fit pool can walk its blocks down without a leak (docs/stage4-stage6.md).
Skips without a QEMU build."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tests"))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from test_qemu_ppu_pool import free_blocks  # noqa: E402


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    seen = []
    with tempfile.TemporaryDirectory(prefix="kp-poolcyc-") as td:
        with Session(sdcard=Path(td), lens="kaf", mode="icount") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1700, turbo=True)   # the CC scans keys from about 1.5 s of guest time
            for lever in ("live", "movie", "live", "movie", "live"):
                at = len(q.log)
                q.hold("movie" if lever == "live" else "live", False)
                q.hold(lever)
                assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
                q.run(2500)
                blocks = free_blocks(q, 0)
                seen.append((lever, sum(n for _, n in blocks), min(a + n for a, n in blocks)))
    lines = "\n".join(f"  {lv:5} free {t} lowest free end {lo:#x}" for lv, t, lo in seen)
    assert len({t for _, t, _ in seen}) == 1, f"IMAGE pool free total changed (a block kept):\n{lines}"
    print(f"qemu pool cycles ok: IMAGE pool free {seen[0][1]} bytes in all {len(seen)} LV/movie steps\n{lines}")


if __name__ == "__main__":
    main()
