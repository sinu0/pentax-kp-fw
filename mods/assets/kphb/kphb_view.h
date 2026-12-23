#ifndef KPHB_VIEW_H
#define KPHB_VIEW_H
/* For apps that write a DNG from another one. Include it after `static const kphb_api_t *api;`. */
#include "kphb_develop.h"

/* The preview and the thumbnail inside the DNG, from the rows of the result as they go by */
#define THUMB_W 160u
#define THUMB_H 120u
typedef struct { dev_t dev; jpg_t jpg; uint16_t *upper; uint8_t *rows, *out, *thumb; uint32_t step, ty; } view_t;

/* 0 = the file has no preview behind the raw data, or no memory: it stays as it is */
static view_t *view_start(const dng_t *d, uint8_t *b, uint32_t sz) {
    if (!d->next_off || d->next_off + d->next_len != sz) return 0;
    view_t *v = (view_t *)api->alloc(sizeof(view_t));
    if (!v) return 0;
    dev_start(&v->dev, d, b, sz);
    const uint32_t w = v->dev.w, room = w * v->dev.h + 8192u;
    v->upper = (uint16_t *)api->alloc(d->w * 2u);
    v->rows = (uint8_t *)api->alloc(w * 48u);
    v->out = (uint8_t *)api->alloc(room);
    if (!v->upper || !v->rows || !v->out) {
        if (v->upper) api->free(v->upper);
        if (v->rows) api->free(v->rows);
        if (v->out) api->free(v->out);
        api->free(v);
        return 0;
    }
    jpg_start(&v->jpg, v->out, room, w, v->dev.h, 88u);
    /* the KP's thumbnail: 160 x 120 plain RGB in the first directory, the picture between black bars */
    uint32_t dir = dng_le(b + 4, 4), at = dng_get(b, dir, 273u);
    int plain = dng_get(b, dir, 256u) == THUMB_W && dng_get(b, dir, 257u) == THUMB_H && dng_get(b, dir, 279u) == THUMB_W * THUMB_H * 3u &&
                at < d->off && d->off - at >= THUMB_W * THUMB_H * 3u;
    v->thumb = plain && w >= THUMB_W ? b + at : 0;
    for (v->step = 0u; v->thumb && (v->step + 1u) * THUMB_W <= w; v->step++) {}
    for (uint32_t i = 0; v->thumb && i < THUMB_W * THUMB_H * 3u; i++) v->thumb[i] = 0u;
    v->ty = 0u;
    return v;
}

static void view_row(view_t *v, const dng_t *d, uint32_t y, const uint16_t *row) {
    const uint32_t w = v->dev.w;
    if (y < v->dev.y0 || (y - v->dev.y0) >> 1 >= v->dev.h) return;
    if (!((y - v->dev.y0) & 1u)) {
        for (uint32_t x = 0; x < d->w; x++) v->upper[x] = row[x];
        return;
    }
    const uint32_t n = (y - v->dev.y0) >> 1;
    uint8_t *rgb = v->rows + (n & 15u) * w * 3u;
    dev_row(&v->dev, v->upper, row, rgb);
    if ((n & 15u) == 15u || n + 1u == v->dev.h) jpg_rows(&v->jpg, v->rows, w * 3u);
    if (v->thumb && n == v->ty * v->step + (v->step >> 1)) {   /* every step-th pixel: good enough for a thumbnail */
        uint32_t tall = 0u;
        while (tall < THUMB_H && tall * v->step + (v->step >> 1) < v->dev.h) tall++;
        uint8_t *to = v->thumb + ((THUMB_H - tall) / 2u + v->ty) * THUMB_W * 3u;
        for (uint32_t x = 0; x < THUMB_W; x++) for (uint32_t c = 0; c < 3u; c++) to[3u * x + c] = rgb[3u * (x * v->step + (v->step >> 1)) + c];
        if (++v->ty == tall) v->thumb = 0;
    }
}

/* After the last row: the header points at the new preview, which follows the raw strip of `len` bytes. Call it after dng_patch.
 * 0 = the file keeps its old preview (*tail unchanged). */
static int view_end(view_t *v, const dng_t *d, uint8_t *b, uint32_t len, const uint8_t **tail, uint32_t *tail_len) {
    uint32_t made = v ? jpg_end(&v->jpg) : 0u;
    if (!made) return 0;
    dng_put32(b + d->next_at, d->off + len);
    dng_tag(b, d->next_ifd, 256u, v->dev.w);
    dng_tag(b, d->next_ifd, 257u, v->dev.h);
    dng_tag(b, d->next_ifd, 278u, v->dev.h);
    dng_tag(b, d->next_ifd, 279u, made);
    *tail = v->out;
    *tail_len = made;
    return 1;
}

static void view_free(view_t *v) {
    if (!v) return;
    api->free(v->upper);
    api->free(v->rows);
    api->free(v->out);
    api->free(v);
}
#endif
