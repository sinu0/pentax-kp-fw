#ifndef KPHB_DEVELOP_H
#define KPHB_DEVELOP_H
/* A KP raw picture as half-size sRGB: one pixel per 2 x 2 cell (RGGB), the shot's white balance, the KP's own colour matrix.
 * shortcut: the DNG's BaselineExposure (about +0.5 EV) and the camera's tone curve are not applied: darker than its JPEG. */
#include <stdint.h>
#include "kphb_dng.h"
#include "kphb_jpeg.h"   /* jpg_div */

typedef struct { uint32_t x0, y0, w, h; int32_t gain[3]; uint8_t gamma[4096]; } dev_t;

/* The frame a converter shows (ActiveArea + DefaultCrop of the KP), else everything; gains from AsShotNeutral; the tables */
static void dev_start(dev_t *v, const dng_t *d, const uint8_t *b, uint32_t sz) {
    /* linear 0..4095 -> sRGB: the first value that gives 0, 1, 2 .. 255 */
    static const uint16_t FROM[256] = {
    0, 1, 2, 3, 4, 6, 7, 8, 9, 11, 12, 13, 14, 16, 17, 19, 20, 22, 24, 26,
    28, 30, 32, 34, 36, 39, 41, 44, 46, 49, 52, 55, 58, 61, 64, 67, 71, 74, 78, 81,
    85, 89, 93, 97, 101, 105, 110, 114, 119, 123, 128, 133, 138, 143, 148, 154, 159, 165, 170, 176,
    182, 188, 194, 200, 207, 213, 220, 226, 233, 240, 247, 254, 262, 269, 277, 284, 292, 300, 308, 316,
    324, 333, 341, 350, 359, 368, 377, 386, 395, 404, 414, 424, 433, 443, 453, 463, 474, 484, 495, 506,
    516, 527, 538, 550, 561, 573, 584, 596, 608, 620, 632, 645, 657, 670, 683, 696, 709, 722, 735, 749,
    762, 776, 790, 804, 818, 833, 847, 862, 876, 891, 907, 922, 937, 953, 968, 984, 1000, 1016, 1033, 1049,
    1066, 1082, 1099, 1116, 1133, 1151, 1168, 1186, 1204, 1222, 1240, 1258, 1277, 1295, 1314, 1333, 1352, 1371, 1390, 1410,
    1430, 1449, 1469, 1490, 1510, 1530, 1551, 1572, 1593, 1614, 1635, 1657, 1678, 1700, 1722, 1744, 1767, 1789, 1812, 1835,
    1857, 1881, 1904, 1927, 1951, 1975, 1999, 2023, 2047, 2072, 2096, 2121, 2146, 2171, 2196, 2222, 2248, 2273, 2299, 2326,
    2352, 2378, 2405, 2432, 2459, 2486, 2514, 2541, 2569, 2597, 2625, 2653, 2682, 2710, 2739, 2768, 2797, 2827, 2856, 2886,
    2916, 2946, 2976, 3006, 3037, 3068, 3099, 3130, 3161, 3193, 3224, 3256, 3288, 3321, 3353, 3386, 3418, 3451, 3485, 3518,
    3551, 3585, 3619, 3653, 3687, 3722, 3756, 3791, 3826, 3862, 3897, 3933, 3968, 4004, 4040, 4077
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
    /* 14-bit range 128..16254 to 0..4095: x 4095 / 16126 = 260 / 1024; a plain 16-bit file is taken as the same range */
    for (uint32_t c = 0; c < 3u; c++) v->gain[c] = v->gain[c] * 260 >> 10;
    for (uint32_t s = 0, i = 0; i < 4096u; i++) {
        while (s < 255u && i >= FROM[s + 1u]) s++;
        v->gamma[i] = (uint8_t)s;
    }
}

/* One row of v->w RGB pixels from raw rows y0 + 2n and the next */
static void dev_row(const dev_t *v, const uint16_t *a, const uint16_t *c, uint8_t *out) {
    /* camera colours after white balance -> linear sRGB, x 1024: the KP's own ColorMatrix2 (D65), rows add up to 1024 */
    static const int16_t M[3][3] = {{1472, -596, 148}, {-176, 1468, -268}, {64, -512, 1472}};
    const int32_t gr = v->gain[0], gg = v->gain[1], gb = v->gain[2];
    a += v->x0;
    c += v->x0;
    for (uint32_t x = 0; x < v->w; x++, a += 2, c += 2, out += 3) {
        int32_t p[3] = {((a[0] - 128) * gr) >> 10, ((a[1] + c[0] - 256) * gg) >> 11, ((c[1] - 128) * gb) >> 10};
        for (uint32_t k = 0; k < 3u; k++) p[k] = p[k] < 0 ? 0 : p[k] > 4095 ? 4095 : p[k];   /* burnt out = white */
        for (uint32_t k = 0; k < 3u; k++) {
            int32_t s = (M[k][0] * p[0] + M[k][1] * p[1] + M[k][2] * p[2]) >> 10;
            out[k] = v->gamma[s < 0 ? 0 : s > 4095 ? 4095 : s];
        }
    }
}
#endif
