"""Tests for tools/pfw.py. Run: .venv/bin/python -I tests/test_pfw.py"""
import random
import struct
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import pfw  # noqa: E402

FW = ROOT / "download" / "fwdc232b.bin"


def blocks(z: bytes) -> list:
    """Raw blocks of an LZ stream (incl. length word), without the end marker."""
    out, p = [], 0
    while (n := struct.unpack_from(">H", z, p)[0]) != 0:
        size = pfw.STORED_LEN if n == pfw.STORED_BLOCK else n
        assert n == pfw.STORED_BLOCK or n <= pfw.MAX_BLOCK, f"block length 0x{n:x}"
        out.append(z[p:p + 2 + size])
        p += 2 + size
    return out


def roundtrip(x: bytes) -> bytes:
    z = pfw.compress(x)
    y, end = pfw.decompress(z, 0)
    assert y == x and end == len(z), f"round trip failed for {len(x)} bytes"
    blocks(z)  # asserts block length limits
    return z


def test_compress_edge_cases():
    rnd = random.Random(1)
    cases = [
        b"", b"a", b"ab", b"abc", b"abcabc", b"a" * 10, b"a" * 11, b"a" * 266,
        bytes(0x6000), bytes(0x20001),  # long runs -> multi-byte length extension
        bytes(range(256)) * 300,  # offsets up to the 13-bit limit
        b"0123456789" * 1000,  # lots of length-10 candidates
        rnd.randbytes(0x8000 + 1),  # incompressible first block -> split into two blocks
        rnd.randbytes(0x20000),  # incompressible 0x6000 chunks -> stored 0xE000 blocks
        bytes(rnd.choice(b"\0\1\xe5\xe3") for _ in range(0x10000)),
    ]
    for x in cases:
        roundtrip(x)
    z = pfw.compress(rnd.randbytes(0x8000 + 0x6000))
    assert any(b[:2] == b"\xe0\x00" for b in blocks(z)), "expected a stored block"


def test_resource_resize():
    # different-size files: offsets must re-flow and parse back through resources()
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        files = {"A:\\x.bin": b"1" * 17, "A:\\Dir\\y.jpg": b"", "E:\\z.bin": b"2" * 32}
        for name, blob in files.items():
            p = pfw._res_path(out, name)
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(blob)
        area = pfw.res_area(out, list(files), 0x1400)
        d = bytes(pfw.RES_START) + area
        got = [(n, d[o:o + ln], o - pfw.RES_START) for n, o, ln in pfw.resources(d)]
        assert [(n, b) for n, b, _ in got] == list(files.items())
        assert [o for *_, o in got] == [0x1400, 0x1420, 0x1430]


def test_original_roundtrip():
    orig = FW.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        pfw.unpack(FW, out)
        main, dsp = (out / "main.bin").read_bytes(), (out / "dsp.bin").read_bytes()

        t = time.time()
        new = pfw.pack(out)  # runs pfw.check(): every understood header field vs the data
        print(f"pack (compress 0x{len(main):x} + 0x{len(dsp):x} bytes): {time.time() - t:.1f} s")

    # (a)+(b) every region decompresses to identical bytes
    nmain, nend = pfw.decompress(new, pfw.CODE_START)
    assert nmain == main and pfw.decompress(new, pfw.DSP_START)[0] == dsp
    assert list(pfw.resources(new)) == list(pfw.resources(orig))
    # resources + footer identical except the SYSV fix-up word (the main stream differs)
    assert new[pfw.RES_START:-4] == orig[pfw.RES_START:-4], "resource area not byte-identical"
    assert len(new) == len(orig) and pfw.checksum(new) == 0

    # (b) header: only the main packed size/sum may differ (main stream is not bit-exact)
    diff = {o for o in range(0, pfw.CODE_START, 4) if pfw.u32(new, o) != pfw.u32(orig, o)}
    assert diff <= {pfw.H_MAIN_PACKED, pfw.H_MAIN_PSUM}, f"header words differ: {sorted(map(hex, diff))}"

    # (c) packed main fits before the DSP partition
    assert nend <= pfw.DSP_START, f"main stream ends at 0x{nend:x}"
    print(f"main packed 0x{nend - pfw.CODE_START:x} (orig 0x{pfw.u32(orig, pfw.H_MAIN_PACKED):x}),"
          f" free 0x{pfw.DSP_START - nend:x}")

    # (d) bit-exact against Pentax's encoder: DSP stream fully, main mostly
    assert new[pfw.DSP_START:pfw.RES_START] == orig[pfw.DSP_START:pfw.RES_START]
    a, b = blocks(orig[pfw.CODE_START:]), blocks(new[pfw.CODE_START:])
    same = sum(x == y for x, y in zip(a, b))
    print(f"main blocks identical to original: {same}/{len(a)}")
    assert len(a) == len(b) and same >= 0.95 * len(a)


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            t = time.time()
            fn()
            print(f"ok {name} ({time.time() - t:.1f} s)")
