#ifndef KPHB_LIVEND_H
#define KPHB_LIVEND_H
/* Live ND: the sums of live-view frames and the rule for when a piece of a frame may be read. No firmware calls;
 * tests/test_livend.py runs this code against a plain reference and a simulated camera. */
#include <stdint.h>

/* --- Sums. n = bytes of a row, any number; rows start on a word and are padded to one. ---
 * 4 pixels become two words of 16-bit sums: bytes 0 and 2, then 1 and 3. 256 frames fit (256 x 255 < 65536). */
#define ND_ROW __attribute__((noinline)) static void   /* inlined, their loops ran out of registers */

static uint32_t nd_last(const uint32_t *p, uint32_t n) { return *p & ((1u << 8u * (n & 3u)) - 1u); }

static uint32_t nd_uxtab16(uint32_t a, uint32_t b) { __asm__("uxtab16 %0, %1, %2" : "=r"(a) : "r"(a), "r"(b)); return a; }
static uint32_t nd_uxtab16r(uint32_t a, uint32_t b) { __asm__("uxtab16 %0, %1, %2, ror #8" : "=r"(a) : "r"(a), "r"(b)); return a; }

/* Whole 32-byte lines out of the live-view slot */
ND_ROW nd_copy(uint32_t *d, const uint32_t *p, uint32_t n) {
    typedef struct { uint32_t w[8]; } line_t;
    for (const uint32_t *e = p + ((n + 31u) >> 5) * 8u; p != e; p += 8, d += 8) {
        __builtin_prefetch(p + 24);
        *(line_t *)(void *)d = *(const line_t *)(const void *)p;
    }
}

ND_ROW nd_add(uint32_t *s, const uint32_t *p, uint32_t n) {
    for (const uint32_t *e = p + (n >> 3) * 2u; p != e; p += 2, s += 4) {
        const uint32_t a = p[0], b = p[1];
        __builtin_prefetch(s + 24);
        s[0] = nd_uxtab16(s[0], a); s[1] = nd_uxtab16r(s[1], a);
        s[2] = nd_uxtab16(s[2], b); s[3] = nd_uxtab16r(s[3], b);
    }
    if (n & 4u) { s[0] = nd_uxtab16(s[0], *p); s[1] = nd_uxtab16r(s[1], *p++); s += 2; }
    if (n & 3u) { const uint32_t a = nd_last(p, n); s[0] = nd_uxtab16(s[0], a); s[1] = nd_uxtab16r(s[1], a); }
}

/* The sums and their weight are halved when they are full; `words` = both planes */
ND_ROW nd_halve(uint32_t *s, uint32_t words) {
    for (uint32_t *e = s + words; s != e; s++) *s = *s >> 1 & 0x7FFF7FFFu;
}

/* weight = 256 per frame, halved with the sums: 256..65536. (sum * nd_k + 2^23) >> 24 is the mean. */
static uint32_t nd_k(uint32_t weight) {
    uint32_t q = 0u, r = 1u;   /* 2^32 / weight */
    for (uint32_t i = 0; i < 32u; i++) { r <<= 1; q <<= 1; if (r >= weight) { r -= weight; q |= 1u; } }
    return q;
}

static uint32_t nd_two(uint32_t w, uint32_t k) {
    return ((w & 0xFFFFu) * k + (1u << 23)) >> 24 | ((w >> 16) * k + (1u << 23)) >> 24 << 16;
}

ND_ROW nd_mean(uint32_t *d, const uint32_t *s, uint32_t n, uint32_t k) {
    for (uint32_t i = 0; i < (n + 3u) >> 2; i++, s += 2) *d++ = nd_two(s[0], k) | nd_two(s[1], k) << 8;
}

/* A row of the mean as 16-bit RGB. JFIF colours (full-range BT.601), each chroma pair serves its 2x2 pixels. */
static uint32_t nd_16(const uint32_t *s, uint32_t x, uint32_t k) {
    const uint32_t v = (uint32_t)((const uint16_t *)s)[(x & ~3u) | (x & 1u) << 1 | (x >> 1 & 1u)] * k;   /* the mean x 2^24 */
    return (v >> 16) + (v >> 24);   /* x 257: 255 becomes 65535 */
}
static uint16_t nd_clip(int32_t v) { return (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : v); }
ND_ROW nd_rgb16(uint16_t *d, const uint32_t *y, const uint32_t *uv, uint32_t n, uint32_t k) {
    for (uint32_t x = 0; x < n; x += 2u) {
        const int32_t cb = (int32_t)nd_16(uv, x, k) - 32896, cr = (int32_t)nd_16(uv, x + 1u, k) - 32896;
        const int32_t r = (22970 * cr) >> 14, g = (-5638 * cb - 11700 * cr) >> 14, b = (29032 * cb) >> 14;
        for (uint32_t i = 0; i < 2u; i++, d += 3) {
            const int32_t l = (int32_t)nd_16(y, x + i, k);
            d[0] = nd_clip(l + r); d[1] = nd_clip(l + g); d[2] = nd_clip(l + b);
        }
    }
}

/* --- Lighten --- */
static uint32_t nd_max4(uint32_t a, uint32_t b) {
    __asm__("usub8 %0, %1, %2\n\tsel %0, %1, %2" : "=&r"(a) : "r"(a), "r"(b) : "cc");
    return a;
}

ND_ROW nd_max(uint32_t *d, const uint32_t *p, uint32_t n) {
    for (const uint32_t *e = p + (n >> 2); p != e; p++, d++) *d = nd_max4(*p, *d);
    if (n & 3u) *d = nd_max4(nd_last(p, n), *d);
}

/* The upper row of a pair with the chroma row of both: the colour comes from the frame whose two pixels are brighter here, so
 * a light keeps its colour. shortcut: the lower row has no say in the colour; add it if thin trails look grey. */
static inline void nd_max_uv1(uint32_t *d, uint32_t *duv, uint32_t a, uint32_t uv) {
    const uint32_t b = *d, sa = nd_uxtab16r(nd_uxtab16(0u, a), a), sb = nd_uxtab16r(nd_uxtab16(0u, b), b);
    uint32_t c;
    __asm__("usub16 %0, %1, %2\n\tsel %0, %3, %4" : "=&r"(c) : "r"(sa), "r"(sb), "r"(uv), "r"(*duv) : "cc");
    *duv = c;
    *d = nd_max4(a, b);
}

ND_ROW nd_max_uv(uint32_t *d, uint32_t *duv, const uint32_t *p, const uint32_t *uv, uint32_t n) {
    for (const uint32_t *e = p + (n >> 2); p != e; d++, duv++) nd_max_uv1(d, duv, *p++, *uv++);
    if (n & 3u) nd_max_uv1(d, duv, nd_last(p, n), nd_last(uv, n));
}

/* --- When to read ---
 * Still live view has one slot, and ColorProcess writes it row by row from each VSYNC (VD) on: row r is there row_us x r after
 * it, and stays until the next frame's write comes to the same row. So a reader close behind the write has a frame time
 * plus the time of a whole write for one pass, and none of it is torn. The app copies a band of rows, looks at the clock and
 * the VSYNC counter again and only then adds the copy: a band the write may have caught up with is never used.
 * A pass that would not end in time does not begin: it waits for the next frame, and the one skipped is counted. If one pass
 * needs longer than there is (or something else took the processor), it goes on with the next frame from the band it has
 * reached (`splits`): every band has the same number of samples, each from one frame, but in that pass the lower ones are a
 * frame younger. */
#define ND_BEHIND 3000u   /* us behind the write: its start after the VD (0.7 ms on the KP by the seam of MJP_0058) and the bus */
#define ND_AHEAD  1000u   /* us before the next write */
#define ND_DRIFT  50u     /* us a frame time may differ: the display's phase lock moves it by 42 */

typedef struct {
    uint32_t per, row256;    /* frame time us; time to write a row, us x 256 */
    uint32_t span, work;     /* time to write all rows; what a pass takes without its waits (us) */
    uint32_t lo, hi;         /* the VD of frame f came in lo..hi (us, wraps) */
    uint32_t t, seen;        /* the counter still had this value then; when it last changed */
    uint32_t f, pf;          /* the frame being written; the frame this pass reads, or waits for */
    uint32_t splits, redo, rst;
    uint16_t v;
    uint8_t known, fresh;    /* lo and hi are valid; the pass has a new frame: the cache holds an older one */
} nd_t;

/* The sensor's timing: line clocks, lines per frame, lines per row of the picture; also when the firmware changes it */
static void nd_rate(nd_t *s, uint32_t hd, uint32_t vd, uint32_t xhs, uint32_t rows, uint32_t (*div)(uint32_t, uint32_t)) {
    s->per = div(hd * vd * 200u, 14423u);              /* 72.115 MHz */
    s->row256 = div(hd * xhs * 51200u, 14423u);
    s->span = rows * s->row256 >> 8;
    s->known = 0u;
}

static void nd_start(nd_t *s, uint32_t v) {
    s->work = s->lo = s->hi = s->t = s->seen = s->splits = s->redo = s->rst = s->f = 0u;
    s->pf = 4u;          /* the first VDs only set the time: one alone may have been counted late */
    s->v = (uint16_t)v;
    s->fresh = 1u;
}

/* The pass is done; the next one takes a frame at least `step` later */
static void nd_next(nd_t *s, uint32_t step, uint32_t work_ms) {
    s->work = work_ms * 1063u + 2000u;   /* 1/16 more: no two passes take the same time */
    s->pf += step;
    s->fresh = 1u;
}

static void nd_vd(nd_t *s) {
    s->lo += s->per - ND_DRIFT; s->hi += s->per + ND_DRIFT;
    s->f++;
}

/* The VSYNC counter was v between the ticks ms0 and ms1.
 * A task of the firmware counts it: now and then some ms late, and it starts again from 0 after a VSYNC it missed. So the
 * clock counts the frames, and the counter only says when a VD was: one that comes early corrects the time, a late one not. */
static void nd_poll(nd_t *s, uint32_t ms0, uint32_t v, uint32_t ms1) {
    const uint32_t now = ms0 * 1000u, n = (v - s->v) & 0xFFFFu, lo = s->t, hi = ms1 * 1000u + 1000u;   /* the step was in lo..hi */
    const int first = !s->t;
    s->v = (uint16_t)v;
    s->t = now;
    if (n || first) s->seen = hi;
    while (s->known && (int32_t)(now - s->hi - s->per) >= 0) nd_vd(s);
    if (n >= 0x8000u) s->rst++;
    if (s->known && (int32_t)(now - s->seen - s->per) > 20000) {   /* no VSYNC any more, or the count started again unseen */
        s->rst++;
        s->known = 0u;
    }
    if (n != 1u || first) return;
    if (!s->known) {
        if (hi - lo > s->per >> 1) return;
        do s->f++; while (s->f > 1u && (int32_t)(lo - (s->lo += s->per)) > (int32_t)(s->per >> 1));
        s->lo = lo; s->hi = hi;
        s->known = 1u;
    } else if ((int32_t)(lo - s->hi) > (int32_t)(s->per >> 1)) {   /* the next VD, before the clock was sure of it */
        nd_vd(s);
        if ((int32_t)(hi - s->lo) <= 0) { s->lo = lo; s->hi = hi; }
    }
    if ((int32_t)(s->hi - lo) > 0 && hi - s->lo < s->per >> 1) {   /* both are right: the VD was in what they share */
        if ((int32_t)(lo - s->lo) > 0) s->lo = lo;
        if ((int32_t)(s->hi - hi) > 0) s->hi = hi;
    }
}

/* The rows from r0 on still hold frame pf at the tick ms1 */
static int nd_intact(const nd_t *s, uint32_t r0, uint32_t ms1) {
    const uint32_t next = s->lo + (s->pf == s->f ? s->per - ND_DRIFT : 0u);   /* the VD of frame pf + 1 */
    return s->known && s->f - s->pf <= 1u && (int32_t)(next + (r0 * s->row256 >> 8) - ND_AHEAD - ms1 * 1000u - 1000u) > 0;
}

/* 1: rows r0..r1 can be read now, from frame pf */
static int nd_ready(nd_t *s, uint32_t r0, uint32_t r1, uint32_t ms) {
    if (!s->known || s->pf > s->f) return 0;
    if (!nd_intact(s, r0, ms)) {
        s->splits += r0 != 0u;
        s->pf = s->f;
        s->fresh = 1u;
    }
    if (s->pf < s->f) return 1;
    const int32_t late = (int32_t)(ms * 1000u - s->hi - (r1 * s->row256 >> 8) - ND_BEHIND);
    if (!r0 && late > 3000 && (int32_t)(s->lo + s->per + s->span - ND_AHEAD - s->work - ms * 1000u) < 0) {
        s->pf = s->f + 1u;
        return 0;
    }
    return late >= 0;
}
#endif
