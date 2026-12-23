/*
 * Astrophoto Image Processing (backported from Pentax K-3 Mark III v2.20 /
 * K-1 Mark II v2.51 `DigitalFilterAstroEffect` / `AstroPhotoParameter`).
 *
 * Interactive KPHB app launched from the Launcher Apps tab.
 * Implements all 6 official Pentax Astrophoto Processing sliders (0..5 each):
 *   1. Background Darkness  - estimates sky floor per channel & subtracts light pollution
 *   2. Astro Clarity        - local 3x3 high-pass contrast boost above sky floor
 *   3. Star Brightness      - selective highlight enhancement on bright point sources
 *   4. Color Cast           - neutralizes orange/blue sky background cast toward neutral
 *   5. Fringe Reduction     - suppresses purple/magenta chromatic aberration star halos
 *   6. Shading (Vignette)   - radial r^2 corner illumination lift
 *
 * Works on the last DNG shot: half size (one pixel per 2 x 2 raw cell, 3008 x 2000), the shot's white balance, the KP's
 * colours in sRGB, then all 6 integer fixed-point stages; the result is C:\KPHB\ASTRO\ASnnnn.BMP, nnnn = the shot's number.
 * A picture C:\KPHB\ASTRO\IN.PPM (24-bit RGB P6) is taken instead when there is one: the result is OUT.PPM.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"
#include "kphb_dng.h"

#define W KPHB_LCD_W
#define H KPHB_LCD_H

#define C_BG   0xFF121622u
#define C_BAR  0xFF342458u
#define C_SEL  0xFF40A4F0u
#define C_TEXT 0xFFF0F0F0u
#define C_DIM  0xFF98A0B4u
#define C_OK   0xFF60E878u
#define C_WARN 0xFFF0D050u
#define C_DARK 0xFF101010u

static const char *const PARAM_NAMES[6] = {
    "Background Darkness",
    "Astro Clarity",
    "Star Brightness",
    "Color Cast Neutral",
    "Fringe Reduction",
    "Shading / Vignette",
};

static const kphb_api_t *api;
#include "kphb_dcim.h"
static uint32_t *fb;
static char status[96];

static uint32_t udiv(uint32_t n, uint32_t d) {
    if (!d) return 0u;
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

static int32_t sdiv(int32_t n, int32_t d) {
    if (!d) return 0;
    int neg = 0;
    uint32_t un = n < 0 ? (neg ^= 1, (uint32_t)(-n)) : (uint32_t)n;
    uint32_t ud = d < 0 ? (neg ^= 1, (uint32_t)(-d)) : (uint32_t)d;
    int32_t q = (int32_t)udiv(un, ud);
    return neg ? -q : q;
}

static uint8_t clamp8(int32_t v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

static void fill(int x, int y, int w, int h, uint32_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    for (int j = y; j < y + h && j < (int)H; j++)
        for (int i = x; i < x + w && i < (int)W; i++) fb[j * (int)W + i] = c;
}

static int text(int x, int y, const char *s, uint32_t c, int sc) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc, y + r * sc, sc, sc, c);
    }
    return x;
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_u(char *p, uint32_t v) {
    char tmp[12]; int n = 0;
    do { uint32_t q = udiv(v, 10u); tmp[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
}

static int parse_ppm(const uint8_t *buf, uint32_t sz, uint32_t *w, uint32_t *h, uint32_t *hdr_len) {
    if (sz < 11u || buf[0] != 'P' || buf[1] != '6') return 0;
    uint32_t p = 2u, vals[3];
    vals[0] = vals[1] = vals[2] = 0u;
    for (int k = 0; k < 3; k++) {
        while (p < sz && (buf[p] == ' ' || buf[p] == '\t' || buf[p] == '\r' || buf[p] == '\n' || buf[p] == '#')) {
            if (buf[p] == '#') { while (p < sz && buf[p] != '\n') p++; }
            else p++;
        }
        if (p >= sz || buf[p] < '0' || buf[p] > '9') return 0;
        uint32_t v = 0u;
        while (p < sz && buf[p] >= '0' && buf[p] <= '9') v = v * 10u + (uint32_t)(buf[p++] - '0');
        vals[k] = v;
    }
    if (p >= sz) return 0;
    p++;
    if (!vals[0] || !vals[1] || vals[2] != 255u || p + vals[0] * vals[1] * 3u > sz) return 0;
    *w = vals[0]; *h = vals[1]; *hdr_len = p;
    return 1;
}

/* Estimate 25th-percentile sky floor per RGB channel */
static void estimate_sky_bg(const uint8_t *rgb, uint32_t npix, uint32_t bg[3]) {
    static uint32_t h_r[256], h_g[256], h_b[256];
    for (int i = 0; i < 256; i++) h_r[i] = h_g[i] = h_b[i] = 0u;
    uint32_t step = npix > 65536u ? 4u : 1u, cnt = 0u;
    for (uint32_t i = 0; i < npix; i += step) {
        h_r[rgb[i * 3u + 0u]]++;
        h_g[rgb[i * 3u + 1u]]++;
        h_b[rgb[i * 3u + 2u]]++;
        cnt++;
    }
    uint32_t target = cnt >> 2; /* 25th percentile */
    uint32_t *hs[3] = {h_r, h_g, h_b};
    for (int c = 0; c < 3; c++) {
        uint32_t acc = 0u;
        bg[c] = 0u;
        for (uint32_t v = 0; v < 256u; v++) {
            acc += hs[c][v];
            if (acc >= target) { bg[c] = v; break; }
        }
    }
}

static void measure_metrics(const uint8_t *rgb, uint32_t w, uint32_t h,
                            uint32_t *out_bg, uint32_t *out_corner, uint32_t *out_purple, uint32_t *out_peak) {
    uint32_t bg[3];
    estimate_sky_bg(rgb, w * h, bg);
    *out_bg = (bg[0] + 2u * bg[1] + bg[2]) >> 2;

    /* Corner average (top-left 8x8) */
    uint32_t csum = 0u, ccnt = 0u;
    for (uint32_t y = 0; y < 8u && y < h; y++)
        for (uint32_t x = 0; x < 8u && x < w; x++) {
            const uint8_t *p = rgb + (y * w + x) * 3u;
            csum += (p[0] + 2u * p[1] + p[2]) >> 2;
            ccnt++;
        }
    *out_corner = ccnt ? udiv(csum, ccnt) : 0u;

    /* Total purple excess + peak star luma */
    uint32_t psum = 0u, peak = 0u;
    for (uint32_t i = 0; i < w * h; i++) {
        uint32_t r = rgb[i * 3u], g = rgb[i * 3u + 1u], b = rgb[i * 3u + 2u];
        uint32_t y = (r + 2u * g + b) >> 2;
        if (y > peak) peak = y;
        if (r > g && b > g) {
            uint32_t ex = (r - g) < (b - g) ? (r - g) : (b - g);
            if (ex > 15u) psum += ex;
        }
    }
    *out_purple = psum;
    *out_peak = peak;
}

#define MAX_DNG (64u * 1024u * 1024u)
#define BMP_HDR 54u

/* One picture on its way through the app. `file` is the whole output file, `rgb` the pixels in it */
typedef struct { uint8_t *file, *rgb; uint32_t size, w, h, bmp; char out[40]; } pic_t;

static uint8_t *load(const char *path, uint32_t max, uint32_t *sz) {
    uint32_t h = 0;
    uint8_t *buf = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    if (api->file_size(h, sz) && *sz && *sz <= max && (buf = (uint8_t *)api->alloc(*sz)) && !api->file_read(h, buf, *sz)) {
        api->free(buf);
        buf = 0;
    }
    api->file_close(h);
    return buf;
}

/* White balance gains, x 1024, green = 1: from AsShotNeutral in the first directory */
static void white_balance(const uint8_t *b, uint32_t sz, uint32_t gain[3]) {
    uint32_t o = dng_le(b + 4, 4), n = dng_le(b + o, 2);   /* dng_open checked that the directory is in the file */
    gain[0] = gain[1] = gain[2] = 1024u;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = b + o + 2u + 12u * i;
        uint32_t v = dng_le(e + 8, 4);
        if (dng_le(e, 2) != 50728u || dng_le(e + 4, 4) != 3u || v > sz || sz - v < 24u) continue;
        for (uint32_t c = 0; c < 3u; c++) {
            uint32_t num = dng_le(b + v + 8u * c, 4), den = dng_le(b + v + 8u * c + 4u, 4);
            while (num > 0xFFFFu || den > 0x3FFFFFu) { num >>= 1; den >>= 1; }
            uint32_t g = udiv(den << 10, num);
            if (g >= 256u && g <= 8192u) gain[c] = g;
        }
    }
}

/* The raw data (RGGB) as half-size sRGB. 0 = damaged data */
static int develop(const dng_t *d, const uint8_t *b, const uint32_t wb[3], uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t *out) {
    /* camera colours after white balance -> linear sRGB, x 1024: the KP's own ColorMatrix2 (D65), rows add up to 1024 */
    static const int16_t M[3][3] = {{1472, -596, 148}, {-176, 1468, -268}, {64, -512, 1472}};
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
    static uint8_t gamma[4096];
    static uint16_t row[2][16384];
    for (uint32_t v = 0, i = 0; i < 4096u; i++) {
        while (v < 255u && i >= FROM[v + 1u]) v++;
        gamma[i] = (uint8_t)v;
    }
    /* 14-bit range 128..16254 to 0..4095: x 4095 / 16126 = 260 / 1024; a plain 16-bit file is taken as the same range */
    int32_t gr = (int32_t)(wb[0] * 260u >> 10), gg = (int32_t)(wb[1] * 260u >> 10), gb = (int32_t)(wb[2] * 260u >> 10);
    dng_rd_t r;
    dng_read_start(&r, d, b);
    for (uint32_t y = 0; y < y0; y++) dng_row(&r, d, row[0]);
    for (uint32_t y = 0; y < h; y++) {
        dng_row(&r, d, row[0]);
        dng_row(&r, d, row[1]);
        const uint16_t *a = row[0] + x0, *c = row[1] + x0;
        for (uint32_t x = 0; x < w; x++, a += 2, c += 2, out += 3) {
            int32_t p[3] = {((a[0] - 128) * gr) >> 10, ((a[1] + c[0] - 256) * gg) >> 11, ((c[1] - 128) * gb) >> 10};
            for (uint32_t k = 0; k < 3u; k++) p[k] = p[k] < 0 ? 0 : p[k] > 4095 ? 4095 : p[k];   /* burnt out = white */
            for (uint32_t k = 0; k < 3u; k++) {
                int32_t v = (M[k][0] * p[0] + M[k][1] * p[1] + M[k][2] * p[2]) >> 10;
                out[k] = gamma[v < 0 ? 0 : v > 4095 ? 4095 : v];
            }
        }
        if (r.bad) return 0;
    }
    return 1;
}

static int load_ppm(pic_t *p) {
    uint32_t hdr = 0;
    p->file = load("C:\\KPHB\\ASTRO\\IN.PPM", 32u * 1024u * 1024u, &p->size);
    if (!p->file) return 0;
    if (!parse_ppm(p->file, p->size, &p->w, &p->h, &hdr)) {
        api->free(p->file);
        p->file = 0;
        return 0;
    }
    p->rgb = p->file + hdr;
    p->bmp = 0u;
    put_s(p->out, "C:\\KPHB\\ASTRO\\OUT.PPM");
    return 1;
}

static int load_dng(pic_t *p) {
    static dcim_t dcim;
    static dng_t d;
    char path[40];
    uint32_t sz = 0, wb[3];
    if (!dcim_scan(&dcim)) { put_s(status, "No DNG in the last DCIM folder and no C:\\KPHB\\ASTRO\\IN.PPM"); return 0; }
    dcim_path(&dcim, dcim.n - 1u, path);
    uint8_t *b = load(path, MAX_DNG, &sz);
    if (!b) { put_s(put_s(status, "Cannot read "), path); return 0; }
    if (!dng_open(b, sz, &d)) { api->free(b); put_s(put_s(status, "Not a raw picture this app knows: "), path); return 0; }
    /* the KP's frame: masked pixels and the converters' margin off (ActiveArea + DefaultCrop) */
    int kp = d.w == 6112u && d.h == 4060u;
    p->w = kp ? 3008u : d.w >> 1;
    p->h = kp ? 2000u : d.h >> 1;
    uint32_t line = p->w * 3u, pad = (4u - (line & 3u)) & 3u;
    p->bmp = 1u;
    p->size = BMP_HDR + (line + pad) * p->h;
    p->file = (uint8_t *)api->alloc(p->size);
    p->rgb = p->file + BMP_HDR;
    white_balance(b, sz, wb);
    int ok = p->file && develop(&d, b, wb, kp ? 60u : 0u, kp ? 44u : 0u, p->w, p->h, p->rgb);
    api->free(b);
    if (!ok) {
        if (p->file) api->free(p->file);
        put_s(put_s(status, p->file ? "Damaged file: " : "Not enough memory for "), path);
        p->file = 0;
        return 0;
    }
    char *q = put_s(p->out, "C:\\KPHB\\ASTRO\\AS");
    for (uint32_t i = 0; i < 4u; i++) *q++ = path[21u + i];
    put_s(q, ".BMP");
    api->printf("[ASTROPROC] %s white balance %u %u %u\n", path, wb[0], wb[1], wb[2]);
    return 1;
}

/* RGB rows in place to a BMP: blue first, rows padded to 4 bytes, top row first (negative height) */
static void make_bmp(pic_t *p) {
    uint32_t line = p->w * 3u, pad = (4u - (line & 3u)) & 3u;
    for (uint32_t i = 0; i < p->w * p->h; i++) {
        uint8_t *c = p->rgb + 3u * i, v = c[0];
        c[0] = c[2];
        c[2] = v;
    }
    if (pad)
        for (uint32_t y = p->h; y--;) {
            uint8_t *to = p->rgb + y * (line + pad), *from = p->rgb + y * line;
            for (uint32_t i = line; i--;) to[i] = from[i];
            for (uint32_t i = 0; i < pad; i++) to[line + i] = 0u;
        }
    uint8_t *f = p->file;
    for (uint32_t i = 0; i < BMP_HDR; i++) f[i] = 0u;
    f[0] = 'B'; f[1] = 'M';
    dng_put32(f + 2, p->size);
    dng_put32(f + 10, BMP_HDR);
    dng_put32(f + 14, 40u);
    dng_put32(f + 18, p->w);
    dng_put32(f + 22, 0u - p->h);
    f[26] = 1u;
    f[28] = 24u;
    dng_put32(f + 34, p->size - BMP_HDR);
}

static int run_process(const uint8_t lv[6]) {
    static pic_t pic;
    if (!load_ppm(&pic) && !load_dng(&pic)) {
        api->printf("[ASTROPROC] %s\n", status);
        return 0;
    }
    uint32_t iw = pic.w, ih = pic.h;
    uint8_t *rgb = pic.rgb;
    uint32_t npix = iw * ih;
    uint32_t bg0, cor0, pur0, pk0;
    measure_metrics(rgb, iw, ih, &bg0, &cor0, &pur0, &pk0);

    /* Stage 0: Shading / Vignette radial lift (before background subtraction) */
    if (lv[5] > 0u) {
        int32_t cx = (int32_t)(iw >> 1), cy = (int32_t)(ih >> 1);
        uint32_t r2max = (uint32_t)(cx * cx + cy * cy);
        if (r2max == 0u) r2max = 1u;
        uint32_t k_q8 = (uint32_t)lv[5] * 36u; /* up to ~1.7x at extreme corner at lv=5 */
        uint32_t recip = udiv(0xFFFFFFFFu, r2max);   /* one division per image, not per pixel: the A9 has no divide instruction */
        for (uint32_t y = 0; y < ih; y++) {
            int32_t dy = (int32_t)y - cy;
            for (uint32_t x = 0; x < iw; x++) {
                int32_t dx = (int32_t)x - cx;
                uint32_t r2 = (uint32_t)(dx * dx + dy * dy);
                uint32_t n = r2 * k_q8, q = (uint32_t)(((uint64_t)n * recip) >> 32);
                for (n -= q * r2max; n >= r2max; n -= r2max) q++;   /* the rounded-down reciprocal is at most 2 short */
                uint32_t gain = 256u + q;
                uint8_t *p = rgb + (y * iw + x) * 3u;
                p[0] = clamp8((int32_t)((p[0] * gain + 128u) >> 8));
                p[1] = clamp8((int32_t)((p[1] * gain + 128u) >> 8));
                p[2] = clamp8((int32_t)((p[2] * gain + 128u) >> 8));
            }
        }
    }

    /* Estimate post-vignette sky floor per channel */
    uint32_t sky[3];
    estimate_sky_bg(rgb, npix, sky);
    uint32_t sky_min = sky[0] < sky[1] ? sky[0] : sky[1];
    if (sky[2] < sky_min) sky_min = sky[2];
    int32_t sky_luma = (int32_t)((sky[0] + 2u * sky[1] + sky[2]) >> 2);

    /* Stage 1 + 2 + 3 + 4: Color Cast + Background Darkness + Fringe Reduction + Star Brightness */
    int32_t cast_sub[3];
    for (int c = 0; c < 3; c++) {
        cast_sub[c] = sdiv(((int32_t)sky[c] - (int32_t)sky_min) * (int32_t)lv[3], 5);
    }
    int32_t bg_sub = sdiv((int32_t)sky_min * (int32_t)lv[0] * 17, 100); /* up to 85% of sky floor */

    for (uint32_t i = 0; i < npix; i++) {
        uint8_t *p = rgb + i * 3u;
        int32_t r = (int32_t)p[0] - cast_sub[0] - bg_sub;
        int32_t g = (int32_t)p[1] - cast_sub[1] - bg_sub;
        int32_t b = (int32_t)p[2] - cast_sub[2] - bg_sub;
        if (r < 0) r = 0;
        if (g < 0) g = 0;
        if (b < 0) b = 0;

        /* Fringe Reduction: suppress purple/magenta halo where R > G and B > G */
        if (lv[4] > 0u && r > g && b > g) {
            int32_t ex = (r - g) < (b - g) ? (r - g) : (b - g);
            int32_t cut = ex * (int32_t)lv[4] * 18 / 100; /* up to 90% suppression */
            r -= cut;
            b -= cut;
        }

        /* Star Brightness: boost highlights clearly above residual background */
        if (lv[2] > 0u) {
            int32_t lum = (r + 2 * g + b) >> 2;
            int32_t thr = 36;
            if (lum > thr) {
                int32_t boost_q8 = 256 + (int32_t)lv[2] * 24 * (lum - thr) / 220;
                r = (r * boost_q8 + 128) >> 8;
                g = (g * boost_q8 + 128) >> 8;
                b = (b * boost_q8 + 128) >> 8;
            }
        }
        p[0] = clamp8(r);
        p[1] = clamp8(g);
        p[2] = clamp8(b);
    }

    /* Stage 5: Astro Clarity (3x3 local contrast / unsharp mask) */
    if (lv[1] > 0u && iw >= 3u && ih >= 3u) {
        uint8_t *copy = (uint8_t *)api->alloc(npix * 3u);
        if (copy) {
            for (uint32_t i = 0; i < npix * 3u; i++) copy[i] = rgb[i];
            int32_t k = (int32_t)lv[1] * 28; /* Q8 clarity gain */
            const int32_t stride = (int32_t)(iw * 3u), floor = sky_luma / 4;
            for (uint32_t y = 1u; y + 1u < ih; y++) {
                const uint8_t *c = copy + y * (uint32_t)stride + 3u, *end = c + stride - 6;
                uint8_t *out = rgb + (c - copy);
                for (; c < end; c++, out++) {
                    int32_t cur = *c;
                    if (cur > floor) *out = clamp8(cur + (((cur - ((c[-stride] + c[stride] + c[-3] + c[3]) >> 2)) * k) >> 8));
                }
            }
            api->free(copy);
        }
    }

    uint32_t bg1, cor1, pur1, pk1;
    measure_metrics(rgb, iw, ih, &bg1, &cor1, &pur1, &pk1);

    if (pic.bmp) make_bmp(&pic);
    if (KPHB_HAS(api, file_mkdir)) api->file_mkdir("C:\\KPHB\\ASTRO");
    api->file_delete(pic.out);
    uint32_t oh = 0;
    int wok = 0;
    if (api->file_open(pic.out, KPHB_O_CREATE, &oh)) {
        wok = api->file_write(oh, pic.file, pic.size);
        api->file_close(oh);
    }
    api->free(pic.file);
    if (!wok) api->file_delete(pic.out);   /* no half a picture on a full card */
    if (wok) {
        char *p = put_s(put_s(put_s(status, "Saved "), pic.out + 14), "  bg:"); p = put_u(p, bg0); p = put_s(p, "->");
        p = put_u(p, bg1); p = put_s(p, "  purple:"); p = put_u(p, pur0); p = put_s(p, "->"); put_u(p, pur1);
        api->printf("[ASTROPROC] done %ux%u bg=%u->%u corner=%u->%u purple=%u->%u peak=%u->%u\n",
                    iw, ih, bg0, bg1, cor0, cor1, pur0, pur1, pk0, pk1);
    } else {
        put_s(put_s(status, "Failed writing "), pic.out);
        api->printf("[ASTROPROC] %s\n", status);
    }
    return wok;
}

static void draw(int sel, const uint8_t lv[6]) {
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "Astrophoto Image Processing", C_TEXT, 2);

    char num[8];
    for (int i = 0; i < 6; i++) {
        int y = 64 + i * 48;
        uint32_t bg = i == sel ? C_SEL : 0xFF202638u;
        uint32_t fg = i == sel ? C_DARK : C_TEXT;
        fill(20, y, W - 40, 40, bg);
        text(32, y + 4, PARAM_NAMES[i], fg, 2);
        /* 5-step bar indicator */
        for (int b = 0; b < 5; b++) {
            uint32_t bc = b < (int)lv[i] ? (i == sel ? C_DARK : C_OK) : 0xFF384050u;
            fill(450 + b * 36, y + 10, 28, 20, bc);
        }
        put_u(num, lv[i]);
        text(644, y + 4, num, fg, 2);
    }

    text(20, 366, "The last DNG shot  ->  C:\\KPHB\\ASTRO\\ASnnnn.BMP, half size (IN.PPM -> OUT.PPM)", C_DIM, 1);
    text(20, H - 56, status, C_OK, 1);
    text(20, H - 30, "UP/DOWN select   LEFT/RIGHT level (0..5)   OK process   ERASE/MENU back", C_DIM, 1);
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
}

static void wait_release(void) {
    static const uint8_t keys[] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT,
                                   KPHB_KEY_OK, KPHB_KEY_ERASE, KPHB_KEY_MENU};
    for (int t = 0; t < 150; t++) {
        int any = 0;
        for (uint32_t i = 0; i < sizeof(keys); i++)
            if (api->key_is_down(keys[i])) any = 1;
        if (!any) break;
        api->sleep_ms(20);
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) api->exit_task();
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;

    int sel = 0;
    uint8_t lv[6];
    lv[0] = 3; lv[1] = 3; lv[2] = 2; lv[3] = 3; lv[4] = 4; lv[5] = 3;
    put_s(status, "Ready (K-3 III v2.20 / K-1 II v2.51 6-stage Astro Filter)");
    api->printf("[ASTROPROC] open\n");
    draw(sel, lv);
    wait_release();

    static const uint8_t nav[5] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK};
    uint8_t prev[5] = {1, 1, 1, 1, 1};
    for (;;) {
        if (api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_MENU)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;   /* power switch: the paused camera must run to turn off */
        int dirty = 0;
        for (int k = 0; k < 5; k++) {
            uint8_t d = (uint8_t)api->key_is_down(nav[k]);
            if (d && !prev[k]) {
                dirty = 1;
                if (k == 0 && sel > 0) sel--;
                else if (k == 1 && sel < 5) sel++;
                else if (k == 2 && lv[sel] > 0u) lv[sel]--;
                else if (k == 3 && lv[sel] < 5u) lv[sel]++;
                else if (k == 4) {
                    put_s(status, "Processing Astrophoto 6-stage pipeline...");
                    draw(sel, lv);
                    run_process(lv);
                    wait_release();
                    prev[4] = 1;
                }
            }
            prev[k] = d;
        }
        if (dirty) draw(sel, lv);
        api->sleep_ms(15);
    }

    api->osd_set_fb(ofb, ow, oh, op);
    wait_release();
    api->free(fb);
    api->printf("[ASTROPROC] close\n");
    api->exit_task();
}
