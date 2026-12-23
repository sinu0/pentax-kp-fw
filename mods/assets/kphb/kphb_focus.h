#ifndef KPHB_FOCUS_H
#define KPHB_FOCUS_H
/* Focus stacking: every block of 16 x 16 pixels comes from the shot with the most fine detail there, with soft borders.
 * shortcut: one size of block and no halo control: around an edge in front of a far background the wide blur of the other
 * shots can show. A pyramid blend would hide it; the frames stay on the card for a program on the computer.
 * Only <stdint.h>; tests/test_hdr.py builds it for the host. */
#include "kphb_align.h"

typedef struct { uint32_t w, h; uint32_t *best, *now; uint8_t *take, *from; } fs_t;   /* in blocks of 8 x 8 cells; from: the shot it shows */
#define FS_CLEAR 16384u   /* less detail than this is noise */

static uint32_t fs_room(uint32_t w, uint32_t h) { return (w >> 4) * (h >> 4) * 10u; }

static void fs_start(fs_t *f, uint32_t *room, uint32_t w, uint32_t h) {
    const uint32_t n = (w >> 4) * (h >> 4);
    f->w = w >> 4; f->h = h >> 4;
    f->best = room; f->now = room + n; f->take = (uint8_t *)(room + 2u * n); f->from = f->take + n;
    for (uint32_t i = 0; i < n; i++) f->best[i] = 0u;
}

/* Fine detail of the shot at each block of the first one: how much every cell differs from the ones around it */
static void fs_detail(fs_t *f, const al_pic_t *p, const al_move_t *m) {
    const int32_t w = (int32_t)p->w[0], h = (int32_t)p->h[0];
    uint32_t *raw = f->now;
    for (uint32_t by = 0; by < f->h; by++)
        for (uint32_t bx = 0; bx < f->w; bx++) {
            int32_t x0 = (int32_t)(bx << 3), y0 = (int32_t)(by << 3), u = x0 + 4 - (w >> 1), v = y0 + 4 - (h >> 1);
            uint32_t sum = 0u, all = 0u;
            x0 += al_round(al_x(m, u, v)); y0 += al_round(al_y(m, u, v));
            if (x0 >= 1 && y0 >= 1 && x0 + 9 <= w && y0 + 9 <= h) {
                for (int32_t y = 0; y < 8; y++) {
                    const uint16_t *c = p->l[0] + (y0 + y) * w + x0;
                    for (int32_t x = 0; x < 8; x++, c++) {
                        int32_t d = 4 * c[0] - c[-1] - c[1] - c[-w] - c[w];
                        sum += (uint32_t)(d < 0 ? -d : d);
                        all += c[0];
                    }
                }
                /* shot noise grows with the light: without this a bright blur would beat dark detail */
                const uint32_t noise = (all >> 6) + 64u * 64u;
                sum = sum > noise ? sum - noise : 0u;
            }
            raw[by * f->w + bx] = sum;
        }
}

static uint32_t fs_mean(const fs_t *f, const uint32_t *v, uint32_t x, uint32_t y) {   /* 1 2 1 each way, x 16 */
    uint32_t s = 0u;
    for (int32_t j = -1; j <= 1; j++)
        for (int32_t i = -1; i <= 1; i++) {
            int32_t a = (int32_t)x + i, b = (int32_t)y + j;
            a = a < 0 ? 0 : a >= (int32_t)f->w ? (int32_t)f->w - 1 : a;
            b = b < 0 ? 0 : b >= (int32_t)f->h ? (int32_t)f->h - 1 : b;
            s += (v[(uint32_t)b * f->w + (uint32_t)a] >> 2) * (uint32_t)((2 - (i < 0 ? -i : i)) * (2 - (j < 0 ? -j : j)));
        }
    return s;
}

/* Which blocks the shot measured last gives: take = 255. It has to be clearly better, or the first shot stays */
static uint32_t fs_choose(fs_t *f, uint32_t shot) {
    uint32_t n = 0u;
    for (uint32_t y = 0, i = 0; y < f->h; y++)
        for (uint32_t x = 0; x < f->w; x++, i++) {
            uint32_t v = fs_mean(f, f->now, x, y);
            f->take[i] = shot && v > f->best[i] + (f->best[i] >> 3) + FS_CLEAR ? 255u : 0u;
            if (!shot || f->take[i]) { f->best[i] = v; f->from[i] = (uint8_t)(shot < 255u ? shot : 255u); }
            n += f->take[i] != 0u;
        }
    return n;
}

/* Row y of the new shot (as al_row gives it) into the picture; between the middles of blocks the choice runs over softly */
static void fs_row(const fs_t *f, uint32_t w, uint32_t y, const uint16_t *in, uint16_t *out) {
    const int32_t v = (int32_t)y - 8;
    const uint32_t y0 = v < 0 ? 0u : (uint32_t)v >> 4, fy = v < 0 ? 0u : (uint32_t)v & 14u;   /* both rows of a cell alike */
    const uint8_t *a = f->take + (y0 < f->h ? y0 : f->h - 1u) * f->w, *b = y0 + 1u < f->h ? a + f->w : a;
    for (uint32_t bx = 0; bx <= f->w; bx++) {   /* from the middle of block bx-1 to that of block bx */
        const uint32_t l = bx ? bx - 1u : 0u, r = bx < f->w ? bx : f->w - 1u;
        const uint32_t p = a[l] * (16u - fy) + b[l] * fy, q = a[r] * (16u - fy) + b[r] * fy;
        if (!(p | q)) continue;
        uint32_t x = bx ? 16u * bx - 8u : 0u, e = bx < f->w ? 16u * bx + 8u : w;
        if (p == 4080u && q == 4080u) {   /* all of it from this shot */
            for (; x < e; x++) if (in[x] != 0xFFFFu) out[x] = in[x];
            continue;
        }
        for (uint32_t t = bx ? 0u : 8u; x < e; x++, t++) {
            const uint32_t s = t > 15u ? 14u : t & 14u, k = (p * (16u - s) + q * s + 128u) >> 8;   /* 0..255 */
            if (in[x] == 0xFFFFu) continue;
            out[x] = (uint16_t)((out[x] * (255u - k) + in[x] * k + 127u) * 257u >> 16);
        }
    }
}
#endif
