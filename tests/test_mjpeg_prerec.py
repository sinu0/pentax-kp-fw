#!/usr/bin/env python3
"""MJPEG pre-record loop (mjpeg.c store_frame / loop_room / loop_close) built for the host: random clips with lost
frames, several laps and a full index are compared with a plain list of every frame stored."""
import shutil
import subprocess
import tempfile
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "mods/assets/kphb/mjpeg.c"

HOST = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#define MAX_FRAMES 700u
#define AVI_HDR_SIZE 4096u
#define MAX_AVI_BYTES 0xF0000000u
#define RING_BLKS 4u
static uint32_t g_idx_off[MAX_FRAMES], g_idx_len[MAX_FRAMES], g_blk_size, g_ring_head, g_ring_tail;
static uint8_t *g_ring;
static uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static void put_4cc(uint8_t *d, char a, char b, char c, char e) { d[0] = a; d[1] = b; d[2] = c; d[3] = e; }
static void put_le32(uint8_t *d, uint32_t v) { memcpy(d, &v, 4); }
static void mem_copy(void *d, const void *s, uint32_t n) { memcpy(d, s, n); }
static void ring_submit(uint32_t len) { (void)len; abort(); }
//CODE
#define TOTAL 6000
static uint32_t log_id[TOTAL * 4], log_len[TOTAL * 4];   /* id 0 = empty chunk */
int main(void) {
    static uint8_t jpg[4096];
    uint32_t laps = 0, moved = 0;
    for (uint32_t seed = 1; seed <= 300; seed++) {
        srand(seed);
        g_blk_size = 20000 + rand() % 60000;
        g_ring = malloc(g_blk_size);          /* exact size: the sanitizer sees a write past the block */
        rec_t *r = &g_rec;
        memset(r, 0, sizeof *r);
        r->cur = g_ring; r->burst = 1; r->keep = 5 + rand() % 300;
        uint32_t n = 0, vd = 0, count = 1 + rand() % (seed % 3 ? 400 : 5000), small = rand() % 2, per = 5 + rand() % 40;
        for (uint32_t i = 1; i <= count && n + 8 < TOTAL * 4; i++) {
            uint32_t gap = i > 1 && rand() % 10 == 0 ? rand() % 6 : 0, len = 8 + rand() % (small ? 60 : 4000);
            for (uint32_t g = 0; g < gap; g++) log_id[n] = 0, log_len[n++] = 0;
            log_id[n] = i; log_len[n++] = len;
            memset(jpg, (int)i, len); memcpy(jpg, &i, 4);
            vd += gap + 1;
            uint32_t pos = r->pos, fr = r->frames;
            assert(store_frame(jpg, len, vd * per, vd));
            laps += r->pos < pos; moved += r->frames < fr;
        }
        uint32_t seg[2][2];
        loop_close(r, per * 1000, seg);
        uint32_t f = r->frames, bytes = 0;
        assert(f && f <= r->keep && f <= n && seg[0][1] + seg[1][1] == r->movi_bytes);
        uint8_t *file = malloc(r->movi_bytes);
        memcpy(file, g_ring + seg[0][0], seg[0][1]);
        memcpy(file + seg[0][1], g_ring + seg[1][0], seg[1][1]);
        for (uint32_t i = 0; i < f; i++) {    /* exactly the last f frames, in order */
            uint32_t at = g_idx_off[i] - 4, len = g_idx_len[i], j = n - f + i, id = 0;
            assert(at == bytes && len == log_len[j] && !memcmp(file + at, "00dc", 4) && !memcmp(file + at + 4, &len, 4));
            if (len) memcpy(&id, file + at + 8, 4), assert(file[at + 7 + len] == (uint8_t)log_id[j] || len <= 4);
            assert(id == log_id[j]);
            bytes += 8 + len + (len & 1);
        }
        assert(bytes == r->movi_bytes && g_idx_len[0]);
        /* nothing thrown away early: below the frame limit the block is at least 3/4 used */
        if (f + 8 < r->keep && f < n) assert(bytes > g_blk_size / 4 * 3 || bytes + 6 * 4100 > g_blk_size);
        uint32_t span = r->t_last - r->t_first, want = (f - 1) * per;
        assert(r->t_last == vd * per && span + 2 + want / 50 >= want && span <= want + 2 + want / 50);
        free(file); free(g_ring);
    }
    assert(laps > 300 && moved > 20);
    printf("ok: 300 clips, %u laps, index moved %u times\n", laps, moved);
}
"""


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    text = SRC.read_text()
    code = text[text.index("typedef struct {\n    uint8_t *cur;"):text.index("/* KP self-check") if "/* KP self-check" in text
                else text.index("static int y_unwritten")]
    code = code[:code.index("\n}\n", code.index("static int store_frame(")) + 3]
    with tempfile.TemporaryDirectory(prefix="kp-prerec-") as td:
        c, exe = Path(td) / "t.c", Path(td) / "t"
        c.write_text(HOST.replace("//CODE", code))
        subprocess.run(["gcc", "-g", "-O1", "-fsanitize=address,undefined", "-o", exe, c], check=True)
        subprocess.run([exe], check=True)
    print("mjpeg prerec ok")


if __name__ == "__main__":
    main()
