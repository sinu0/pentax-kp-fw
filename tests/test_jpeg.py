#!/usr/bin/env python3
"""kphb_jpeg.h (the apps' JPEG writer) built for the host with sanitizers: pictures of odd sizes, flat, gradient and noise, read
back by ffmpeg without a complaint and close to the original; low quality is smaller; too little room is reported."""
import math
import os
import random
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST = r"""
#include <stdio.h>
#include <stdlib.h>
#include "kphb_jpeg.h"
int main(int c, char **v) {   /* in.rgb w h quality room out.jpg */
    (void)c;
    uint32_t w = atoi(v[2]), h = atoi(v[3]), room = atoi(v[5]);
    uint8_t *px = malloc(w * h * 3), *out = malloc(room);
    FILE *f = fopen(v[1], "rb");
    if (fread(px, 3, w * h, f) != w * h) return 9;
    fclose(f);
    static jpg_t j;
    jpg_start(&j, out, room, w, h, atoi(v[4]));
    for (uint32_t y = 0; y < h; y += 16) jpg_rows(&j, px + y * w * 3, w * 3);
    uint32_t n = jpg_end(&j);
    if (!n) return 3;
    f = fopen(v[6], "wb"); fwrite(out, 1, n, f); fclose(f);
    printf("%u\n", n);
}
"""


def picture(kind, w, h):
    rnd = random.Random(5)
    if kind == "noise":
        return rnd.randbytes(w * h * 3)
    if kind == "flat":
        return bytes((200, 30, 90)) * (w * h)
    return bytes(v for y in range(h) for x in range(w)
                 for v in (255 * x // w, 255 * y // h, int(127 + 127 * math.sin(x / 9) * math.cos(y / 7))))


def psnr(a, b):
    err = sum((x - y) ** 2 for x, y in zip(a, b)) / len(a)
    return 99.0 if not err else 10 * math.log10(255 * 255 / err)


def main():
    if not shutil.which("gcc") or not shutil.which("ffmpeg"):
        print("skip: no gcc or ffmpeg")
        return
    with tempfile.TemporaryDirectory(prefix="kp-jpeg-") as td:
        td = Path(td)
        exe, rgb, jpg = td / "t", td / "rgb", td / "o.jpg"
        (td / "t.c").write_text(HOST)
        subprocess.run(["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                        "-I", ROOT / "mods/assets/kphb", "-o", exe, td / "t.c"], check=True)

        def encode(px, w, h, quality, room=1 << 20):
            rgb.write_bytes(px)
            return subprocess.run([exe, rgb, str(w), str(h), str(quality), str(room), jpg], capture_output=True, text=True,
                                  env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})

        for kind, w, h, quality, least in (("gradient", 96, 64, 90, 34), ("gradient", 101, 53, 90, 33), ("gradient", 17, 1, 95, 28),
                                           ("flat", 33, 47, 90, 40), ("noise", 64, 48, 100, 11), ("gradient", 160, 120, 100, 36)):
            px = picture(kind, w, h)
            r = encode(px, w, h, quality)
            assert r.returncode == 0, (kind, w, h, r)
            back = subprocess.run(["ffmpeg", "-v", "warning", "-i", jpg, "-pix_fmt", "rgb24", "-f", "rawvideo", "-"], capture_output=True)
            noise = [line for line in back.stderr.splitlines() if b"deprecated pixel format" not in line]
            assert back.returncode == 0 and not noise and len(back.stdout) == len(px), (kind, w, h, back.stderr)
            got = psnr(px, back.stdout)
            assert got >= least, (kind, w, h, quality, got)
            print(f"  ok  {kind} {w}x{h} q{quality}: {r.stdout.strip()} bytes, {got:.1f} dB")
        px = picture("gradient", 160, 120)
        assert int(encode(px, 160, 120, 40).stdout) < int(encode(px, 160, 120, 90).stdout)
        for room in (100, 700, 1500, 3000):
            assert encode(px, 160, 120, 90, room).returncode == 3, room
    print("jpeg ok")


if __name__ == "__main__":
    main()
