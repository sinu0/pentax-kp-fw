#ifndef KPHB_DNG_H
#define KPHB_DNG_H
/* Raw pictures row by row. The KP writes DNG with one lossless JPEG strip (SOF3, 14 bits, two components side by side,
 * predictor 1, one Huffman table, no restarts) followed by the preview; plain 16-bit strips are read too.
 * The writer packs rows with the source's own table, so the result has the KP's layout: header, raw strip, preview.
 * Only <stdint.h>; tests/test_dng_codec.py builds it for the host and compares it with ffmpeg on real files. */
#include <stdint.h>

#define DNG_LUT_BITS 12u

typedef struct {
    uint32_t w, h, bits;               /* bits per sample; 16 when plain */
    uint32_t black, white;             /* the KP: 128 and 16254, at high ISO 512 and 15871 (3200 checked) */
    uint32_t raw_ifd;                  /* the file offset of the raw picture's directory */
    uint32_t off, len;                 /* the raw strip */
    uint32_t len_at;                   /* file offset of the strip's byte count */
    uint32_t next_off, next_at;        /* the preview strip after it and the file offset of its offset; 0 = none */
    uint32_t next_len, next_ifd;       /* its length, and the file offset of its directory */
    uint32_t packed;                   /* 1 = lossless JPEG */
    uint32_t scan;                     /* packed: file offset of the entropy-coded data */
    uint32_t code[17];                 /* packed, per difference class: code length << 16 | code; 0 = not in the table */
    uint32_t lut[1u << DNG_LUT_BITS];  /* bits to drop | class << 8 (0xFF = difference is in bits 16-31) */
} dng_t;

typedef struct { const uint8_t *p, *end; uint32_t acc, cnt, over, bad; uint16_t up[2]; } dng_rd_t;
/* rd: cnt valid bits at the top of acc, over = how many made-up bits were appended after the data */
typedef struct { uint8_t *p, *start, *end; uint32_t acc, cnt, bad; uint16_t up[2]; } dng_wr_t;

static uint32_t dng_le(const uint8_t *p, uint32_t n) {
    uint32_t v = 0u;
    while (n--) v = v << 8 | p[n];
    return v;
}

static int32_t dng_extend(uint32_t v, uint32_t s) {  /* s bits of a JPEG difference to its value */
    return s && v < 1u << (s - 1u) ? (int32_t)v - (int32_t)((1u << s) - 1u) : (int32_t)v;
}

static int dng_table(dng_t *d, const uint8_t *cnt, const uint8_t *sym, uint32_t room) {
    uint32_t code = 0u, n = 0u;
    for (uint32_t i = 0; i < 1u << DNG_LUT_BITS; i++) d->lut[i] = 0u;
    for (uint32_t i = 0; i < 17u; i++) d->code[i] = 0u;
    for (uint32_t len = 1u; len <= 16u; len++, code <<= 1) {
        for (uint32_t k = cnt[len - 1u]; k; k--, code++) {
            if (n >= room || len > DNG_LUT_BITS || code >> len || sym[n] > 15u) return 0;
            uint32_t s = sym[n++], left = DNG_LUT_BITS - len;
            d->code[s] = len << 16 | code;
            for (uint32_t i = 0; i < 1u << left; i++) {
                uint32_t e = len | s << 8;
                if (s <= left) e = (len + s) | 0xFF00u | (uint32_t)dng_extend(i >> (left - s), s) << 16;
                d->lut[code << left | i] = e;
            }
        }
    }
    return n != 0u;
}

static int dng_jpeg(dng_t *d, const uint8_t *b) {
    uint32_t p = d->off + 2u, end = d->off + d->len, sof = 0u, dht = 0u;
    if (d->len < 4u || b[d->off] != 0xFFu || b[d->off + 1u] != 0xD8u) return 0;
    while (p + 4u <= end && b[p] == 0xFFu) {
        uint32_t m = b[p + 1u], l = (uint32_t)b[p + 2u] << 8 | b[p + 3u];
        const uint8_t *s = b + p + 4u;
        if (l < 2u || p + 2u + l > end) return 0;
        if (m == 0xC3u) {
            if (l != 14u || ((uint32_t)s[1] << 8 | s[2]) != d->h || ((uint32_t)s[3] << 8 | s[4]) * 2u != d->w || s[5] != 2u ||
                s[7] != 0x11u || s[10] != 0x11u) return 0;
            d->bits = s[0];
            sof = d->bits >= 8u && d->bits <= 16u;
        } else if (m == 0xC4u) {
            if (dht || l < 19u || s[0] || !dng_table(d, s + 1, s + 17, l - 19u)) return 0;
            dht = 1u;
        } else if (m == 0xDDu) {
            return 0;
        } else if (m == 0xDAu) {  /* both components on table 0, predictor 1, no point transform */
            d->scan = p + 2u + l;
            return sof && dht && l == 10u && s[0] == 2u && !s[2] && !s[4] && s[5] == 1u && !s[7];
        }
        p += 2u + l;
    }
    return 0;
}

/* 1 = d describes a raw strip this file can read */
static int dng_open(const uint8_t *b, uint32_t sz, dng_t *d) {
    uint32_t ifd[4], n = 1u, found = 0u;
    if (sz < 16u || b[0] != 'I' || b[1] != 'I' || dng_le(b + 2, 2) != 42u) return 0;
    ifd[0] = dng_le(b + 4, 4);
    d->next_off = d->next_at = d->packed = 0u;
    for (uint32_t k = 0u; k < n; k++) {
        uint32_t o = ifd[k], cnt, w = 0u, h = 0u, bpp = 0u, comp = 1u, off = 0u, len = 0u, spp = 1u, len_at = 0u, off_at = 0u;
        uint32_t black = 128u, white = 16254u;
        if (o > sz - 2u || (cnt = dng_le(b + o, 2)) * 12u > sz - 2u - o) return 0;
        for (uint32_t i = 0; i < cnt; i++) {
            const uint8_t *e = b + o + 2u + i * 12u;
            uint32_t tag = dng_le(e, 2), num = dng_le(e + 4, 4), v = dng_le(e + 8, dng_le(e + 2, 2) == 3u ? 2u : 4u);
            if (tag == 256u) w = v;
            else if (tag == 257u) h = v;
            else if (tag == 258u) bpp = v;
            else if (tag == 259u) comp = v;
            else if (tag == 277u) spp = v;
            else if (tag == 273u && num == 1u) { off = v; off_at = (uint32_t)(e + 8 - b); }
            else if (tag == 279u && num == 1u) { len = v; len_at = (uint32_t)(e + 8 - b); }
            else if (tag == 50717u && num == 1u) white = v;
            else if (tag == 50714u && dng_le(e + 2, 2) == 4u && num <= 4u) {   /* the KP: four times the same number */
                if (num == 1u) black = v;
                else if (v <= sz - 16u) black = dng_le(b + v, 4);
            }
            else if (tag == 330u && !k) {
                if (num == 1u) ifd[n++] = v;
                else if (num <= 3u && v <= sz - 4u * num) for (uint32_t j = 0; j < num; j++) ifd[n++] = dng_le(b + v + 4u * j, 4);
            }
        }
        if (!off || off > sz || len > sz - off) continue;
        if (!found && spp == 1u && w && h && w <= 16384u && h <= 16384u && !(w & 1u) &&
            ((comp == 7u && bpp <= 16u) || (comp <= 1u && bpp == 16u && sz - off >= w * h * 2u))) {
            d->w = w; d->h = h; d->bits = 16u; d->off = off; d->len = comp == 7u ? len : w * h * 2u;
            d->len_at = len_at; d->packed = comp == 7u;
            if (white > 65535u || black >= white) { black = 128u; white = 16254u; }
            d->black = black; d->white = white; d->raw_ifd = o;
            found = 1u;
        } else if (found && d->packed && off - (d->off + d->len) < 4096u) {   /* the KP leaves 0..15 bytes between them */
            d->next_off = off; d->next_at = off_at; d->next_len = len; d->next_ifd = o;
        }
    }
    return found && (!d->packed || dng_jpeg(d, b));
}

static void dng_read_start(dng_rd_t *r, const dng_t *d, const uint8_t *b) {
    r->p = b + (d->packed ? d->scan : d->off);
    r->end = b + d->off + d->len;
    r->acc = r->cnt = r->over = r->bad = 0u;
    r->up[0] = r->up[1] = (uint16_t)(1u << (d->bits - 1u));
}

/* Next row of d->w samples; r->bad stays set once the data does not make sense */
static void dng_row(dng_rd_t *r, const dng_t *d, uint16_t *out) {
    if (!d->packed) {
        for (uint32_t x = 0; x < d->w; x++, r->p += 2) out[x] = (uint16_t)(r->p[0] | r->p[1] << 8);
        return;
    }
    const uint8_t *p = r->p, *end = r->end;
    const uint32_t *lut = d->lut;
    uint32_t acc = r->acc, cnt = r->cnt, over = r->over, bad = 0u, pred[2] = { r->up[0], r->up[1] };
    for (uint32_t x = 0; x < d->w; x++) {
        if (cnt <= 16u && end - p > 2 && p[0] != 0xFFu && p[1] != 0xFFu) {   /* the usual case: two plain bytes */
            acc |= ((uint32_t)p[0] << 8 | p[1]) << (16u - cnt);
            cnt += 16u;
            p += 2;
        }
        while (cnt < DNG_LUT_BITS) {
            uint32_t v = p < end ? *p : 0xFFu;
            if (v != 0xFFu) p++;
            else if (p + 1 < end && !p[1]) p += 2;  /* FF 00 is a data byte FF */
            else { v = 0u; over += 8u; }            /* a marker or the end of the strip: zeros */
            acc |= v << (24u - cnt);
            cnt += 8u;
        }
        uint32_t e = lut[acc >> (32u - DNG_LUT_BITS)], n = e & 0xFFu;
        int32_t diff;
        if ((e & 0xFF00u) == 0xFF00u) {
            diff = (int32_t)e >> 16;
        } else {
            uint32_t s = e >> 8 & 0xFFu;
            bad |= !n;
            acc <<= n; cnt -= n;
            while (cnt < s) {
                uint32_t v = p < end ? *p : 0xFFu;
                if (v != 0xFFu) p++;
                else if (p + 1 < end && !p[1]) p += 2;
                else { v = 0u; over += 8u; }
                acc |= v << (24u - cnt);
                cnt += 8u;
            }
            diff = s ? dng_extend(acc >> (32u - s), s) : 0;
            n = s;
        }
        acc <<= n; cnt -= n;
        pred[x & 1u] = (pred[x & 1u] + (uint32_t)diff) & 0xFFFFu;
        out[x] = (uint16_t)pred[x & 1u];
    }
    r->up[0] = out[0]; r->up[1] = out[1];
    r->p = p; r->acc = acc; r->cnt = cnt; r->over = over;
    r->bad |= bad | (over > cnt);  /* made-up bits were used */
}

/* Packed strip into out: the source's JPEG headers first */
static void dng_write_start(dng_wr_t *w, const dng_t *d, const uint8_t *b, uint8_t *out, uint32_t room) {
    uint32_t n = d->scan - d->off;
    w->start = w->p = out; w->end = out + room;
    w->acc = w->cnt = 0u; w->bad = room < n;
    if (!w->bad) for (uint32_t i = 0; i < n; i++) *w->p++ = b[d->off + i];
    w->up[0] = w->up[1] = (uint16_t)(1u << (d->bits - 1u));
}

/* The same for 16-bit samples, whose differences need two classes more than the KP's table has */
static void dng_write_start16(dng_wr_t *w, dng_t *d, uint8_t *out, uint32_t room) {
    static const uint8_t cnt[16] = {0, 2, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0};   /* the KP's, with a longer end */
    static const uint8_t sym[17] = {8, 9, 7, 5, 6, 4, 3, 2, 1, 0, 10, 11, 12, 13, 14, 15, 16};
    const uint32_t n = d->w >> 1;
    const uint8_t sof[] = {0xFF, 0xD8, 0xFF, 0xC3, 0, 14, 16, (uint8_t)(d->h >> 8), (uint8_t)d->h, (uint8_t)(n >> 8), (uint8_t)n,
                           2, 0, 0x11, 0, 1, 0x11, 0, 0xFF, 0xC4, 0, 36, 0};
    static const uint8_t sos[] = {0xFF, 0xDA, 0, 10, 2, 0, 0, 1, 0, 1, 0, 0};
    uint8_t *p = out;
    w->start = out; w->end = out + room;
    w->acc = w->cnt = 0u; w->bad = room < 128u;
    if (!w->bad) {
        for (uint32_t i = 0; i < sizeof(sof); i++) *p++ = sof[i];
        for (uint32_t i = 0; i < 16u; i++) *p++ = cnt[i];
        for (uint32_t i = 0; i < 17u; i++) *p++ = sym[i];
        for (uint32_t i = 0; i < sizeof(sos); i++) *p++ = sos[i];
    }
    for (uint32_t len = 1u, code = 0u, k = 0u; len <= 16u; len++, code <<= 1)
        for (uint32_t i = cnt[len - 1u]; i; i--) d->code[sym[k++]] = len << 16 | code++;
    w->p = p;
    w->up[0] = w->up[1] = 32768u;
}

static void dng_put_row(dng_wr_t *w, const dng_t *d, const uint16_t *in) {
    uint8_t *p = w->p;
    uint32_t acc = w->acc, cnt = w->cnt, pred[2] = { w->up[0], w->up[1] };  /* acc: cnt < 8 bits waiting at the bottom */
    if (w->bad || (uint32_t)(w->end - p) < d->w * 8u) { w->bad = 1u; return; }  /* <= 30 bits a sample, stuffed */
    for (uint32_t x = 0; x < d->w; x++) {
        int32_t diff = (int16_t)(in[x] - pred[x & 1u]);
        uint32_t mag = (uint32_t)(diff < 0 ? -diff : diff), s = mag ? 32u - (uint32_t)__builtin_clz(mag) : 0u;
        uint32_t c = s < 17u ? d->code[s] : 0u;
        pred[x & 1u] = in[x];
        if (!c) { w->bad = 1u; return; }
        acc = acc << (c >> 16) | (c & 0xFFFFu); cnt += c >> 16;                     /* <= 7 + 15 bits */
        while (cnt >= 8u) { cnt -= 8u; uint8_t v = (uint8_t)(acc >> cnt); *p++ = v; if (v == 0xFFu) *p++ = 0u; }
        s &= 15u;                                                                       /* class 16 has no bits of its own */
        acc = acc << s | ((uint32_t)(diff - (diff < 0)) & ((1u << s) - 1u)); cnt += s;  /* <= 7 + 15 bits */
        while (cnt >= 8u) { cnt -= 8u; uint8_t v = (uint8_t)(acc >> cnt); *p++ = v; if (v == 0xFFu) *p++ = 0u; }
    }
    w->up[0] = in[0]; w->up[1] = in[1];
    w->p = p; w->acc = acc; w->cnt = cnt;
}

/* Last bits and the end marker, padded to 4 bytes: the strip's length, 0 = failed */
static uint32_t dng_write_end(dng_wr_t *w) {
    if (w->bad || w->end - w->p < 8) return 0u;
    if (w->cnt) {
        uint8_t v = (uint8_t)(w->acc << (8u - w->cnt) | ((1u << (8u - w->cnt)) - 1u));
        *w->p++ = v;
        if (v == 0xFFu) *w->p++ = 0u;
    }
    *w->p++ = 0xFFu; *w->p++ = 0xD9u;
    while ((w->p - w->start) & 3) *w->p++ = 0u;
    return (uint32_t)(w->p - w->start);
}

static void dng_put32(uint8_t *p, uint32_t v) { for (uint32_t i = 0; i < 4u; i++) p[i] = (uint8_t)(v >> (8u * i)); }

/* A tag's 12 bytes in the directory at `ifd` (one that dng_open read), 0 = not there */
static uint8_t *dng_find(uint8_t *b, uint32_t ifd, uint32_t tag) {
    for (uint32_t n = dng_le(b + ifd, 2), i = 0; i < n; i++)
        if (dng_le(b + ifd + 2u + 12u * i, 2) == tag) return b + ifd + 2u + 12u * i;
    return 0;
}

/* The one number of such a tag, 0 = not there */
static uint32_t dng_get(uint8_t *b, uint32_t ifd, uint32_t tag) {
    const uint8_t *e = dng_find(b, ifd, tag);
    return e && dng_le(e + 4, 4) == 1u ? dng_le(e + 8, dng_le(e + 2, 2) == 3u ? 2u : 4u) : 0u;
}

/* A new value for a tag that holds one number */
static void dng_tag(uint8_t *b, uint32_t ifd, uint32_t tag, uint32_t v) {
    uint8_t *e = dng_find(b, ifd, tag);
    if (e && dng_le(e + 4, 4) == 1u) { e[2] = 4u; e[3] = 0u; dng_put32(e + 8, v); }
}

/* Header fields for a raw strip of the new length (the file is written as header, new strip, everything after the old one) */
static void dng_patch(uint8_t *b, const dng_t *d, uint32_t len) {
    if (d->len_at) dng_put32(b + d->len_at, len);
    if (d->next_at) dng_put32(b + d->next_at, d->next_off - d->len + len);
}
#endif
