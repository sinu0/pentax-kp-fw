#ifndef KPHB_ALIGN_H
#define KPHB_ALIGN_H
/* How a hand-held shot moved against another one, also when their exposures or their focus differ. Both become one bit per
 * 2 x 2 cell, brighter or darker than the median (Ward's median threshold bitmaps), and the shift with the fewest different
 * bits wins: from cells 32 times larger down to single ones, up to 127 cells (254 pixels) each way. On the way down the shifts
 * of up to 96 tiles give the turn and the change of scale too (a lens that focuses changes its picture's size).
 * shortcut: whole cells (2 pixels), so up to one pixel of error stays. Interpolate per colour if that is seen.
 * Only <stdint.h>; tests/test_hdr.py builds it for the host. */
#include <stdint.h>

#define AL_LEVELS 6u
typedef struct { uint32_t w[AL_LEVELS], h[AL_LEVELS]; uint16_t *l[AL_LEVELS]; } al_pic_t;
typedef struct { uint32_t *bit, *use, words, w, h; } al_map_t;
typedef struct { int32_t x, y, turn, scale; } al_move_t;   /* in cells x 65536, around the middle; turn, scale: per cell */

/* Bytes for one picture's levels, and for one bitmap pair */
static uint32_t al_pic_room(uint32_t w, uint32_t h) { return (w >> 1) * (h >> 1) * 3u; }
static uint32_t al_map_room(uint32_t w, uint32_t h) { return (((w >> 1) + 31u) >> 5) * (h >> 1) * 8u; }

/* The levels of a raw picture: the four samples of a cell added up, then means of 2 x 2 */
static void al_pic(al_pic_t *p, uint16_t *room, const uint16_t *raw, uint32_t w, uint32_t h, uint32_t black) {
    for (uint32_t k = 0; k < AL_LEVELS; k++) {
        p->w[k] = w >> (k + 1u); p->h[k] = h >> (k + 1u);
        p->l[k] = room;
        room += p->w[k] * p->h[k];
    }
    for (uint32_t y = 0; y < p->h[0]; y++) {
        const uint16_t *a = raw + 2u * y * w, *b = a + w;
        uint16_t *o = p->l[0] + y * p->w[0];
        for (uint32_t x = 0; x < p->w[0]; x++, a += 2, b += 2) {
            uint32_t s = (uint32_t)a[0] + a[1] + b[0] + b[1];
            s = s > 4u * black ? s - 4u * black : 0u;
            o[x] = (uint16_t)(s > 65535u ? 65535u : s);
        }
    }
    for (uint32_t k = 1; k < AL_LEVELS; k++)
        for (uint32_t y = 0; y < p->h[k]; y++) {
            const uint16_t *a = p->l[k - 1u] + 2u * y * p->w[k - 1u], *b = a + p->w[k - 1u];
            uint16_t *o = p->l[k] + y * p->w[k];
            for (uint32_t x = 0; x < p->w[k]; x++, a += 2, b += 2) o[x] = (uint16_t)(((uint32_t)a[0] + a[1] + b[0] + b[1] + 2u) >> 2);
        }
}

/* The brightness that `part` of 256 parts of the picture stay below */
static uint32_t al_rank(const al_pic_t *p, uint32_t part) {
    uint32_t cnt[1024], n = p->w[2] * p->h[2], sum = 0u, i;
    for (i = 0; i < 1024u; i++) cnt[i] = 0u;
    for (i = 0; i < n; i++) cnt[p->l[2][i] >> 6]++;
    for (i = 0; i < 1023u && (sum += cnt[i]) < (n >> 8) * part; i++) {}
    return (i << 6) + 32u;
}

static void al_map(al_map_t *m, const al_pic_t *p, uint32_t k, uint32_t limit, uint32_t *room) {
    const uint32_t near = 16u + (limit >> 5);   /* so close to the limit noise decides */
    m->w = p->w[k]; m->h = p->h[k];
    m->words = (m->w + 31u) >> 5;
    m->bit = room; m->use = room + m->words * m->h;
    for (uint32_t y = 0; y < m->h; y++) {
        const uint16_t *l = p->l[k] + y * m->w;
        for (uint32_t i = 0; i < m->words; i++) {
            const uint32_t n = m->w - (i << 5) < 32u ? m->w - (i << 5) : 32u;
            uint32_t bit = 0u, use = 0u;
            for (uint32_t x = 0; x < n; x++) {   /* no branches: which way they go is a coin toss here */
                const uint32_t d = limit - *l++, off = (d ^ (uint32_t)((int32_t)d >> 31)) - (uint32_t)((int32_t)d >> 31);
                bit = bit >> 1 | (d & 0x80000000u);
                use = use >> 1 | ((near - off) & 0x80000000u);
            }
            m->bit[y * m->words + i] = bit >> (32u - n);
            m->use[y * m->words + i] = use >> (32u - n);
        }
    }
}

static uint32_t al_ones(uint32_t v) {   /* the Cortex-A9 has no popcount outside NEON */
    v -= v >> 1 & 0x55555555u;
    v = (v & 0x33333333u) + (v >> 2 & 0x33333333u);
    return ((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u >> 24;
}

typedef struct { uint32_t i0, i1, y0, y1; } al_part_t;   /* words and rows of the first map */

/* Different bits when b is taken dx, dy further on, of *n that count */
static uint32_t al_differ(const al_map_t *a, const al_map_t *b, const al_part_t *q, int32_t dx, int32_t dy, uint32_t *n) {
    const uint32_t r = (uint32_t)dx & 31u, l = 31u - r, words = b->words;
    uint32_t bad = 0u, all = 0u;
    for (uint32_t y = q->y0; y < q->y1; y++) {
        int32_t yb = (int32_t)y + dy;
        if (yb < 0 || yb >= (int32_t)b->h) continue;
        const uint32_t *ab = a->bit + y * a->words, *au = a->use + y * a->words;
        const uint32_t *bb = b->bit + (uint32_t)yb * b->words, *bu = b->use + (uint32_t)yb * b->words;
        uint32_t at = q->i0 + (uint32_t)(dx >> 5);   /* b's word with the first bit, and the next; 0 outside the map */
        uint32_t b0 = at < words ? bb[at] : 0u, u0 = at < words ? bu[at] : 0u;
        for (uint32_t i = q->i0; i < q->i1; i++) {
            at++;
            const uint32_t b1 = at < words ? bb[at] : 0u, u1 = at < words ? bu[at] : 0u;
            const uint32_t use = au[i] & (u0 >> r | u1 << 1 << l), other = b0 >> r | b1 << 1 << l;
            b0 = b1; u0 = u1;
            if (!use) continue;
            all += al_ones(use);
            bad += al_ones((ab[i] ^ other) & use);
        }
    }
    *n = all;
    return bad;
}

/* The best of the 9 shifts around *x, *y; a step away has to be better by 1 of `gain` */
static void al_step(const al_map_t *a, const al_map_t *b, const al_part_t *q, int32_t *x, int32_t *y, uint32_t gain) {
    static const int8_t way[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    const int32_t x0 = *x, y0 = *y;
    uint32_t n, all, best = al_differ(a, b, q, x0, y0, &all);
    best -= gain ? best / gain : 0u;
    for (uint32_t k = 0; k < 8u; k++) {
        uint32_t bad = al_differ(a, b, q, x0 + way[k][0], y0 + way[k][1], &n);
        if (n < all >> 1 || (uint64_t)bad * all >= (uint64_t)best * n) continue;
        best = bad; all = n;
        *x = x0 + way[k][0]; *y = y0 + way[k][1];
    }
}

static int32_t al_ratio(int64_t n, int64_t d) {   /* 65536 n / d, small ones only */
    const int minus = n < 0;
    if (minus) n = -n;
    while (d >> 31) { n >>= 1; d >>= 1; }
    int32_t q = 0;
    for (uint32_t i = 0; d && i < 17u; i++, n <<= 1) {   /* long division, |n / d| < 1 */
        q <<= 1;
        if (n >= d) { n -= d; q |= 1; }
    }
    return minus ? -q : q;
}

/* The shift of a cell that lies u, v from the middle */
static int32_t al_x(const al_move_t *m, int32_t u, int32_t v) { return m->x + m->scale * u - m->turn * v; }
static int32_t al_y(const al_move_t *m, int32_t u, int32_t v) { return m->y + m->turn * u + m->scale * v; }
static int32_t al_round(int32_t v) { return (v + 32768) >> 16; }

typedef struct { int32_t u, v, dx, dy; uint32_t n; } al_tile_t;   /* where, in cells of the level; its shift in 16 parts of one; how sure */

/* The move that fits the tiles best (the least squares) */
static void al_fit(al_move_t *m, const al_tile_t *q, uint32_t count) {
    int64_t n = 0, u = 0, v = 0, x = 0, y = 0, r2 = 0, along = 0, across = 0;
    for (uint32_t i = 0; i < count; i++) {
        n += q[i].n; u += (int64_t)q[i].n * q[i].u; v += (int64_t)q[i].n * q[i].v;
        x += (int64_t)q[i].n * q[i].dx; y += (int64_t)q[i].n * q[i].dy;
    }
    if (!n) return;
    const int32_t mu = al_ratio(u, n << 12), mv = al_ratio(v, n << 12);   /* the middle of the tiles, 16 parts of a cell */
    const int32_t mx = al_ratio(x, n << 16), my = al_ratio(y, n << 16);
    for (uint32_t i = 0; i < count; i++) {
        const int32_t a = 16 * q[i].u - mu, b = 16 * q[i].v - mv, c = q[i].dx - mx, d = q[i].dy - my;
        r2 += (int64_t)q[i].n * (a * a + b * b);
        along += (int64_t)q[i].n * (a * c + b * d);
        across += (int64_t)q[i].n * (a * d - b * c);
    }
    m->scale = al_ratio(along, r2);
    m->turn = al_ratio(across, r2);
    m->x = mx * 4096 - (int32_t)(((int64_t)m->scale * mu - (int64_t)m->turn * mv) >> 4);
    m->y = my * 4096 - (int32_t)(((int64_t)m->turn * mu + (int64_t)m->scale * mv) >> 4);
}

/* How far, in 16 parts of a cell, the least difference lies from `mid` when its neighbours have `lo` and `hi`: it grows
 * evenly on both sides */
static int32_t al_part(uint32_t lo, uint32_t mid, uint32_t hi) {
    const uint32_t top = lo > hi ? lo : hi;
    const int32_t v = top > mid ? al_ratio(((int64_t)lo - hi) * 8, (int64_t)(top - mid) * 16) >> 12 : 0;
    return v > 8 ? 8 : v < -8 ? -8 : v;
}

/* The tiles of one level: each looks around where the move so far puts it, then the move is fitted to them */
static void al_tiles(al_move_t *m, const al_map_t *a, const al_map_t *b) {
    static al_tile_t t[96];
    const uint32_t wide = (a->words + 11u) / 12u, tall = (a->h + 7u) >> 3;
    uint32_t count = 0u;
    for (uint32_t y = 0; y < a->h; y += tall)
        for (uint32_t x = 0; x < a->words && count < 96u; x += wide) {
            al_part_t q = {x, x + wide < a->words ? x + wide : a->words, y, y + tall < a->h ? y + tall : a->h};
            al_tile_t *o = t + count;
            o->u = (int32_t)((q.i0 + q.i1) << 4) - (int32_t)(a->w >> 1);
            o->v = (int32_t)((q.y0 + q.y1) >> 1) - (int32_t)(a->h >> 1);
            o->dx = al_round(al_x(m, o->u, o->v)); o->dy = al_round(al_y(m, o->u, o->v));
            for (uint32_t k = 0; k < 3u; k++) {
                const int32_t ox = o->dx, oy = o->dy;
                al_step(a, b, &q, &o->dx, &o->dy, 16u);
                if (o->dx == ox && o->dy == oy) break;
            }
            uint32_t bad = al_differ(a, b, &q, o->dx, o->dy, &o->n), here = o->n, side;
            /* sure = clearly better than next to it: not a tile without detail, nor one that shows something else */
            uint32_t by_x = al_differ(a, b, &q, o->dx + 2, o->dy, &side), by_y = al_differ(a, b, &q, o->dx, o->dy + 2, &side);
            uint32_t edge = by_x < by_y ? by_x : by_y;
            if (bad > here >> 2 || edge < bad + (bad >> 2) + 16u) continue;
            o->n = edge - bad < 4095u ? edge - bad : 4095u;
            const int32_t px = al_part(al_differ(a, b, &q, o->dx - 1, o->dy, &side), bad, al_differ(a, b, &q, o->dx + 1, o->dy, &side));
            const int32_t py = al_part(al_differ(a, b, &q, o->dx, o->dy - 1, &side), bad, al_differ(a, b, &q, o->dx, o->dy + 1, &side));
            o->dx = 16 * o->dx + px; o->dy = 16 * o->dy + py;
            count++;
        }
    if (count < 6u) return;
    al_move_t fit = *m;
    al_fit(&fit, t, count);
    uint32_t kept = 0u;
    for (uint32_t i = 0; i < count; i++) {   /* once more without the ones that went another way (something moved) */
        int32_t x = al_x(&fit, t[i].u, t[i].v) - t[i].dx * 4096, y = al_y(&fit, t[i].u, t[i].v) - t[i].dy * 4096;
        if ((x < 0 ? -x : x) < 98304 && (y < 0 ? -y : y) < 98304) t[kept++] = t[i];
    }
    if (kept < 6u) return;
    al_fit(&fit, t, kept);
    const int32_t most = 65536 / 12;   /* 8 %, or 5 degrees: more is a mistake */
    if (fit.scale < most && fit.scale > -most && fit.turn < most && fit.turn > -most) *m = fit;
}

/* Where a cell of `a` is found in `b`. room: two maps' worth (al_map_room x 2). `full` = the sum of a cell at white */
static void al_find(al_move_t *m, const al_pic_t *a, const al_pic_t *b, uint32_t full, uint32_t *room) {
    static const uint8_t part[] = {128, 80, 176, 40, 216};
    uint32_t la = 0u, lb = 0u;
    int first = 1;
    m->x = m->y = m->turn = m->scale = 0;
    for (uint32_t i = 0; i < sizeof(part) && !la; i++) {   /* a limit that neither shot has in the noise or burnt out */
        uint32_t ra = al_rank(a, part[i]), rb = al_rank(b, part[i]), top = full - (full >> 3);
        if (ra >= 96u && rb >= 96u && ra < top && rb < top) { la = ra; lb = rb; }
    }
    if (!la) return;
    for (uint32_t k = AL_LEVELS; k--;) {
        m->x *= 2; m->y *= 2;
        if (a->w[k] < 64u || a->h[k] < 48u) continue;
        al_map_t ma, mb;
        al_map(&ma, a, k, la, room);
        al_map(&mb, b, k, lb, room + 2u * ((a->w[k] + 31u) >> 5) * a->h[k]);
        if (k >= AL_LEVELS - 2u || first) {
            const al_part_t all = {0u, ma.words, 0u, ma.h};
            int32_t x = al_round(m->x), y = al_round(m->y);
            const int32_t x0 = x, y0 = y;
            for (uint32_t n = first ? 3u : 1u; n--;) al_step(&ma, &mb, &all, &x, &y, 0u);
            m->x += (x - x0) * 65536; m->y += (y - y0) * 65536;
            first = 0;
        }
        if (k < AL_LEVELS - 1u) al_tiles(m, &ma, &mb);
    }
}

/* *m (first shot to the one before) and then `s` (from that to the next) become one move */
static void al_then(al_move_t *m, const al_move_t *s) {
    const int64_t x = m->x, y = m->y, c = m->scale, t = m->turn;
    m->x = (int32_t)(x + s->x + ((s->scale * x - s->turn * y) >> 16));
    m->y = (int32_t)(y + s->y + ((s->turn * x + s->scale * y) >> 16));
    m->scale = (int32_t)(c + s->scale + ((s->scale * c - s->turn * t) >> 16));
    m->turn = (int32_t)(t + s->turn + ((s->turn * c + s->scale * t) >> 16));
}

/* Row y of the first picture as the moved one has it; 0xFFFF (counts as burnt out) where that ends */
static void al_row(const al_move_t *m, const uint16_t *raw, uint32_t w, uint32_t h, uint32_t y, uint16_t *out) {
    const int32_t v = (int32_t)(y >> 1) - (int32_t)(h >> 2), half = (int32_t)(w >> 2);
    int32_t dx = al_x(m, -half, v), dy = al_y(m, -half, v);
    for (uint32_t x = 0, n; x + 1u < w; x += 2u * n) {
        const int32_t sx = al_round(dx), sy = al_round(dy);
        /* cells in a row mostly go the same way: 64 at once when the last of them does too */
        n = x + 128u <= w && al_round(dx + 63 * m->scale) == sx && al_round(dy + 63 * m->turn) == sy ? 64u : 1u;
        dx += (int32_t)n * m->scale; dy += (int32_t)n * m->turn;
        const int32_t xb = (int32_t)x + 2 * sx, yb = (int32_t)y + 2 * sy, last = xb + 2 * (int32_t)n;
        if (yb >= 0 && yb < (int32_t)h && xb >= 0 && last <= (int32_t)w) {
            const uint16_t *p = raw + (uint32_t)yb * w + (uint32_t)xb;
            for (uint32_t i = 0; i < 2u * n; i++) out[x + i] = p[i];
        } else {
            for (uint32_t i = 0; i < 2u * n; i++) {
                const int32_t at = xb + (int32_t)i;
                out[x + i] = yb >= 0 && yb < (int32_t)h && at >= 0 && at < (int32_t)w ? raw[(uint32_t)yb * w + (uint32_t)at] : 0xFFFFu;
            }
        }
    }
}
#endif
