/*
 * RELC decoder, a faithful port of `decompress` in tools/pfw.py: blocks of [u16 BE length][copy map u16 BE + tokens]
 * [u16 0], a 0xE000 block = 0x6000 raw bytes, length 0 = end. Plain C (no QEMU headers) so a host test can build it.
 */
#ifndef KP_RELC_STANDALONE
#include "qemu/osdep.h"
#endif
#include <stdlib.h>
#include <string.h>
#include "kp-relc.h"

#define STORED_BLOCK 0xE000
#define STORED_LEN 0x6000

typedef struct { uint8_t *p; size_t n, cap; } Buf;

static int put(Buf *b, const uint8_t *s, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 1 << 20);
        while (cap < b->n + n) {
            cap *= 2;
        }
        uint8_t *p = realloc(b->p, cap);
        if (!p) {
            return -1;
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    return 0;
}

int kp_relc_decode(const uint8_t *d, size_t n, uint8_t **out, size_t *outlen, const char **err)
{
    Buf o = { 0 };
    size_t pos = 0;
    const char *e = "out of memory";

#define NEED(k) do { if (pos + (k) > n) { e = "stream ends early"; goto fail; } } while (0)
    for (;;) {
        NEED(2);
        unsigned blen = d[pos] << 8 | d[pos + 1];
        pos += 2;
        if (blen == 0) {
            if (!o.p && put(&o, d, 0)) {
                goto fail;
            }
            *out = o.p;
            *outlen = o.n;
            return 0;
        }
        if (blen == STORED_BLOCK) {
            size_t k = pos + STORED_LEN <= n ? STORED_LEN : (pos < n ? n - pos : 0); /* Python slices: short data is kept */
            if (put(&o, d + pos, k)) {
                goto fail;
            }
            pos += STORED_LEN;
            continue;
        }
        if (blen > 0x8000) {
            e = "unsupported block length";
            goto fail;
        }
        size_t end = pos + blen - 2;
        unsigned mask = 0, cmap = 0;
        while (pos < end) {
            if (mask == 0) {
                NEED(2);
                cmap = d[pos] << 8 | d[pos + 1];
                pos += 2;
                mask = 0x8000;
                continue;
            }
            if (cmap & mask) {
                NEED(2);
                unsigned s0 = d[pos], s1 = d[pos + 1], length = (s0 & 7) + 3;
                pos += 2;
                if (length == 10) { /* extended length: add bytes until one != 0xFF */
                    for (;;) {
                        NEED(1);
                        unsigned b = d[pos++];
                        length += b;
                        if (b != 0xFF) {
                            break;
                        }
                    }
                }
                size_t off = ((s0 & 0xF8) << 5) | s1;
                if (off == 0 || off > o.n) {
                    e = "bad back-reference";
                    goto fail;
                }
                for (unsigned i = 0; i < length; i++) { /* byte-wise: overlapping copies are intended */
                    uint8_t c = o.p[o.n - off]; /* read before put(): it may move the buffer */
                    if (put(&o, &c, 1)) {
                        goto fail;
                    }
                }
            } else {
                NEED(1);
                if (put(&o, d + pos, 1)) {
                    goto fail;
                }
                pos++;
            }
            mask >>= 1;
        }
        NEED(2);
        if (d[pos] || d[pos + 1]) {
            e = "missing block trailer";
            goto fail;
        }
        pos += 2;
    }
fail:
    free(o.p);
    *err = e;
    return -1;
}
