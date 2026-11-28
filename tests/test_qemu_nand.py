"""Q5: the QEMU NAND controller (kp-nandc) through qtest, and the RELC decoder on the real firmware stream.

Skips without a QEMU build. Controller steps follow emu/soc/devices/nandc.py: erase, program by DMA (data and spare),
read back, a bad block that refuses erase and program, reset-done only with a NAND file, geometry registers.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import spawn  # noqa: E402

_TMP = tempfile.TemporaryDirectory()  # removed at exit

QEMU = ROOT / "ext/qemu/build/qemu-system-arm"
PORT, CTRL, GLUE, RAM = 0x32000000, 0x32800000, 0x3F000000, 0x40000000
PAGE, SPARE, PAGES = 2048, 64, 64
STATUS = CTRL + 0x410
DMA, DMA_WRITE = 0x01802000, 0x100


class Q:
    def __init__(self, *args):
        self.p = spawn([str(QEMU), "-M", "kp", "-accel", "qtest", "-qtest", "stdio", "-display", "none",
                                   "-serial", "none", "-monitor", "none", *args],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        r = self.p.stdout.readline().split()
        assert r and r[0] == "OK", (line, r)
        return r[1] if len(r) > 1 else None

    def rd(self, a):
        return int(self.cmd(f"readl {a:#x}"), 16)

    def wr(self, a, v):
        self.cmd(f"writel {a:#x} {v:#x}")

    def put(self, a, data):
        self.cmd(f"write {a:#x} {len(data)} 0x{data.hex()}")

    def get(self, a, n):
        return bytes.fromhex(self.cmd(f"read {a:#x} {n}")[2:])

    def close(self):
        self.p.stdin.close()
        try:
            self.p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.p.kill()

    def addr(self, block, page):
        self.wr(PORT, 0x08000000 | block << 6 | page)

    def erase(self, block):
        self.wr(STATUS, 0xFFFFFFFF)
        self.addr(block, 0)
        self.wr(PORT + 0x10, 0x01)
        return self.rd(STATUS)

    def dma(self, block, page, n, ram, write=False, spare=False):
        self.wr(STATUS, 0xFFFFFFFF)
        self.addr(block, page)
        self.wr(PORT + 0x10, 0x41 if spare else 0x42)
        for w in (DMA | (DMA_WRITE if write else 0) | n, ram, 0):
            self.wr(PORT + 0x10, w)
        return self.rd(STATUS)


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        nand = os.path.join(tmp, "k.nand")
        q = Q("-global", f"kp-nandc.file={nand}", "-global", "kp-nandc.blocks=8", "-global", "kp-nandc.bad=3")
        try:
            assert (q.rd(CTRL + 0x150), q.rd(CTRL + 0x170), q.rd(CTRL + 0x180)) == (PAGES, PAGE, SPARE)
            assert q.rd(STATUS) == 0
            q.wr(GLUE + 0x0C, 1)
            assert q.rd(STATUS) == 1 << 13, "reset done with a NAND file"
            assert q.erase(2) == 1 << 8, "erase done"
            data = bytes(range(256)) * (2 * PAGE // 256)
            spare = bytes(range(SPARE * 2))
            q.put(RAM, data)
            assert q.dma(2, 5, 2, RAM, write=True) == 1 << 2
            q.put(RAM + 0x10000, spare)
            assert q.dma(2, 5, 2, RAM + 0x10000, write=True, spare=True) == 1 << 2
            q.put(RAM, bytes(2 * PAGE))
            assert q.dma(2, 5, 2, RAM) == 1 << 2 and q.get(RAM, 2 * PAGE) == data, "data read back"
            q.put(RAM + 0x10000, bytes(2 * SPARE))
            assert q.dma(2, 5, 2, RAM + 0x10000, spare=True) == 1 << 2 and q.get(RAM + 0x10000, 2 * SPARE) == spare
            assert q.dma(2, 0, 1, RAM) == 1 << 2 and q.get(RAM, PAGE) == b"\xff" * PAGE, "other pages stay erased"
            assert q.erase(2) == 1 << 8 and q.dma(2, 5, 1, RAM) == 1 << 2 and q.get(RAM, PAGE) == b"\xff" * PAGE
            assert q.erase(3) == (1 << 8 | 1 << 5), "bad block refuses erase"
            q.put(RAM, data[:PAGE])
            assert q.dma(3, 1, 1, RAM, write=True) == (1 << 2 | 1), "bad block refuses program"
            assert q.erase(8) == (1 << 8 | 1 << 5), "block past the end"
            q.wr(STATUS, 4)
            assert q.rd(STATUS) & 4 == 0, "status clears on write of 1"
        finally:
            q.close()
        raw = Path(nand).read_bytes()
        assert len(raw) == 8 * PAGES * (PAGE + SPARE) and raw[3 * PAGES * (PAGE + SPARE) + PAGE] == 0, "file size, bad mark"
        q = Q()  # no file, boot pins 1: the model stays quiet, as the un-stubbed library needs
        try:
            q.wr(GLUE + 0x0C, 1)
            assert q.rd(STATUS) == 0, "no reset done without a file"
            assert q.erase(1) == 1 << 8 and q.rd(CTRL + 0x150) == PAGES
        finally:
            q.close()
    relc = ROOT / "tests/qemu/relc_selftest.c"
    exe = Path(_TMP.name) / "relc"
    subprocess.run(["cc", "-O2", "-Wall", "-o", str(exe), str(relc)], check=True)
    out = subprocess.run([str(exe), str(ROOT / "download/fwdc232b.bin"), "0x200", str(ROOT / "unpacked/main.bin")],
                         capture_output=True, text=True)
    assert out.returncode == 0 and out.stdout.startswith("ok"), out
    print("ok")


if __name__ == "__main__":
    sys.exit(main())
