#ifndef KPHB_DEVELOP_H
#define KPHB_DEVELOP_H
/* A KP raw picture as half-size sRGB: one pixel per 2 x 2 cell (RGGB), the shot's white balance, the KP's own colour matrix.
 * shortcut: one tone curve for every shot: the camera's image tone, contrast and highlight settings are not read. */
#include <stdint.h>
#include "kphb_dng.h"
#include "kphb_jpeg.h"   /* jpg_div */

typedef struct { uint32_t x0, y0, w, h; int32_t black, gain[3]; uint8_t gamma[4096]; } dev_t;

/* The frame a converter shows (ActiveArea + DefaultCrop of the KP), else everything; gains from AsShotNeutral; the tables */
static void dev_start(dev_t *v, const dng_t *d, const uint8_t *b, uint32_t sz) {
    /* linear 0..4095 -> sRGB through the KP's own tone curve: the first value that gives 0, 1, 2 .. 255. Measured on the grey
     * parts of four shots against their previews (image tone Bright, ISO 400 and 3200 the same); above 160 of 255 it is drawn on */
    static const uint16_t FROM[256] = {
        0, 1, 2, 4, 5, 6, 7, 9, 10, 11, 12, 14, 15, 17, 18, 20, 21, 23, 25, 27, 28, 30, 32, 33, 35, 37, 39, 40, 42,
        44, 46, 47, 49, 51, 53, 55, 56, 58, 60, 62, 63, 65, 67, 69, 70, 72, 74, 76, 78, 79, 81, 83, 85, 87, 89, 91,
        93, 95, 97, 99, 101, 103, 105, 107, 109, 111, 113, 116, 118, 120, 122, 125, 127, 129, 131, 134, 136, 138, 141,
        143, 146, 148, 151, 153, 155, 158, 161, 163, 166, 168, 171, 173, 176, 179, 181, 184, 187, 190, 192, 195, 198,
        201, 203, 206, 209, 211, 214, 217, 220, 222, 225, 228, 231, 234, 236, 239, 242, 245, 248, 251, 254, 257, 260,
        263, 267, 270, 273, 276, 280, 283, 287, 290, 294, 298, 301, 305, 309, 313, 318, 322, 327, 331, 336, 341, 346,
        352, 357, 362, 368, 374, 380, 386, 392, 398, 404, 411, 418, 425, 432, 439, 446, 454, 461, 469, 477, 485, 493,
        501, 510, 518, 527, 535, 544, 554, 563, 573, 582, 593, 603, 613, 624, 635, 646, 657, 668, 680, 691, 703, 715,
        727, 739, 751, 764, 776, 788, 800, 812, 824, 837, 849, 861, 874, 886, 899, 912, 926, 939, 953, 967, 982, 997,
        1013, 1029, 1047, 1065, 1084, 1105, 1126, 1148, 1170, 1194, 1219, 1245, 1271, 1299, 1329, 1359, 1390, 1423,
        1457, 1493, 1529, 1568, 1608, 1650, 1694, 1740, 1789, 1842, 1898, 1957, 2020, 2087, 2159, 2236, 2320, 2413,
        2511, 2615, 2728, 2854, 2999, 3179, 3402, 3668, 3955
    };
    const int kp = d->w == 6112u && d->h == 4060u;
    uint32_t o = dng_le(b + 4, 4), n = dng_le(b + o, 2);   /* dng_open checked that the first directory is in the file */
    v->x0 = kp ? 60u : 0u; v->y0 = kp ? 44u : 0u;
    v->w = kp ? 3008u : d->w >> 1; v->h = kp ? 2000u : d->h >> 1;
    v->gain[0] = v->gain[1] = v->gain[2] = 1024;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = b + o + 2u + 12u * i;
        uint32_t at = dng_le(e + 8, 4);
        if (dng_le(e, 2) != 50728u || dng_le(e + 4, 4) != 3u || at > sz || sz - at < 24u) continue;
        for (uint32_t c = 0; c < 3u; c++) {
            uint32_t num = dng_le(b + at + 8u * c, 4), den = dng_le(b + at + 8u * c + 4u, 4);
            while (num > 0xFFFFu || den > 0x3FFFFFu) { num >>= 1; den >>= 1; }
            uint32_t g = num ? jpg_div(den << 10, num) : 0u;
            if (g >= 256u && g <= 8192u) v->gain[c] = (int32_t)g;
        }
    }
    /* black..white to 0..4095 */
    v->black = (int32_t)d->black;
    const int32_t unit = (int32_t)jpg_div(4095u << 10, d->white - d->black);   /* the KP: 260, at high ISO 273 */
    for (uint32_t c = 0; c < 3u; c++) v->gain[c] = v->gain[c] * unit >> 10;
    for (uint32_t s = 0, i = 0; i < 4096u; i++) {
        while (s < 255u && i >= FROM[s + 1u]) s++;
        v->gamma[i] = (uint8_t)s;
    }
}

/* One row of v->w RGB pixels from raw rows y0 + 2n and the next */
static void dev_row(const dev_t *v, const uint16_t *a, const uint16_t *c, uint8_t *out) {
    /* camera colours after white balance -> linear sRGB, x 1024: the KP's own ColorMatrix2 (D65), rows add up to 1024 */
    static const int16_t M[3][3] = {{1472, -596, 148}, {-176, 1468, -268}, {64, -512, 1472}};
    const int32_t k0 = v->black, gr = v->gain[0], gg = v->gain[1], gb = v->gain[2];
    a += v->x0;
    c += v->x0;
    const uint8_t *const gamma = v->gamma, *const stop = out + 3u * v->w;
#define DEV_CUT(p) ((p) < 0 ? 0 : (p) > 4095 ? 4095 : (p))   /* burnt out = white */
#define DEV_OUT(k) gamma[DEV_CUT((M[k][0] * r + M[k][1] * g + M[k][2] * b) >> 10)]
    for (; out < stop; a += 2, c += 2, out += 3) {
        int32_t r = ((a[0] - k0) * gr) >> 10, g = ((a[1] + c[0] - 2 * k0) * gg) >> 11, b = ((c[1] - k0) * gb) >> 10;
        r = DEV_CUT(r); g = DEV_CUT(g); b = DEV_CUT(b);
        out[0] = DEV_OUT(0);
        out[1] = DEV_OUT(1);
        out[2] = DEV_OUT(2);
    }
#undef DEV_OUT
#undef DEV_CUT
}
#endif
