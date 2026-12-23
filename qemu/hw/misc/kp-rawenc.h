/*
 * The KP's RAW coding, the entropy-coded data of a DNG or PEF: each sample minus the one two to the left (the same colour of
 * the bayer pattern), as a Huffman-coded difference class and the difference's bits, as in lossless JPEG.
 * DNG (lossless JPEG with predictor 1): the first two samples of a row are predicted from the row above, FF is followed by 00.
 * PEF: they are predicted from the row two above (the same colour), no stuffing.
 * Only the C library, so that tests/test_raw_codec.py builds it for the host and codes real files again.
 */
#ifndef HW_MISC_KP_RAWENC_H
#define HW_MISC_KP_RAWENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KP_RAWENC_SLACK 32   /* bytes that the output buffer holds past the limit */

typedef struct KpRawEnc {
    unsigned w, h, bits;     /* bits per sample; each comes in 16 bits, little-endian */
    unsigned init;           /* the prediction before the first row */
    bool jpeg;               /* DNG */
    uint16_t code[15];       /* per difference class: the code, right-aligned, and its length */
    uint8_t len[15];
} KpRawEnc;

/* Bytes written to out; more than `limit` when it did not fit. */
static inline size_t kp_rawenc(const KpRawEnc *e, const uint8_t *px, uint8_t *out, size_t limit)
{
    int up[2][2] = { { e->init, e->init }, { e->init, e->init } }, mask = (1 << e->bits) - 1;
    uint64_t acc = 0;
    unsigned n = 0;
    size_t at = 0;

    for (unsigned y = 0; y < e->h; y++) {
        int *first = up[e->jpeg ? 0 : y & 1], pred[2] = { first[0], first[1] };

        for (unsigned x = 0; x < e->w; x++, px += 2) {
            int v = (px[0] | px[1] << 8) & mask, diff = v - pred[x & 1];
            unsigned mag = diff < 0 ? -diff : diff, class = mag ? 32 - __builtin_clz(mag) : 0;

            pred[x & 1] = v;
            if (x < 2) {
                first[x] = v;
            }
            acc = (acc << e->len[class] | e->code[class]) << class | ((diff - (diff < 0)) & ((1u << class) - 1));
            n += e->len[class] + class;
            for (; n >= 8; n -= 8) {
                uint8_t b = acc >> (n - 8);

                if (at > limit) {
                    return at;
                }
                out[at++] = b;
                if (b == 0xFF && e->jpeg) {
                    out[at++] = 0;
                }
            }
        }
    }
    if (n) {   /* the last byte is filled up with ones */
        uint8_t b = acc << (8 - n) | 0xFF >> n;

        out[at++] = b;
        if (b == 0xFF && e->jpeg) {
            out[at++] = 0;
        }
    }
    return at;
}

#endif
