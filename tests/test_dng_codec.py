#!/usr/bin/env python3
"""kphb_dng.h (lossless JPEG in the KP's DNG) built for the host with sanitizers: made-up pictures there and back, torn and
corrupt files, and, when `ext/samples` has a real KP file, that file packed again byte for byte and its pixels
against ffmpeg's."""
import os
import shutil
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
from dng_sample import make_kp_dng  # noqa: E402

HOST = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kphb_dng.h"
/* in.dng raw.bin out.dng: decode to raw.bin, pack again into out.dng. Exit 3 = refused, 4 = bad data */
int main(int c, char **v) {
    (void)c;
    static dng_t d;
    FILE *f = fopen(v[1], "rb");
    fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
    uint8_t *b = malloc(sz);
    if (fread(b, 1, sz, f) != (size_t)sz) return 9;
    fclose(f);
    if (!dng_open(b, sz, &d)) return 3;
    uint32_t room = d.w * d.h * 4 + d.w * 8 + 4096;
    uint16_t *px = malloc(d.w * d.h * 2);
    uint8_t *out = malloc(room);
    dng_rd_t r; dng_read_start(&r, &d, b);
    for (uint32_t y = 0; y < d.h; y++) dng_row(&r, &d, px + y * d.w);
    if (r.bad) return 4;
    f = fopen(v[2], "wb"); fwrite(px, 2, d.w * d.h, f); fclose(f);
    if (!d.packed) return 0;
    dng_wr_t w; dng_write_start(&w, &d, b, out, room);
    for (uint32_t y = 0; y < d.h; y++) dng_put_row(&w, &d, px + y * d.w);
    uint32_t n = dng_write_end(&w);
    if (!n) return 5;
    dng_patch(b, &d, n);
    f = fopen(v[3], "wb");
    fwrite(b, 1, d.off, f); fwrite(out, 1, n, f); fwrite(b + d.off + d.len, 1, sz - d.off - d.len, f);
    fclose(f);
    printf("%ux%u %u bits, strip %u -> %u\n", d.w, d.h, d.bits, d.len, n);
}
"""


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    with tempfile.TemporaryDirectory(prefix="kp-dng-") as td:
        td = Path(td)
        exe, raw, out = td / "t", td / "raw", td / "out.dng"
        (td / "t.c").write_text(HOST)
        subprocess.run(["gcc", "-g", "-O2", "-Wall", "-fsanitize=address,undefined", "-fno-sanitize-recover", "-I",
                        ROOT / "mods/assets/kphb", "-o", exe, td / "t.c"], check=True)

        env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}

        def run(path):
            return subprocess.run([exe, path, raw, out], capture_output=True, text=True, env=env)

        import random
        rnd = random.Random(5)
        for n, (w, h) in enumerate(((2, 1), (64, 48), (130, 77))):
            rows = [[rnd.choice((0, 16383, 128, rnd.randrange(16384), 8000 + x + y)) for x in range(w)] for y in range(h)]
            data = make_kp_dng(rows)
            (td / "in.dng").write_bytes(data)
            res = run(td / "in.dng")
            want = b"".join(v.to_bytes(2, "little") for row in rows for v in row)
            assert res.returncode == 0 and raw.read_bytes() == want, (w, h, res)
            assert out.read_bytes() == data, "packed again: another file"  # same table, so byte for byte
        for i in range(400):  # torn or corrupt: refused, bad or other pixels, never a crash (sanitizers)
            bad = bytearray(data)
            if i % 2:
                bad = bad[:rnd.randrange(16, len(bad))]
            for _ in range(rnd.randrange(1, 6)):
                bad[rnd.randrange(8, len(bad))] = rnd.randrange(256)
            (td / "bad.dng").write_bytes(bad)
            res = run(td / "bad.dng")
            assert res.returncode in (0, 3, 4, 5), (i, res)
        print("  ok  made-up pictures there and back, 400 corrupt files")

        real = ROOT / "ext/samples/IMGP0236.DNG"
        if real.exists() and shutil.which("ffmpeg"):
            res = run(real)
            assert res.returncode == 0, res
            assert out.read_bytes() == real.read_bytes(), "packed again: not the KP's own file"
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", real, "-map", "0:v:0", "-f", "rawvideo", td / "ff"], check=True)
            # ffmpeg takes black (128) off, scales white (16254) to 65535 and multiplies red and blue: compare the greens
            px, ff, wide = (array("H", raw.read_bytes()), array("H", (td / "ff").read_bytes()), 6112)
            for y in range(0, 4060, 53):
                for x in range(1 - (y & 1), wide, 2):
                    v = max(px[y * wide + x] - 128, 0) * 65535 / (16254 - 128)
                    assert abs(min(v, 65535) - ff[y * wide + x]) <= 1, (x, y, px[y * wide + x], ff[y * wide + x])
            print(f"  ok  {real.name}: {res.stdout.strip()}, the same file; greens as ffmpeg decodes them")
        else:
            print("  skip: no ext/samples/IMGP0236.DNG or ffmpeg")
    print("dng codec ok")


if __name__ == "__main__":
    main()
