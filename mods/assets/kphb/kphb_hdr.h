#ifndef KPHB_HDR_H
#define KPHB_HDR_H
/* A bracket (shots of one scene with different exposures) into one raw picture of 16 bits, row by row. Every pixel is the sum
 * of what the shots saw there divided by the sum of their exposures, clipped shots left out: the short ones give the
 * highlights, the long ones clean shadows. The scale is that of the shortest shot, so nothing burns out that it still held.
 * How the exposures relate is measured in the pictures, not read: shutter, ISO and aperture may all differ.
 * A shot that disagrees with the ones before it at a pixel (something moved) is left out there: the first shot leads.
 * Only <stdint.h>; tests/test_hdr.py builds it for the host. */
#include "kphb_dng.h"
#include "kphb_jpeg.h"   /* jpg_div */

#define HDR_MAX 8u               /* the bits of a set */
#define HDR_BLACK 512u
#define HDR_WHITE 65016u         /* 512 + 4 x 16126, the KP's range with two more bits */
#define HDR_ONE 1024u            /* the first shot's exposure */

typedef struct {
    uint32_t t[HDR_MAX];             /* exposures; 0 = the shot is not in */
    uint32_t inv[1u << HDR_MAX];     /* per set of shots: 2^20 x HDR_ONE / the sum of their exposures */
    uint32_t out[1u << HDR_MAX];     /* the same for the output scale, 2^19 */
    uint32_t shortest;
    uint64_t a, b;                   /* measuring: the sums of the new shot and of the picture so far */
    uint32_t n;
} hdr_t;

static void hdr_sets(hdr_t *h) {
    h->shortest = HDR_ONE;
    for (uint32_t i = 0; i < HDR_MAX; i++) if (h->t[i] && h->t[i] < h->shortest) h->shortest = h->t[i];
    for (uint32_t m = 0; m < 1u << HDR_MAX; m++) {
        uint32_t sum = 0u;
        for (uint32_t i = 0; i < HDR_MAX; i++) if (m >> i & 1u) sum += h->t[i];
        h->inv[m] = sum ? jpg_div(1u << 30, sum) : 0u;
        h->out[m] = sum ? jpg_div(h->shortest << 21, sum) : 0u;
    }
}

static void hdr_start(hdr_t *h) {
    for (uint32_t i = 0; i < HDR_MAX; i++) h->t[i] = 0u;
    h->t[0] = HDR_ONE;
    h->a = h->b = 0u;
    h->n = 0u;
    hdr_sets(h);
}

/* Above this a sample may be clipped */
static uint32_t hdr_top(const dng_t *d) { return d->white - ((d->white - d->black) >> 6); }

static void hdr_first(const dng_t *d, const uint16_t *in, int32_t *sum, uint8_t *set) {
    const uint32_t top = hdr_top(d), w = d->w;
    const int32_t black = (int32_t)d->black;
    for (uint32_t x = 0; x < w; x++) {
        const uint32_t raw = in[x];
        set[x] = raw < top;
        sum[x] = raw < top ? (int32_t)raw - black : 0;
    }
}

/* Some rows of a new shot against the picture so far */
static void hdr_measure(hdr_t *h, const dng_t *d, const uint16_t *in, const int32_t *sum, const uint8_t *set) {
    const uint32_t top = hdr_top(d);
    for (uint32_t x = 0; x < d->w; x++) {
        if (!set[x] || in[x] >= top) continue;
        int32_t v = in[x] - (int32_t)d->black, old = (int32_t)((int64_t)sum[x] * h->inv[set[x]] >> 20);
        if (v < 256 || old < 256) continue;   /* noise and a wrong black level weigh too much down there */
        h->a += (uint32_t)v; h->b += (uint32_t)old; h->n++;
    }
}

/* The new shot's exposure from what was measured; 0 = too few tones that both hold, or more than 5 EV apart */
static uint32_t hdr_exposure(hdr_t *h, uint32_t i) {
    uint64_t a = h->a, b = h->b;
    uint32_t n = h->n, t;
    h->a = h->b = 0u;
    h->n = 0u;
    if (n < 64u) return 0u;
    while ((a | b) >> 22) { a >>= 1; b >>= 1; }
    t = b ? jpg_div((uint32_t)a << 10, (uint32_t)b) : 0u;
    if (t < HDR_ONE >> 5 || t > HDR_ONE << 5) return 0u;
    h->t[i] = t;
    hdr_sets(h);
    return t;
}

/* A row of shot i, whose exposure is known, into the picture */
static void hdr_add(const hdr_t *h, uint32_t i, const dng_t *d, const uint16_t *in, int32_t *sum, uint8_t *set) {
    const uint32_t top = hdr_top(d), scale = jpg_div(HDR_ONE << 10, h->t[i]), w = d->w, bit = 1u << i;
    const int32_t noise = (int32_t)(48u * (scale > 1024u ? scale : 1024u) >> 10), black = (int32_t)d->black;
    /* what is read again and again is kept here: a write through `set` could change anything, as far as the compiler knows */
    for (uint32_t x = 0; x < w; x++) {
        const uint32_t raw = in[x], had = set[x];
        if (raw >= top) continue;
        const int32_t v = (int32_t)raw - black, was = sum[x];
        if (had) {
            int32_t old = (int32_t)((int64_t)was * h->inv[had] >> 20), diff = (v * (int32_t)scale >> 10) - old;
            if ((diff < 0 ? -diff : diff) > (old > 0 ? old >> 2 : 0) + noise) continue;
        }
        sum[x] = was + v;
        set[x] = (uint8_t)(had | bit);
    }
}

/* A finished row, HDR_BLACK..HDR_WHITE */
static void hdr_row(const hdr_t *h, uint32_t w, const int32_t *sum, const uint8_t *set, uint16_t *out) {
    for (uint32_t x = 0; x < w; x++) {
        int32_t v = (int32_t)HDR_BLACK + (int32_t)(((int64_t)sum[x] * h->out[set[x]] + (1 << 18)) >> 19);
        out[x] = !set[x] || v > (int32_t)HDR_WHITE ? HDR_WHITE : v < 0 ? 0u : (uint16_t)v;
    }
}

/* 65536 x log2(first / shortest): what a converter has to add to show the picture as bright as the first shot */
static uint32_t hdr_ev(const hdr_t *h) {
    uint32_t q = jpg_div(HDR_ONE << 20, h->shortest), ev = 0u;
    for (; q >= 2u << 20; q >>= 1) ev += 65536u;
    for (uint32_t bit = 32768u; bit; bit >>= 1) {
        q = (uint32_t)((uint64_t)q * q >> 20);
        if (q >= 2u << 20) { q >>= 1; ev += bit; }
    }
    return ev;
}

/* The header for a strip of 16 bits; 0 = a tag is missing. Call it after view_start, which reads the old levels */
static int hdr_tags(dng_t *d, uint8_t *b, uint32_t sz, const hdr_t *h) {
    uint8_t *bits = dng_find(b, d->raw_ifd, 258u), *black = dng_find(b, d->raw_ifd, 50714u), *white = dng_find(b, d->raw_ifd, 50717u);
    uint8_t *base = dng_find(b, dng_le(b + 4, 4), 50730u);
    if (!bits || dng_le(bits + 4, 4) != 1u || !black || dng_le(black + 2, 2) != 4u || !white || dng_le(white + 2, 2) != 4u) return 0;
    uint32_t n = dng_le(black + 4, 4), at = dng_le(black + 8, 4);
    if (n != 1u && (n != 4u || at > sz - 16u)) return 0;
    for (uint32_t i = 0; i < n; i++) dng_put32(n == 1u ? black + 8 : b + at + 4u * i, HDR_BLACK);
    dng_put32(white + 8, HDR_WHITE);
    bits[8] = 16u;
    if (base && dng_le(base + 2, 2) == 10u && (at = dng_le(base + 8, 4)) <= sz - 8u) {
        int32_t num = (int32_t)dng_le(b + at, 4), den = (int32_t)dng_le(b + at + 4u, 4);
        dng_put32(b + at, (uint32_t)(num + (int32_t)((int64_t)den * hdr_ev(h) >> 16)));
    }
    d->bits = 16u; d->black = HDR_BLACK; d->white = HDR_WHITE;
    return 1;
}

/* The preview shows the first shot's brightness, with the highlights pressed together above half of the range.
 * All four pixels of a cell by the same factor: the hue stays. */
typedef struct { uint32_t gain, half, range, black, shift; uint16_t f[257]; } hdr_look_t;

static void hdr_look_start(hdr_look_t *l, const hdr_t *h, const dng_t *first) {
    l->black = first->black;
    l->range = first->white - first->black;
    l->half = l->range >> 1;
    l->gain = jpg_div(1u << 20, h->shortest);
    const uint32_t most = (uint32_t)((uint64_t)(HDR_WHITE - HDR_BLACK) * l->gain >> 12);
    for (l->shift = 0u; most > l->half && (most - l->half) >> l->shift > 255u; l->shift++) {}
    for (uint32_t i = 0; i <= 256u; i++) {
        uint32_t m = l->half + (i << l->shift);
        l->f[i] = (uint16_t)jpg_div((l->range - jpg_div(l->half * l->half, m)) << 12, m);
    }
}

/* Two finished rows (one of cells) to the first shot's levels, in place */
static void hdr_look(const hdr_look_t *l, uint32_t w, uint16_t *a, uint16_t *c) {
    for (uint32_t x = 0; x + 1u < w; x += 2u) {
        uint16_t *p[4] = {a + x, a + x + 1u, c + x, c + x + 1u};
        uint32_t v[4], m = 0u, f = 4096u;
        for (uint32_t k = 0; k < 4u; k++) {
            v[k] = *p[k] > HDR_BLACK ? (uint32_t)((uint64_t)(*p[k] - HDR_BLACK) * l->gain >> 12) : 0u;
            if (v[k] > m) m = v[k];
        }
        if (m > l->half) f = l->f[(m - l->half) >> l->shift];
        for (uint32_t k = 0; k < 4u; k++) *p[k] = (uint16_t)(l->black + ((uint64_t)v[k] * f >> 12));
    }
}
#endif
