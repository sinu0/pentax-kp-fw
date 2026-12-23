#!/usr/bin/env python3
"""The emulator's RAW coder (qemu/hw/misc/kp-rawenc.h) built for the host with sanitizers: made-up pictures against the Python coder
of dng_sample.py, the size limit, and, when `ext/samples` has real KP files and LibRaw's `unprocessed_raw` is there, the
pixels LibRaw reads from the DNG and the PEF coded again byte for byte."""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
from dng_sample import CLASSES, COUNTS, pack_ljpeg  # noqa: E402

HOST = r"""
#include <stdio.h>
#include <stdlib.h>
#include "kp-rawenc.h"
/* jpeg init w h limit in out code*15 len*15 */
int main(int c, char **v) {
    KpRawEnc e = { .jpeg = atoi(v[1]), .init = atoi(v[2]), .w = atoi(v[3]), .h = atoi(v[4]), .bits = 14 };
    size_t limit = strtoul(v[5], 0, 0), n = (size_t)e.w * e.h * 2;
    uint8_t *px = malloc(n), *out = malloc(limit + KP_RAWENC_SLACK);
    if (c != 38) return 9;
    for (int i = 0; i < 15; i++) { e.code[i] = atoi(v[8 + i]); e.len[i] = atoi(v[23 + i]); }
    FILE *f = fopen(v[6], "rb");
    if (fread(px, 1, n, f) != n) return 9;
    fclose(f);
    n = kp_rawenc(&e, px, out, limit);
    if (n > limit) return 3;
    f = fopen(v[7], "wb"); fwrite(out, 1, n, f); fclose(f);
}
"""


def canonical(counts, classes):
    code, n, codes, lens = 0, 0, [0] * 15, [0] * 15
    for length, count in enumerate(counts, 1):
        for _ in range(count):
            codes[classes[n]], lens[classes[n]] = code, length
            code, n = code + 1, n + 1
        code <<= 1
    return codes, lens


def tag(data, ifd, want):
    """Offset of an IFD entry's value field, or None."""
    for i in range(struct.unpack_from("<H", data, ifd)[0]):
        at = ifd + 2 + 12 * i
        if struct.unpack_from("<H", data, at)[0] == want:
            return at + 8
    return None


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    with tempfile.TemporaryDirectory(prefix="kp-raw-") as td:
        td = Path(td)
        exe, raw, out = td / "t", td / "raw", td / "out"
        (td / "t.c").write_text(HOST)
        subprocess.run(["gcc", "-g", "-O2", "-Wall", "-fsanitize=address,undefined", "-fno-sanitize-recover", "-I",
                        ROOT / "qemu/hw/misc", "-o", exe, td / "t.c"], check=True)

        def code(jpeg, init, w, h, table, limit):
            args = [exe, int(jpeg), init, w, h, limit, raw, out, *table[0], *table[1]]
            return subprocess.run([str(a) for a in args], env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}).returncode

        rnd, table = random.Random(5), canonical(COUNTS, CLASSES)
        for w, h in ((2, 1), (64, 48), (130, 77)):
            rows = [[rnd.choice((0, 16383, 128, rnd.randrange(16384), 8000 + x + y)) for x in range(w)] for y in range(h)]
            raw.write_bytes(b"".join(v.to_bytes(2, "little") for row in rows for v in row))
            want = pack_ljpeg(rows)
            want = want[want.index(b"\xff\xda") + 12:want.rindex(b"\xff\xd9")]
            assert code(True, 8192, w, h, table, w * h * 4 + 8) == 0 and out.read_bytes() == want, (w, h)
            assert code(True, 8192, w, h, table, len(want)) == 0, "just fits"
            assert code(True, 8192, w, h, table, len(want) // 2) == 3, "over the limit"
        print("  ok  made-up pictures as the Python coder codes them, the size limit")

        for name in ("IMGP0236.DNG", "IMGP0237.PEF"):
            real = ROOT / "ext/samples" / name
            if not real.exists() or not shutil.which("unprocessed_raw"):
                print(f"  skip: no ext/samples/{name} or unprocessed_raw")
                continue
            shutil.copy(real, td / name)
            subprocess.run(["unprocessed_raw", td / name], check=True, capture_output=True)
            pgm = next(p for p in td.glob(name + "*") if p.suffix == ".pgm")
            head, pixels = pgm.read_bytes().split(b"\n65535\n", 1)
            w, h = (int(v) for v in head.split()[-2:])
            px = array("H", pixels)
            px.byteswap()
            raw.write_bytes(px.tobytes())
            data = real.read_bytes()
            ifd = struct.unpack_from("<I", data, 4)[0]
            dng = name.endswith("DNG")
            if dng:
                ifd = struct.unpack_from("<I", data, struct.unpack_from("<I", data, tag(data, ifd, 330))[0])[0]
            off, n = (struct.unpack_from("<I", data, tag(data, ifd, t))[0] for t in (273, 279))
            want = data[off:off + n]
            if dng:
                dht = want.index(b"\xff\xc4") + 5
                table = canonical(want[dht:dht + 16], want[dht + 16:dht + 31])
                want = want[want.index(b"\xff\xda") + 12:-2]
            else:   # MakerNote tag 0x220: 14 bytes, then per class the code from bit 11 down and its length
                at = data.index(bytes.fromhex("20020700 3b000000"))
                note = data.rindex(b"PENTAX \0", 0, at)
                at = note + struct.unpack_from("<I", data, at + 8)[0] + 14
                codes, lens = struct.unpack_from("<15H", data, at), data[at + 30:at + 45]
                table = [c >> (12 - n) for c, n in zip(codes, lens)], lens
            assert code(dng, 8192 if dng else 0, w, h, table, w * h * 2) == 0
            got = out.read_bytes()
            assert got == want, (name, w, h, len(got), len(want), next((i for i, p in enumerate(zip(got, want)) if p[0] != p[1]), None))
            print(f"  ok  {name}: {w}x{h} coded again, the same {len(want)} bytes")
    print("raw codec ok")


if __name__ == "__main__":
    main()
