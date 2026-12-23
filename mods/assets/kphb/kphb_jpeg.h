#ifndef KPHB_JPEG_H
#define KPHB_JPEG_H
/* A small baseline JPEG writer (4:2:0, the standard Huffman tables) for apps that have a finished picture: RGB rows in, 16 at a
 * time. No division per pixel (the Cortex-A9 has no divide instruction). Only <stdint.h>; tests/test_jpeg.py builds it for
 * the host and compares what ffmpeg reads back. */
#include <stdint.h>

typedef struct {
    uint8_t *p, *start, *end;
    uint32_t acc, cnt, bad, w, h, y;
    int32_t dc[3];
    uint32_t rec[2][64];          /* 2^17 / quantiser, natural order */
    uint8_t q[2][64];
    uint32_t dc_code[2][12], ac_code[2][256];   /* length << 16 | code */
} jpg_t;

static const uint8_t JPG_ZIGZAG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
/* ITU-T T.81 annex K: quantisers in natural order, then the Huffman tables as in the file (16 counts, the symbols) */
static const uint8_t JPG_Q[2][64] = {
    {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
     18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99},
    {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};
static const uint8_t JPG_DC[2][28] = {
    {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
    {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
static const uint8_t JPG_AC[2][178] = {
    {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D,
     0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
     0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
     0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
     0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
     0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
     0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
     0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA},
    {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
     0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
     0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
     0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
     0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
     0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
     0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
     0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}};

static uint32_t jpg_div(uint32_t n, uint32_t d) {
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = r << 1 | (n >> i & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

static void jpg_bytes(jpg_t *j, const uint8_t *b, uint32_t n) {
    if ((uint32_t)(j->end - j->p) < n) { j->bad = 1u; return; }
    while (n--) *j->p++ = *b++;
}

/* n <= 16 bits; the caller keeps 512 bytes free per block */
static void jpg_put(jpg_t *j, uint32_t v, uint32_t n) {
    j->acc = j->acc << n | v;
    j->cnt += n;
    while (j->cnt >= 8u) {
        uint8_t c = (uint8_t)(j->acc >> (j->cnt -= 8u));
        *j->p++ = c;
        if (c == 0xFFu) *j->p++ = 0u;
    }
}

static void jpg_codes(uint32_t *code, const uint8_t *t) {
    const uint8_t *s = t + 16;
    for (uint32_t len = 1u, c = 0u; len <= 16u; len++, c <<= 1)
        for (uint32_t n = t[len - 1u]; n; n--) code[*s++] = len << 16 | c++;
}

/* Headers. quality 1..100 as in libjpeg. */
static void jpg_start(jpg_t *j, uint8_t *out, uint32_t room, uint32_t w, uint32_t h, uint32_t quality) {
    static const uint8_t app0[] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
    static const uint8_t sos[] = {0xFF, 0xDA, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0};
    uint8_t sof[] = {0xFF, 0xC0, 0, 17, 8, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)(w >> 8), (uint8_t)w, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
    uint32_t scale = quality < 50u ? jpg_div(5000u, quality ? quality : 1u) : 200u - 2u * (quality > 100u ? 100u : quality);
    j->p = j->start = out;
    j->end = out + room;
    j->acc = j->cnt = j->bad = j->y = 0u;
    j->w = w; j->h = h;
    j->dc[0] = j->dc[1] = j->dc[2] = 0;
    jpg_bytes(j, app0, sizeof(app0));
    for (uint32_t t = 0; t < 2u; t++) {
        uint8_t head[5] = {0xFF, 0xDB, 0, 67, (uint8_t)t}, dqt[64];
        for (uint32_t i = 0; i < 64u; i++) {
            uint32_t q = jpg_div(JPG_Q[t][i] * scale + 50u, 100u);
            j->q[t][i] = (uint8_t)(q = q < 1u ? 1u : q > 255u ? 255u : q);
            j->rec[t][i] = jpg_div((1u << 17) + (q >> 1), q);
        }
        for (uint32_t i = 0; i < 64u; i++) dqt[i] = j->q[t][JPG_ZIGZAG[i]];
        jpg_bytes(j, head, 5u);
        jpg_bytes(j, dqt, 64u);
    }
    jpg_bytes(j, sof, sizeof(sof));
    for (uint32_t t = 0; t < 2u; t++) {
        uint8_t dc[5] = {0xFF, 0xC4, 0, 31, (uint8_t)t}, ac[5] = {0xFF, 0xC4, 0, 181, (uint8_t)(0x10u | t)};
        jpg_bytes(j, dc, 5u); jpg_bytes(j, JPG_DC[t], 28u);
        jpg_bytes(j, ac, 5u); jpg_bytes(j, JPG_AC[t], 178u);
        jpg_codes(j->dc_code[t], JPG_DC[t]);
        jpg_codes(j->ac_code[t], JPG_AC[t]);
    }
    jpg_bytes(j, sos, sizeof(sos));
}

/* Forward DCT (Loeffler, Ligtenberg, Moschytz), 13-bit constants; the result is 8 times the true one. `s` = element step. */
static void jpg_dct1(int32_t *d, uint32_t s, uint32_t down, uint32_t up) {
#define JD(v) (((v) + (1 << (13u + down - up - 1u))) >> (13u + down - up))
    int32_t t0 = d[0] + d[7 * s], t7 = d[0] - d[7 * s], t1 = d[s] + d[6 * s], t6 = d[s] - d[6 * s];
    int32_t t2 = d[2 * s] + d[5 * s], t5 = d[2 * s] - d[5 * s], t3 = d[3 * s] + d[4 * s], t4 = d[3 * s] - d[4 * s];
    int32_t a = t0 + t3, b = t0 - t3, c = t1 + t2, e = t1 - t2, z1 = (e + b) * 4433;
    d[0] = JD((a + c) * 8192);
    d[4 * s] = JD((a - c) * 8192);
    d[2 * s] = JD(z1 + b * 6270);
    d[6 * s] = JD(z1 - e * 15137);
    int32_t z5 = (t4 + t6 + t5 + t7) * 9633, za = (t4 + t7) * -7373, zb = (t5 + t6) * -20995;
    int32_t zc = (t4 + t6) * -16069 + z5, zd = (t5 + t7) * -3196 + z5;
    d[7 * s] = JD(t4 * 2446 + za + zc);
    d[5 * s] = JD(t5 * 16819 + zb + zd);
    d[3 * s] = JD(t6 * 25172 + zb + zc);
    d[s] = JD(t7 * 12299 + za + zd);
#undef JD
}

static void jpg_block(jpg_t *j, int32_t *b, uint32_t c) {
    const uint32_t t = c != 0u, *rec = j->rec[t], *ac = j->ac_code[t];
    if (j->end - j->p < 512) { j->bad = 1u; return; }
    for (uint32_t i = 0; i < 8u; i++) jpg_dct1(b + 8u * i, 1u, 0u, 2u);
    for (uint32_t i = 0; i < 8u; i++) jpg_dct1(b + i, 8u, 2u, 0u);
    uint32_t run = 0u;
    for (uint32_t k = 0; k < 64u; k++) {
        const uint32_t at = JPG_ZIGZAG[k];
        int32_t v = b[at], neg = v < 0;
        uint32_t m = (uint32_t)(neg ? -v : v) * rec[at] + (1u << 19), n = 0u, code;
        if (k && m < 1u << 20) { run++; continue; }   /* most of them */
        m >>= 20;
        if (!k) {
            v = neg ? -(int32_t)m : (int32_t)m;
            int32_t diff = v - j->dc[c];
            j->dc[c] = v;
            neg = diff < 0;
            m = (uint32_t)(neg ? -diff : diff);
        } else {
            if (m > 1023u) m = 1023u;
            for (; run > 15u; run -= 16u) jpg_put(j, ac[0xF0] & 0xFFFFu, ac[0xF0] >> 16);
        }
        if (m) n = 32u - (uint32_t)__builtin_clz(m);
        code = k ? ac[run << 4 | n] : j->dc_code[t][n];
        jpg_put(j, code & 0xFFFFu, code >> 16);
        if (n) jpg_put(j, neg ? ~m & ((1u << n) - 1u) : m, n);
        run = 0u;
    }
    if (run) jpg_put(j, ac[0] & 0xFFFFu, ac[0] >> 16);
}

/* The next 16 rows (fewer at the bottom) of RGB bytes, `pitch` bytes apart */
static void jpg_rows(jpg_t *j, const uint8_t *rgb, uint32_t pitch) {
    const uint32_t rows = j->h - j->y < 16u ? j->h - j->y : 16u;
    for (uint32_t x0 = 0; x0 < j->w && !j->bad; x0 += 16u) {
        int32_t yy[4][64], cb[64], cr[64];
        for (uint32_t i = 0; i < 64u; i++) cb[i] = cr[i] = 0;
        for (uint32_t y = 0; y < 16u; y++) {
            const uint8_t *p = rgb + (y < rows ? y : rows - 1u) * pitch + 3u * x0;
            int32_t *l = yy[(y >> 3) * 2u] + (y & 7u) * 8u, *cbr = cb + (y >> 1) * 8u, *crr = cr + (y >> 1) * 8u;
            for (uint32_t x = 0; x < 16u; x += 2u, l += 2) {
                if (x == 8u) l += 56;
                int32_t r = p[0], g = p[1], b = p[2];
                l[0] = ((19595 * r + 38470 * g + 7471 * b + 32768) >> 16) - 128;
                if (x0 + x + 1u < j->w) p += 3;   /* the edge goes on */
                const int32_t r1 = p[0], g1 = p[1], b1 = p[2];
                l[1] = ((19595 * r1 + 38470 * g1 + 7471 * b1 + 32768) >> 16) - 128;
                if (x0 + x + 2u < j->w) p += 3;
                r += r1; g += g1; b += b1;
                *cbr++ += -11056 * r - 21712 * g + 32768 * b;
                *crr++ += 32768 * r - 27440 * g - 5328 * b;
            }
        }
        for (uint32_t i = 0; i < 64u; i++) {   /* the mean of four */
            cb[i] = (cb[i] + (1 << 17)) >> 18;
            cr[i] = (cr[i] + (1 << 17)) >> 18;
            cb[i] = cb[i] > 127 ? 127 : cb[i];
            cr[i] = cr[i] > 127 ? 127 : cr[i];
        }
        for (uint32_t i = 0; i < 4u; i++) jpg_block(j, yy[i], 0u);
        jpg_block(j, cb, 1u);
        jpg_block(j, cr, 2u);
    }
    j->y += rows;
}

/* The file's length, 0 = it did not fit */
static uint32_t jpg_end(jpg_t *j) {
    static const uint8_t eoi[] = {0xFF, 0xD9};
    if (!j->bad && j->end - j->p >= 4) {
        if (j->cnt) jpg_put(j, (1u << (8u - j->cnt)) - 1u, 8u - j->cnt);
        jpg_bytes(j, eoi, 2u);
    } else {
        j->bad = 1u;
    }
    return j->bad ? 0u : (uint32_t)(j->p - j->start);
}
#endif
