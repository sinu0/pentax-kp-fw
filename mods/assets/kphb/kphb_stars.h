#ifndef KPHB_STARS_H
#define KPHB_STARS_H
/* How the sky moved between two shots from a fixed tripod, and the sum of shots with the sky held still.
 * Stars: the brightest few points of every tile, so a lit ground or the Milky Way cannot take them all. Which star is which:
 * the shift that most pairs agree on, then the nearest star to where the move so far puts it, in smaller and smaller circles.
 * The move is a polynomial of second degree for x and for y, not al_fit's shift, turn and scale: a wide lens stretches the
 * corners, and with 16 mm and 200 s those would be up to 39 pixels off, this at most 1 (docs/apps.md).
 * shortcut: whole cells (2 pixels), as al_row. It makes a sharp star about a tenth wider; cubic interpolation per colour if that is seen.
 * Only <stdint.h>; tests/test_stars.py builds it for the host. */
#include "kphb_align.h"

#define ST_ACROSS 12u
#define ST_DOWN 8u
#define ST_EACH 3u                                /* stars per tile */
#define ST_MAX (ST_ACROSS * ST_DOWN * ST_EACH)
#define ST_TERMS 6u
#define ST_FEW 10u                                /* fewer stars than this that fit prove nothing */
#define ST_SHOTS 255u                             /* the count in the top byte of a sum */

typedef struct { int32_t x, y; uint32_t light; } st_t;            /* from the middle, in 16 parts of a pixel */
typedef struct { int32_t x[ST_TERMS], y[ST_TERMS]; } st_move_t;   /* 1, u, v, uu, uv, vv; pixels x 65536; u, v = pixels / 4096 */

static int64_t st_div(int64_t n, int64_t d, uint32_t shift) {   /* n * 2^shift / d, d > 0; the processor cannot divide */
    const int minus = n < 0;
    uint64_t v = (uint64_t)(minus ? -n : n), q = 0u, r = 0u;
    for (uint32_t i = 0; i < 64u + shift; i++, v <<= 1) {
        r = r << 1 | v >> 63;
        q <<= 1;
        if (r >= (uint64_t)d) { r -= (uint64_t)d; q |= 1u; }
    }
    return minus ? -(int64_t)q : (int64_t)q;
}

/* The middle of the light around cell x, y, without what is fainter than a quarter of its peak: noise */
static void st_middle(st_t *s, const al_pic_t *p, uint32_t x, uint32_t y, uint32_t floor) {
    const int32_t w = (int32_t)p->w[0];
    int32_t n = 0, sx = 0, sy = 0;
    for (int32_t j = -3; j <= 3; j++)
        for (int32_t i = -3; i <= 3; i++) {
            const int32_t v = (int32_t)p->l[0][((int32_t)y + j) * w + (int32_t)x + i] - (int32_t)floor;
            if (v > 0) { n += v; sx += v * i; sy += v * j; }
        }
    s->x = 32 * ((int32_t)x - (w >> 1)) + (int32_t)st_div(sx, n, 5u);
    s->y = 32 * ((int32_t)y - (int32_t)(p->h[0] >> 1)) + (int32_t)st_div(sy, n, 5u);
}

/* The stars of a shot, ST_MAX at most; how many */
static uint32_t st_find(st_t *out, const al_pic_t *p) {
    if (p->w[0] < 32u || p->h[0] < 32u) return 0u;
    const uint32_t w = p->w[0], wide = (w - 16u) / ST_ACROSS, tall = (p->h[0] - 16u) / ST_DOWN;
    const int32_t down = 4 * (int32_t)w;
    uint32_t count = 0u;
    for (uint32_t t = 0; t < ST_ACROSS * ST_DOWN; t++) {
        const uint32_t x0 = 8u + (t % ST_ACROSS) * wide, y0 = 8u + (t / ST_ACROSS) * tall;
        uint32_t sum = 0u, n = 0u, top[ST_EACH] = {0}, at[ST_EACH] = {0};
        for (uint32_t y = y0; y < y0 + tall; y += 8u)
            for (uint32_t x = x0; x < x0 + wide; x += 8u, n++) {
                const uint16_t *c = p->l[0] + y * w + x;
                const int32_t d = 2 * c[0] - c[-4] - c[4];
                sum += (uint32_t)(d < 0 ? -d : d);
            }
        if (!n) return 0u;
        /* the mean of d is twice the noise of a cell: six times the noise; trees and houses raise it by themselves */
        const uint32_t clear = 24u + (uint32_t)st_div(3 * (int64_t)sum, n, 0u);
        for (uint32_t y = y0; y < y0 + tall; y++) {
            const uint16_t *c = p->l[0] + y * w + x0;
            for (uint32_t x = x0; x < x0 + wide; x++, c++) {
                const uint32_t v = c[0];
                if (v <= c[-4] + clear || v <= c[4] + clear || v <= c[-down] + clear || v <= c[down] + clear) continue;
                const uint16_t *a = c - w, *b = c + w;
                if (v < a[-1] || v < a[0] || v < a[1] || v < c[-1] || v <= c[1] || v <= b[-1] || v <= b[0] || v <= b[1]) continue;
                uint32_t back = c[-4] + c[4] + c[-down] + c[down];
                back = (back + 2u) >> 2;
                /* a hot pixel leaves the cells around it dark */
                const int32_t near = a[-1] + a[0] + a[1] + c[-1] + c[1] + b[-1] + b[0] + b[1] - 8 * (int32_t)back;
                if (4 * near < (int32_t)(v - back)) continue;
                uint32_t light = v - back, where = y * w + x;
                for (uint32_t k = 0; k < ST_EACH; k++)
                    if (light > top[k]) {
                        const uint32_t l = top[k], o = at[k];
                        top[k] = light; at[k] = where;
                        light = l; where = o;
                    }
            }
        }
        for (uint32_t k = 0; k < ST_EACH && top[k]; k++, count++) {
            uint32_t y = y0, x;
            while ((y + 1u) * w <= at[k]) y++;
            x = at[k] - y * w;
            out[count].light = top[k];
            st_middle(out + count, p, x, y, p->l[0][at[k]] - top[k] + (top[k] >> 2));
        }
    }
    return count;
}

/* Where the point u, v (16 parts of a pixel, that is pixels / 4096 x 65536) goes, in pixels x 65536 */
static int32_t st_at(const int32_t *c, int32_t u, int32_t v) {
    const int64_t a = u, b = v;
    return c[0] + (int32_t)((c[1] * a + c[2] * b + c[3] * (a * a >> 16) + c[4] * (a * b >> 16) + c[5] * (b * b >> 16)) >> 16);
}

typedef struct { int32_t u, v, d[2]; } st_pair_t;   /* where, and what is left of the shift, in 16 parts of a pixel */

/* The first `terms` of the polynomials, fitted to what is left (least squares), on top of the move so far */
static void st_fit(st_move_t *m, const st_pair_t *q, uint32_t n, uint32_t terms) {
    static int32_t base[ST_TERMS][ST_MAX];   /* the terms at the stars, each made independent of the ones before it */
    int64_t norm[ST_TERMS], part[ST_TERMS][ST_TERMS];
    for (uint32_t k = 0; k < terms; k++) {
        int32_t *b = base[k];
        for (uint32_t i = 0; i < n; i++) {
            const int64_t u = q[i].u, v = q[i].v;
            b[i] = k == 0u ? 65536 : k == 1u ? (int32_t)u : k == 2u ? (int32_t)v : (int32_t)((k == 3u ? u * u : k == 4u ? u * v : v * v) >> 16);
        }
        for (uint32_t j = 0; j < k; j++) {
            int64_t s = 0;
            for (uint32_t i = 0; i < n; i++) s += (int64_t)base[j][i] * b[i];
            part[j][k] = norm[j] ? st_div(s, norm[j], 16u) : 0;
            for (uint32_t i = 0; i < n; i++) b[i] -= (int32_t)(part[j][k] * base[j][i] >> 16);
        }
        norm[k] = 0;
        for (uint32_t i = 0; i < n; i++) norm[k] += (int64_t)b[i] * b[i];
        if (norm[k] < (int64_t)n * 655 * 655) norm[k] = 0;   /* 1 %: the stars lie too close together to tell this term */
    }
    for (uint32_t axis = 0; axis < 2u; axis++) {
        int32_t left[ST_MAX], *to = axis ? m->y : m->x;
        int64_t c[ST_TERMS];
        for (uint32_t i = 0; i < n; i++) left[i] = q[i].d[axis];
        for (uint32_t k = 0; k < terms; k++) {
            int64_t s = 0;
            for (uint32_t i = 0; i < n; i++) s += (int64_t)base[k][i] * left[i];
            c[k] = norm[k] ? st_div(s, norm[k], 28u) : 0;
            for (uint32_t i = 0; i < n; i++) left[i] -= (int32_t)(c[k] * base[k][i] >> 28);
        }
        for (uint32_t k = terms; k--;) {
            for (uint32_t j = k + 1u; j < terms; j++) c[k] -= part[k][j] * c[j] >> 16;
            if (!norm[k]) c[k] = 0;
            to[k] += (int32_t)c[k];
        }
    }
}

static uint32_t st_far(int32_t a, int32_t b) { return (uint32_t)(a < b ? b - a : a - b); }

/* The shift most pairs of stars agree on, up to 512 pixels from the move so far, goes on top of that. still[] stars do not count */
static void st_vote(st_move_t *m, const st_t *a, uint32_t na, const st_t *b, uint32_t nb, const uint8_t *still) {
    static uint16_t votes[64u * 64u];        /* squares of 16 pixels */
    uint32_t best = 0u, bx = 0u, by = 0u;
    for (uint32_t i = 0; i < 64u * 64u; i++) votes[i] = 0u;
    for (uint32_t i = 0; i < na; i++) {
        const int32_t x = a[i].x + (st_at(m->x, a[i].x, a[i].y) >> 12) - 8192, y = a[i].y + (st_at(m->y, a[i].x, a[i].y) >> 12) - 8192;
        for (uint32_t j = 0; j < nb; j++) {
            const uint32_t dx = (uint32_t)(b[j].x - x) >> 8, dy = (uint32_t)(b[j].y - y) >> 8;
            if (dx < 64u && dy < 64u && !still[j]) votes[64u * dy + dx]++;
        }
    }
    for (uint32_t y = 0; y < 63u; y++)
        for (uint32_t x = 0; x < 63u; x++) {
            const uint16_t *o = votes + 64u * y + x;
            const uint32_t n = (uint32_t)o[0] + o[1] + o[64] + o[65];
            if (n > best) { best = n; bx = x; by = y; }
        }
    m->x[0] += (int32_t)(16u * bx + 16u) * 65536 - 512 * 65536;
    m->y[0] += (int32_t)(16u * by + 16u) * 65536 - 512 * 65536;
}

/* The move that takes the stars of a to those of b, from the guess in *m. How many stars fit it within 2 pixels; 0 = none found */
static uint32_t st_find_move(st_move_t *m, const st_t *a, uint32_t na, const st_t *b, uint32_t nb) {
    static const uint8_t circle[] = {40, 12, 4, 2, 2, 2};
    static st_pair_t q[ST_MAX];
    static uint8_t still[ST_MAX];
    const st_move_t guess = {{m->x[0], m->x[1], m->x[2], m->x[3], m->x[4], m->x[5]}, {m->y[0], m->y[1], m->y[2], m->y[3], m->y[4], m->y[5]}};
    if (na < ST_FEW) return 0u;
    for (uint32_t j = 0; j < nb; j++) {      /* what did not move is a lamp or a hot pixel, at least in the first try */
        still[j] = 0u;
        for (uint32_t i = 0; i < na; i++) if (st_far(a[i].x, b[j].x) < 24u && st_far(a[i].y, b[j].y) < 24u) still[j] = 1u;
    }
    for (uint32_t t = 0; t < 2u; t++) {
        uint32_t n = 0u;
        for (uint32_t k = 0; k < ST_TERMS; k++) { m->x[k] = guess.x[k]; m->y[k] = guess.y[k]; }
        for (uint32_t j = 0; t && j < nb; j++) still[j] = 0u;
        st_vote(m, a, na, b, nb, still);
        for (uint32_t s = 0; s < sizeof(circle); s++) {
            n = 0u;
            for (uint32_t i = 0; i < na; i++) {
                const int32_t x = a[i].x + (st_at(m->x, a[i].x, a[i].y) >> 12), y = a[i].y + (st_at(m->y, a[i].x, a[i].y) >> 12);
                uint32_t near = 16u * circle[s];
                for (uint32_t j = 0; j < nb; j++) {
                    const uint32_t dx = st_far(b[j].x, x), dy = st_far(b[j].y, y), far = dx > dy ? dx : dy;
                    if (far >= near || still[j]) continue;
                    near = far;
                    q[n].d[0] = b[j].x - x; q[n].d[1] = b[j].y - y;
                }
                if (near == 16u * circle[s]) continue;
                q[n].u = a[i].x; q[n].v = a[i].y;
                n++;
            }
            if (n < ST_FEW) break;
            /* the last round only counts */
            if (s + 1u < sizeof(circle)) st_fit(m, q, n, s && n >= 2u * ST_FEW ? ST_TERMS : 3u);
        }
        if (n >= (t ? na >> 1 : ST_FEW)) return n;   /* lamps under a cloudy sky did not move either: only the whole picture counts */
    }
    return 0u;
}

/* Shot number `to`, when shot number `from` had the move *m: the earth turns evenly */
static void st_guess(st_move_t *m, uint32_t from, uint32_t to) {
    for (uint32_t k = 0; from && k < ST_TERMS; k++) {
        m->x[k] = (int32_t)st_div((int64_t)m->x[k] * to, from, 0u);
        m->y[k] = (int32_t)st_div((int64_t)m->y[k] * to, from, 0u);
    }
}

/* A moved shot on top of row y: every sum has its number of shots in the top byte */
static void st_add(const st_move_t *m, const uint16_t *raw, uint32_t w, uint32_t h, uint32_t y, uint32_t *sum) {
    const int32_t v = 16 * ((int32_t)(y | 1u) - (int32_t)(h >> 1));
    for (uint32_t x = 0; x < w; x += 16u, sum += 16) {   /* 16 pixels go the same way: at most 0.2 pixels of error */
        const int32_t u = 16 * ((int32_t)x + 8 - (int32_t)(w >> 1)), n = w - x < 16u ? (int32_t)(w - x) : 16;
        const int32_t xb = (int32_t)x + 2 * ((st_at(m->x, u, v) + 65536) >> 17), yb = (int32_t)y + 2 * ((st_at(m->y, u, v) + 65536) >> 17);
        if (yb < 0 || yb >= (int32_t)h) continue;
        const uint16_t *p = raw + (uint32_t)yb * w;
        if (xb >= 0 && xb + n <= (int32_t)w) {
            p += xb;
            for (int32_t i = 0; i < n; i++) sum[i] += p[i] + (1u << 24);
        } else {
            for (int32_t i = 0; i < n; i++) if (xb + i >= 0 && xb + i < (int32_t)w) sum[i] += p[xb + i] + (1u << 24);
        }
    }
}
#endif
