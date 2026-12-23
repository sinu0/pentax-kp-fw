#!/usr/bin/env python3
"""MJPEG pre-record loop (mjpeg.c store_frame / loop_room / loop_close) built for the host: random clips with lost
frames, several laps and a full index are compared with a plain list of every frame stored. The sound ring holds sample
numbers, so the samples kept show whether the sound is unbroken and starts and ends with the kept frames."""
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
#define ram_ptr(p) 1
#define AUD_CHUNK_MAX 0x7000u
#define AUD_STEP_FR 1440u
#define AUD_RING 368640u
#define AUD_RING_FR 92160u
static uint16_t g_idx_aud[MAX_FRAMES + 1];
static uint32_t g_aud_ring32[AUD_RING_FR];
static uint8_t *g_aud_ring = (uint8_t *)g_aud_ring32;
static uint32_t g_aud_on, g_aud_dead, g_aud_got, g_aud_t0, g_aud_pos, g_aud_rp, g_aud_quiet, g_aud_sil, g_wr_err;
static uint32_t now, dead_at;                /* ms; the sound input dies then */
static uint32_t ticks(void) { return now; }
static void sleep_ms(uint32_t n) { now += n; }
static uint32_t g_wr_run;
static int go_write(void);
static void nap(uint32_t n) { sleep_ms(n); if (g_wr_run) go_write(); }
static int file_write(uint32_t h, const void *d, uint32_t n);
static const struct { uint32_t (*ticks_ms)(void); void (*sleep_ms)(uint32_t); int (*file_write)(uint32_t, const void *, uint32_t); }
    api_ = { ticks, nap, file_write }, *api = &api_;
static void mem_zero(void *d, uint32_t n) { memset(d, 0, n); }
static void cache_inv_dma(uint32_t a, uint32_t n) { (void)a; assert(n <= AUD_RING); }
static void aud_poll(void) {                 /* the DMA: sample i has the value i + 1 */
    if (now >= dead_at + 200u) g_aud_dead = 1;
    while (g_aud_got < now / 30u && g_aud_got < dead_at / 30u) {
        for (uint32_t i = 0; i < AUD_STEP_FR; i++) { uint32_t n = g_aud_got * AUD_STEP_FR + i; g_aud_ring32[n % AUD_RING_FR] = n + 1; }
        g_aud_got++;
    }
}
static void ring_submit(uint32_t len) { (void)len; abort(); }
#define WR_CHUNK_BYTES 3000u
static uint32_t g_wr_done, g_wr_fh, g_wr_max_ms, card_n;
static uint8_t *card;                        /* what the writer task has written */
static int file_write(uint32_t h, const void *d, uint32_t n) { (void)h; memcpy(card + card_n, d, n); card_n += n; return 1; }
//CODE
#define TOTAL 6000
static uint32_t log_id[TOTAL * 4], log_len[TOTAL * 4];   /* id 0 = empty chunk */
/* the 01wb chunk of n bytes at `bytes`: samples in step with the ones before; after the input died all 0 */
#define CHECK_SOUND(n) do { uint32_t n_ = (n); if (!n_) break; \
    assert(!memcmp(file + bytes, "01wb", 4) && !memcmp(file + bytes + 4, &n_, 4) && !(n_ & 3)); \
    for (uint32_t k_ = 0; k_ < n_ / 4; k_++, snd++) { uint32_t v_; memcpy(&v_, file + bytes + 8 + 4 * k_, 4); \
        if (!snd) first = v_; \
        if (!v_) alive = 0; else assert(alive && v_ == first + snd); } \
    bytes += 8 + n_; } while (0)
/* RAW in the middle: the loop goes on as a clip while a writer of random speed empties the ring. Nothing kept is lost,
 * every frame after it is there or counted as dropped, and the file is one unbroken row of chunks. */
static void goes_on(void) {
    static uint8_t jpg[4096];
    uint32_t drops = 0, laps = 0, whole = 0;
    for (uint32_t seed = 1; seed <= 400; seed++) {
        srand(seed);
        uint32_t sound = seed & 1, slow = seed % 4 == 3;
        g_blk_size = 150000 + rand() % 60000;   /* the last sound chunk can have 64 KB */
        g_ring = malloc(g_blk_size);
        rec_t *r = &g_rec;
        memset(r, 0, sizeof *r);
        r->cur = g_ring; r->burst = 1; r->keep = 5 + rand() % 200;
        card = malloc(8u << 20); card_n = g_wr_done = g_wr_run = 0;
        g_aud_on = sound; g_aud_dead = g_aud_got = g_aud_t0 = g_aud_sil = now = g_idx_aud[0] = 0; dead_at = 0x7fffffff;
        uint32_t per = 5 + rand() % 40, press = 2 + rand() % 200, count = press + 1 + rand() % 400, kept = 0, vd0 = 0;
        for (uint32_t i = 1; i <= count; i++) {
            uint32_t len = 8 + rand() % 3000, pos = r->pos;
            if (i == press) {
                g_go_sub = 0; loop_go(r, per * 1000); g_wr_run = 1;
                kept = r->frames; vd0 = i - 1 - kept;
                assert(kept);
            }
            memset(jpg, (int)i, len); memcpy(jpg, &i, 4);
            now = (i + 1) * per;
            assert(store_frame(jpg, len, i * per, i));
            if (r->go) for (int k = rand() % (slow ? 2 : 6); k--;) go_write();
            laps += r->go && r->pos < pos;
        }
        store_tail(r, per * 1000);
        g_wr_run = 0;
        while (g_go_sub != g_wr_done) assert(go_write());
        assert(card_n == r->movi_bytes && card_n == g_wr_done);
        uint32_t at = 0, f = r->frames, id, last = 0;
        for (uint32_t i = 0; i <= f; i++) {
            if (g_idx_aud[i]) { uint32_t n; assert(!memcmp(card + at, "01wb", 4)); memcpy(&n, card + at + 4, 4); assert(n == g_idx_aud[i]); at += 8 + n; }
            if (i == f) break;
            uint32_t len = g_idx_len[i], n;
            memcpy(&n, card + at + 4, 4);
            assert(g_idx_off[i] == at + 4 && !memcmp(card + at, "00dc", 4) && n == len);
            if (len) { memcpy(&id, card + at + 8, 4); assert(id == vd0 + 1 + i && card[at + 7 + len] == (uint8_t)id); last = id; }  /* in its own place */
            at += 8 + len + (len & 1);
        }
        assert(at == card_n && last && last <= count && f == last - vd0);
        drops += r->dropped; whole += !r->dropped;
        free(card); free(g_ring);
    }
    assert(laps > 300 && drops > 100 && whole > 150);
    printf("ok: 400 clips that go on after RAW, %u laps, %u without a lost frame, %u frames lost to slow cards\n", laps, whole, drops);
}
int main(void) {
    static uint8_t jpg[4096];
    uint32_t laps = 0, moved = 0, sounds = 0;
    int32_t worst = 0;
    for (uint32_t seed = 1; seed <= 300; seed++) {
        srand(seed);
        uint32_t sound = seed % 4 != 0;
        g_blk_size = (sound ? 60000 : 20000) + rand() % 60000;
        g_ring = malloc(g_blk_size);          /* exact size: the sanitizer sees a write past the block */
        rec_t *r = &g_rec;
        memset(r, 0, sizeof *r);
        r->cur = g_ring; r->burst = 1; r->keep = 5 + rand() % 300;
        uint32_t n = 0, vd = 0, count = 1 + rand() % (seed % 3 ? 400 : 5000), small = rand() % 2, per = 5 + rand() % 40;
        g_aud_on = sound; g_aud_dead = g_aud_got = g_aud_t0 = g_aud_sil = now = g_idx_aud[0] = 0;
        dead_at = seed % 8 == 1 ? 300 + rand() % 3000 : 0x7fffffff;
        for (uint32_t i = 1; i <= count && n + 8 < TOTAL * 4; i++) {
            uint32_t gap = i > 1 && rand() % 10 == 0 ? rand() % (6 < 149 / per ? 6 : 149 / per) : 0, len = 8 + rand() % (small ? 60 : 4000);
            for (uint32_t g = 0; g < gap; g++) log_id[n] = 0, log_len[n++] = 0;
            log_id[n] = i; log_len[n++] = len;
            memset(jpg, (int)i, len); memcpy(jpg, &i, 4);
            vd += gap + 1;
            uint32_t pos = r->pos, fr = r->frames;
            now = (vd + 1) * per;             /* stored while the next frame is encoded */
            assert(store_frame(jpg, len, vd * per, vd));
            laps += r->pos < pos; moved += r->frames < fr;
        }
        store_tail(r, per * 1000);
        uint32_t seg[2][2];
        loop_close(r, per * 1000, seg);
        uint32_t f = r->frames, bytes = 0;
        assert(f && f <= r->keep && f <= n && seg[0][1] + seg[1][1] == r->movi_bytes);
        uint8_t *file = malloc(r->movi_bytes);
        memcpy(file, g_ring + seg[0][0], seg[0][1]);
        memcpy(file + seg[0][1], g_ring + seg[1][0], seg[1][1]);
        uint32_t snd = 0, first = 0, alive = 1;
        for (uint32_t i = 0; i < f; i++) {    /* exactly the last f frames, in order */
            uint32_t at = g_idx_off[i] - 4, len = g_idx_len[i], j = n - f + i, id = 0;
            CHECK_SOUND(g_idx_aud[i]);
            assert(at == bytes && len == log_len[j] && !memcmp(file + at, "00dc", 4) && !memcmp(file + at + 4, &len, 4));
            if (len) memcpy(&id, file + at + 8, 4), assert(file[at + 7 + len] == (uint8_t)log_id[j] || len <= 4);
            assert(id == log_id[j]);
            bytes += 8 + len + (len & 1);
        }
        CHECK_SOUND(g_idx_aud[f]);
        assert(bytes == r->movi_bytes && g_idx_len[0]);
        if (sound) {                          /* it ends with the last frame and starts at most a DMA chunk before the first */
            uint32_t t1 = (vd + 1) * per, t0 = t1 - f * per;
            int32_t early = (int32_t)(t0 * 48 - (t1 * 48 - snd));
            assert(!g_idx_aud[0] && early >= 0 && early <= 1440 && (per < 30 || !early));
            assert(first == (alive || first ? t0 * 48 - early + 1 : 0));
            if (dead_at == 0x7fffffff) assert(alive);
            if (early > worst) worst = early;
            sounds++;
        } else assert(!snd);
        /* nothing thrown away early: below the frame limit the block is at least 3/4 used */
        if (f + 8 < r->keep && f < n) assert(bytes > g_blk_size / 4 * 3 || bytes + 6 * 4100 + sound * 30000 > g_blk_size);
        uint32_t span = r->t_last - r->t_first, want = (f - 1) * per;
        assert(r->t_last == vd * per && span + 2 + want / 50 >= want && span <= want + 2 + want / 50);
        free(file); free(g_ring);
    }
    assert(laps > 300 && moved > 20);
    goes_on();
    printf("ok: 300 clips, %u laps, index moved %u times, %u with sound, which starts at most %d ms early\n", laps, moved, sounds, worst / 48);
}
"""


def main():
    if not shutil.which("gcc"):
        print("skip: no gcc")
        return
    text = SRC.read_text()
    code = text[text.index("typedef struct {\n    uint8_t *cur;"):text.index("/* KP self-check") if "/* KP self-check" in text
                else text.index("static int y_unwritten")]
    code = code[:code.index("\n}\n", code.index("static void store_tail(")) + 3]
    code = text[text.index("#define GO_NONE"):text.index("static void writer_task(")] + code
    code = code.replace('__asm__ volatile("dmb" : : : "memory");', "")
    with tempfile.TemporaryDirectory(prefix="kp-prerec-") as td:
        c, exe = Path(td) / "t.c", Path(td) / "t"
        c.write_text(HOST.replace("//CODE", code))
        subprocess.run(["gcc", "-g", "-O1", "-fsanitize=address,undefined", "-Wno-pointer-to-int-cast", "-o", exe, c], check=True)
        subprocess.run([exe], check=True)
    print("mjpeg prerec ok")


if __name__ == "__main__":
    main()
