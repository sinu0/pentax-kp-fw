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
        main, subcpu = (out / "main.bin").read_bytes(), (out / "subcpu.bin").read_bytes()

        t = time.time()
        new, used, encoded = pfw.pack(out)  # runs pfw.check(): every understood header field vs the data
        print(f"pack (compress 0x{len(main):x} + 0x{len(subcpu):x} bytes): {time.time() - t:.1f} s")

    # (a)+(b) every region decompresses to identical bytes
    nmain, nend = pfw.decompress(new, pfw.CODE_START)
    assert nmain == main and pfw.decompress(new, pfw.SUBCPU_START)[0] == subcpu
    assert list(pfw.resources(new)) == list(pfw.resources(orig))
    # resources + footer identical except the SYSV fix-up word (the main stream differs)
    assert new[pfw.RES_START:-4] == orig[pfw.RES_START:-4], "resource area not byte-identical"
    assert len(new) == len(orig) and pfw.checksum(new) == 0
    assert camera_validate(main, new, subcpu), "camera's updater rejects the rebuilt file"

    # (b) header: only the main packed size/sum may differ (main stream is not bit-exact)
    diff = {o for o in range(0, pfw.CODE_START, 4) if pfw.u32(new, o) != pfw.u32(orig, o)}
    assert diff <= {pfw.H_MAIN_PACKED, pfw.H_MAIN_PSUM}, f"header words differ: {sorted(map(hex, diff))}"

    # (c) packed main fits before the sub-CPU partition
    assert nend <= pfw.SUBCPU_START, f"main stream ends at 0x{nend:x}"
    print(f"main packed 0x{nend - pfw.CODE_START:x} (orig 0x{pfw.u32(orig, pfw.H_MAIN_PACKED):x}),"
          f" free 0x{pfw.SUBCPU_START - nend:x}")

    # (d) bit-exact against Pentax's encoder: sub-CPU stream fully, main mostly
    assert new[pfw.SUBCPU_START:pfw.RES_START] == orig[pfw.SUBCPU_START:pfw.RES_START]
    a, b = blocks(orig[pfw.CODE_START:]), blocks(new[pfw.CODE_START:])
    same = sum(x == y for x, y in zip(a, b))
    print(f"main blocks identical to original: {same}/{len(a)}")
    assert len(a) == len(b) and same >= 0.95 * len(a) and (used, encoded) == (0, len(a))


def test_pack_reuse():
    """pack(base=original) copies the original's main blocks wherever they still decode the same."""
    orig = FW.read_bytes()
    marks = []
    main, _ = pfw.decompress(orig, pfw.CODE_START, marks=marks)
    starts = [s for _, s in marks]  # output offset of each block, then of the end marker
    assert list(zip(starts, starts[1:])) == list(pfw._chunks(len(main))), "blocks are not 0x8000, then 0x6000"
    stored = [k for k, (p, _) in enumerate(marks[:-1]) if orig[p:p + 2] == b"\xe0\x00"]
    k, j = len(starts) // 2, stored[0]
    cases = {  # name: (patch offset, blocks that must be encoded again)
        "middle of a block": (starts[k] + 0x100, {k}),
        "inside the next block's reach": (starts[k + 1] - 8, {k, k + 1}),
        "across a block boundary": (starts[k] - 2, {k - 1, k}),
        "across the start of a stored block": (starts[j] - 2, {j - 1, j}),
        "first byte": (0, {0}),
    }
    subcpu = pfw.decompress(orig, pfw.SUBCPU_START)[0]
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        pfw.unpack(FW, out)
        t = time.time()
        new, used, encoded = pfw.pack(out, FW)
        print(f"pack with base, nothing changed: {time.time() - t:.1f} s")
        assert new == orig and (used, encoded) == (len(starts) - 1, 0), "unchanged main must give the original file"

        for name, (off, redo) in cases.items():
            patched = bytearray(main)
            patched[off:off + 4] = bytes(b ^ 0xA5 for b in main[off:off + 4])
            (out / "main.bin").write_bytes(patched)
            t = time.time()
            new, used, encoded = pfw.pack(out, FW)
            print(f"pack with base, 4-byte patch {name}: {time.time() - t:.1f} s, {encoded} blocks encoded")
            assert pfw.check(new)[0] == patched, name
            a, b = blocks(orig[pfw.CODE_START:]), blocks(new[pfw.CODE_START:])
            assert len(a) == len(b) and {i for i, (x, y) in enumerate(zip(a, b)) if x != y} <= redo, name
            assert encoded == len(redo) and used == len(a) - len(redo), f"{name}: {used} reused, {encoded} encoded"
            assert camera_validate(main, new, subcpu), f"{name}: camera's updater rejects the file"


def camera_validate(main: bytes, fw: bytes, subcpu: bytes) -> bool:
    """Run the camera's FirmwareUpdateService::IsFirmwareDataValid (0x405f6ae4, type 2) in Unicorn.

    Service object: +0x4c project number, +0x6c file buffer, +0x70 decoded sub-CPU image (the camera
    decodes it with RELC hardware; we hand it pfw's decode). Log and assert return at once."""
    from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_ARM, Uc
    from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP
    obj, fbuf, dbuf, stack, ret = 0x60000000, 0x61000000, 0x62800000, 0x6F000000, 0x70000000
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    for base, size, data in ((0x40000000, 0x1300000, main), (obj, 0x1000, b""), (fbuf, 0x1300000, fw),
                             (dbuf, 0x20000, subcpu), (stack, 0x100000, b""), (ret, 0x1000, b"")):
        uc.mem_map(base, size)
        uc.mem_write(base, data)
    uc.mem_write(obj + 0x4C, struct.pack("<I", pfw.PROJECT))
    uc.mem_write(obj + 0x6C, struct.pack("<II", fbuf, dbuf))
    for stub in (0x40741954, 0x40742290):  # Log, assert
        uc.hook_add(UC_HOOK_CODE, lambda u, *_: u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR)),
                    begin=stub, end=stub)
    for reg, v in ((UC_ARM_REG_SP, stack + 0xFF000), (UC_ARM_REG_LR, ret), (UC_ARM_REG_R0, obj), (UC_ARM_REG_R1, 2)):
        uc.reg_write(reg, v)
    uc.emu_start(0x405F6AE4, ret)
    return uc.reg_read(UC_ARM_REG_R0) == 1


def test_updater_rules():
    """updater_check() must agree with the camera's own validation code on every mutation."""
    orig = FW.read_bytes()
    main, _ = pfw.decompress(orig, pfw.CODE_START)
    subcpu, _ = pfw.decompress(orig, pfw.SUBCPU_START)

    def fixed(fw):  # re-balance the file's SYSV sum, as pack() does
        fw = bytearray(fw)
        struct.pack_into("<I", fw, len(fw) - 4, 0)
        struct.pack_into("<I", fw, len(fw) - 4, -pfw.checksum(fw) & 0xFFFFFFFF)
        return bytes(fw)

    def put(buf, off, v, order="<"):
        buf = bytearray(buf)
        struct.pack_into(order + "I", buf, off, v)
        return bytes(buf)

    subcpu2 = put(subcpu, 0x200, pfw.u32(subcpu, 0x200) ^ 1)  # one changed byte in the sub-CPU image
    subcpu2_fixed = put(subcpu2, pfw.SUB_FIXUP, 0, ">")  # re-balanced the way pack() does
    subcpu2_fixed = put(subcpu2_fixed, pfw.SUB_FIXUP, -pfw.checksum(subcpu2_fixed, ">") & 0xFFFFFFFF, ">")
    unknown = orig
    for off in (0x34, 0x38, 0x44, 0xA0, 0xA4, 0xB0):  # size/sum fields the updater never reads
        unknown = put(unknown, off, 0)
    cases = {  # name: (file, subcpu image, camera accepts)
        "original": (orig, subcpu, True),
        "0x38 changed, sum re-balanced": (fixed(put(orig, 0x38, 0)), subcpu, True),
        "size/sum fields zeroed, re-balanced": (fixed(unknown), subcpu, True),
        "0x38 changed, sum not re-balanced": (put(orig, 0x38, 0), subcpu, False),
        "sum disabled by fix-up 0xffffffff": (put(put(orig, 0x38, 0), len(orig) - 4, 0xFFFFFFFF), subcpu, True),
        "type 4": (fixed(put(orig, 0x24, 4)), subcpu, False),
        "project 0x246": (fixed(put(orig, 0x18, 0x246)), subcpu, False),
        "header magic": (fixed(put(orig, 0x1F8, 0x02450246)), subcpu, False),
        "footer magic": (fixed(put(orig, len(orig) - 12, 0)), subcpu, False),
        "main not compressed": (fixed(put(orig, 0x1F4, 1)), subcpu, False),
        "sub-CPU byte changed": (orig, subcpu2, False),
        "sub-CPU byte changed, re-balanced": (orig, subcpu2_fixed, True),
        "sub-CPU magic": (orig, put(subcpu, 0x10000, 0), False),
    }
    for name, (fw, img, want) in cases.items():
        cam = camera_validate(main, fw, img)
        try:
            pfw.updater_check(fw, img)
            ours = True
        except AssertionError:
            ours = False
        assert cam == want and ours == want, f"{name}: camera {cam}, pfw {ours}, expected {want}"


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            t = time.time()
            fn()
            print(f"ok {name} ({time.time() - t:.1f} s)")
