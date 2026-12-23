/*
 * Star Trails: the last N DNG shots of the newest DCIM folder become one picture (INFO picks the way):
 *   Lighten: the brightest value of every pixel, so the stars draw their trails and the ground stays as in one shot.
 *   Average: the mean, as one long exposure behind an ND filter (smooth water, no passers-by), with less noise.
 *
 * Interactive app from the Launcher's Apps tab. Works on the raw values: C:\KPHB\TRAILS\TRnnnn.DNG keeps the header, EXIF,
 * colours and white balance of the first shot of the series, so any raw converter opens it as a KP picture. The big
 * preview (half size) and the thumbnail are made from the result; the 720 x 480 one in the maker notes is still the first shot's.
 * The shots themselves are only read.
 * From five shots on, hot pixels are taken out without a dark frame: the sky moves and they do not, so they stand alone in the
 * darkest value of every pixel over the series.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"
#include "kphb_develop.h"

static const kphb_api_t *api;
#include "kphb_dcim.h"

#define W KPHB_LCD_W
#define H KPHB_LCD_H
#define C_BG   0xFF10141Cu
#define C_BAR  0xFF28405Cu
#define C_TEXT 0xFFF0F0F0u
#define C_DIM  0xFF98A4B4u
#define C_WARN 0xFFF0D050u
#define HOT_SHOTS 5u
#define HOT_MIN 200      /* of 16126 steps above the neighbours */
#define MAX_DNG (64u * 1024u * 1024u)

static uint32_t *fb;
static char status[96];
static dcim_t dcim;
static uint32_t count;           /* how many of the last shots */
static int main_on, average;

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) fb[j * (int)W + i] = c;
}

static void text(int x, int y, const char *s, uint32_t c, int sc) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        const unsigned char *g = g_font8x16[(ch < 32u || ch > 126u ? '?' : ch) - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc, y + r * sc, sc, sc, c);
    }
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_u(char *p, uint32_t v) {   /* the processor has no divide instruction */
    static const uint32_t ten[] = {1000000000u, 100000000u, 10000000u, 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u};
    char *start = p;
    for (uint32_t i = 0; i < 10u; i++) {
        char c = '0';
        while (v >= ten[i]) v -= ten[i], c++;
        if (c != '0' || p != start || i == 9u) *p++ = c;
    }
    *p = 0;
    return p;
}

static void draw(void) {
    char line[96], *p;
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "Star Trails (DNG blend)", C_TEXT, 2);
    if (dcim.n >= 2u) {
        p = put_s(line, "< Last "); p = put_u(p, count); p = put_s(p, " shots >  "); put_s(p, average ? "Average" : "Lighten");
        text(20, 90, line, C_TEXT, 2);
        dcim_path(&dcim, dcim.n - count, line);
        text(20, 140, line, C_DIM, 2);
        dcim_path(&dcim, dcim.n - 1u, line);
        text(20, 180, line, C_DIM, 2);
        text(20, 250, "Same camera settings in all of them. OK makes a new file,", C_DIM, 1);
        text(20, 270, "the shots stay as they are. Keep the battery charged.", C_DIM, 1);
    } else {
        text(20, 90, "Needs two or more DNG pictures", C_TEXT, 2);
        text(20, 130, "in the newest DCIM folder.", C_TEXT, 2);
    }
    text(20, H - 80, status, C_WARN, 2);
    text(20, H - 30, "LEFT/RIGHT 1  UP/DOWN 10  INFO lighten/average  OK start (hold MENU: stop)  ERASE/MENU back", C_DIM, 1);
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
}

static int leave(void) {   /* power switch off: the paused camera has to run to turn off */
    return api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_MENU) || (main_on && !api->key_is_down(KPHB_KEY_MAIN));
}

static uint8_t *load(uint32_t i, uint32_t *sz) {
    char path[40];
    uint32_t h = 0;
    uint8_t *b = 0;
    dcim_path(&dcim, i, path);
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    if (api->file_size(h, sz) && *sz && *sz <= MAX_DNG) b = (uint8_t *)api->alloc(*sz);
    if (b && !api->file_read(h, b, *sz)) { api->free(b); b = 0; }
    api->file_close(h);
    return b;
}

static int save(const uint8_t *head, const dng_t *d, const uint8_t *strip, uint32_t len, const uint8_t *tail, uint32_t tail_len,
                char *path) {
    uint32_t h = 0, no = 1;
    api->file_mkdir("C:\\KPHB\\TRAILS");
    for (; no < 10000u; no++) {
        char *p = put_s(path, "C:\\KPHB\\TRAILS\\TR");
        for (uint32_t div = 1000u; div > no && div > 1u; div = div == 1000u ? 100u : div == 100u ? 10u : 1u) *p++ = '0';
        put_s(put_u(p, no), ".DNG");
        if (!api->file_open(path, KPHB_O_RDONLY, &h)) break;
        api->file_close(h);
    }
    if (no == 10000u || !api->file_open(path, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, head, d->off) && api->file_write(h, strip, len) && (!tail_len || api->file_write(h, tail, tail_len));
    api->file_close(h);
    if (!ok) api->file_delete(path);   /* our own new file, cut short */
    return ok;
}

/* 2^32 / n, rounded up: (sum * it) >> 32 is the mean for sums below 2^24 */
static uint32_t reciprocal(uint32_t n) {
    uint32_t q = 0, r = 0;
    for (uint32_t i = 0; i < 33u; i++) {   /* long division: the processor has no divide instruction */
        r = r << 1 | (i == 0u);
        q <<= 1;
        if (r >= n) { r -= n; q |= 1u; }
    }
    return r ? q + 1u : q;
}

/* Row y of the picture: hot pixels get the mean of the two next ones of their colour. How many. */
static uint32_t cool_row(const uint16_t *low, uint32_t w, uint32_t h, uint32_t y, uint16_t *out) {
    const int32_t p = (int32_t)w;
    uint32_t n = 0;
    if (y < 3u || y + 3u >= h) return 0u;
    for (uint32_t x = 3; x + 3u < w; x++) {
        const uint16_t *c = low + y * w + x;
        int32_t v = c[0] - HOT_MIN;
        if (v <= c[-2] || v <= c[2] || v <= c[-2 * p] || v <= c[2 * p]) continue;
        int32_t e = c[-2] > c[2] ? c[-2] : c[2], a = c[-1] - c[-3], b = c[1] - c[3], u = c[-p] - c[-3 * p], d = c[p] - c[3 * p];
        e = (c[0] - e) >> 3;
        /* a star that hardly moves (near the pole) or a lamp also lights the pixels beside it */
        if (a > e || b > e || u > e || d > e) continue;
        out[x] = (uint16_t)((out[x - 2u] + out[x + 2u] + 1u) >> 1);
        n++;
    }
    return n;
}

static void darkest(uint16_t *low, const uint16_t *row, uint32_t w) {
    for (uint32_t x = 0; x < w; x++) if (row[x] < low[x]) low[x] = row[x];
}

/* Rows 0..rows-1 of a shot added to the sums, or taken out again; the rows that could be read */
static uint32_t add_rows(const dng_t *d, const uint8_t *b, uint32_t rows, int out, uint32_t *sum, uint16_t *row, uint16_t *low) {
    dng_rd_t r;
    dng_read_start(&r, d, b);
    for (uint32_t y = 0; y < rows; y++, sum += d->w) {
        dng_row(&r, d, row);
        if (r.bad || (!out && !(y & 255u) && leave())) return y;
        if (out) for (uint32_t x = 0; x < d->w; x++) sum[x] -= row[x];
        else for (uint32_t x = 0; x < d->w; x++) sum[x] += row[x];
        if (low && !out) darkest(low + y * d->w, row, d->w);
    }
    return rows;
}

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

/* 0 = done, else what went wrong */
static const char *blend(void) {
    const uint32_t first = dcim.n - count;
    const char *err = "Not enough memory";
    uint8_t *b0 = 0, *b = 0, *strip = 0;
    uint16_t *sum = 0, *row = 0, *low = 0;
    uint32_t hot = 0;
    view_t *view = 0;
    uint32_t *tot = 0;     /* average: the sums; `sum` is the picture in lighten mode */
    uint32_t sz0 = 0, sz = 0, done = 0, skipped = 0, t0 = api->ticks_ms();
    dng_t *d0 = (dng_t *)api->alloc(2u * sizeof(dng_t)), *d = d0 + 1;
    char path[40], *p;
    if (!d0) return err;
    for (uint32_t i = 0; i < count; i++) {
        p = put_s(status, "Shot "); p = put_u(p, i + 1u); p = put_s(p, " of "); p = put_u(p, count);
        draw();
        b = load(first + i, &sz);
        dng_t *cur = i ? d : d0;
        if (!b || !dng_open(b, sz, cur) || !cur->packed) {
            if (!i) { err = "Cannot read the first shot"; goto out; }
        } else if (i && (d->w != d0->w || d->h != d0->h || d->bits != d0->bits)) {
            err = "The shots differ in size"; goto out;
        } else {
            dng_rd_t r;
            if (!i) {
                uint32_t n = d0->w * d0->h;
                if (average) tot = (uint32_t *)api->alloc(n * 4u);
                else sum = (uint16_t *)api->alloc(n * 2u);
                row = (uint16_t *)api->alloc(d0->w * 2u);
                if (!(average ? (void *)tot : (void *)sum) || !row) goto out;
                for (uint32_t k = 0; average && k < n; k++) tot[k] = 0u;
                if (count >= HOT_SHOTS) low = (uint16_t *)api->alloc(n * 2u);   /* without it the hot pixels stay */
                for (uint32_t k = 0; low && k < n; k++) low[k] = 0xFFFFu;
            }
            if (average) {
                uint32_t got = add_rows(cur, b, d0->h, 0, tot, row, low);
                if (got < d0->h && leave()) { err = "Stopped"; goto out; }
                if (got < d0->h && !i) { err = "Cannot read the first shot"; goto out; }
                if (got < d0->h) add_rows(cur, b, got, 1, tot, row, 0);   /* a torn shot must not darken the lower part */
                done += got == d0->h;
                r.bad = 0u;
            } else {
            dng_read_start(&r, cur, b);
            /* the brightest rows of a shot that turns out torn stay in: they are real pixels up to the tear */
            for (uint32_t y = 0; y < d0->h; y++) {
                uint16_t *s = sum + y * d0->w;
                dng_row(&r, cur, i ? row : s);
                if (r.bad) break;
                for (uint32_t x = 0; i && x < d0->w; x++) if (row[x] > s[x]) s[x] = row[x];
                if (low) darkest(low + y * d0->w, i ? row : s, d0->w);
                if (!(y & 255u) && leave()) { err = "Stopped"; goto out; }
            }
            if (r.bad && !i) { err = "Cannot read the first shot"; goto out; }
            done += !r.bad;
            }
        }
        skipped = i + 1u - done;
        if (!i) { b0 = b; sz0 = sz; }
        else if (b) api->free(b);
        b = 0;
    }
    put_s(status, "Writing...");
    draw();
    {
        uint32_t scale = reciprocal(done);
        /* brighter pixels and more detail than one shot: up to 16 bits a sample, the noise of one shot is about 9 */
        uint32_t room = d0->w * d0->h * 2u + d0->w * 8u + 1024u, len, rest = d0->off + d0->len;
        dng_wr_t o;
        strip = (uint8_t *)api->alloc(room);
        if (!strip) goto out;
        dng_write_start(&o, d0, b0, strip, room);
        view = view_start(d0, b0, sz0);
        for (uint32_t y = 0; y < d0->h; y++) {
            const uint32_t *s = tot + y * d0->w;
            for (uint32_t x = 0; average && x < d0->w; x++)
                row[x] = done == 1u ? (uint16_t)s[x] : (uint16_t)((uint64_t)(s[x] + (done >> 1)) * scale >> 32);
            uint16_t *line = average ? row : sum + y * d0->w;
            if (low && done >= HOT_SHOTS) hot += cool_row(low, d0->w, d0->h, y, line);
            dng_put_row(&o, d0, line);
            if (view) view_row(view, d0, y, line);
        }
        len = dng_write_end(&o);
        if (!len) { err = "Cannot pack the picture"; goto out; }
        dng_patch(b0, d0, len);
        const uint8_t *tail = b0 + rest;
        uint32_t tail_len = sz0 - rest, made = view ? jpg_end(&view->jpg) : 0u;
        if (made) {
            dng_put32(b0 + d0->next_at, d0->off + len);
            dng_tag(b0, d0->next_ifd, 256u, view->dev.w);
            dng_tag(b0, d0->next_ifd, 257u, view->dev.h);
            dng_tag(b0, d0->next_ifd, 278u, view->dev.h);
            dng_tag(b0, d0->next_ifd, 279u, made);
            tail = view->out;
            tail_len = made;
        }
        if (!save(b0, d0, strip, len, tail, tail_len, path)) { err = "Cannot write (card full?)"; goto out; }
    }
    p = put_s(status, "Saved "); p = put_s(p, path + 15); p = put_s(p, " of "); p = put_u(p, done); p = put_s(p, " shots");
    if (skipped) { p = put_s(p, ", unread: "); p = put_u(p, skipped); }
    if (hot) { p = put_s(p, ", hot pixels: "); put_u(p, hot); }
    api->printf("[TRAILS] saved %s %s %ux%u shots=%u unread=%u hot=%u %u ms\n", path, average ? "average" : "lighten", d0->w, d0->h, done, skipped, hot,
                api->ticks_ms() - t0);
    err = 0;
out:
    if (view) {
        api->free(view->upper);
        api->free(view->rows);
        api->free(view->out);
        api->free(view);
    }
    if (strip) api->free(strip);
    if (row) api->free(row);
    if (sum) api->free(sum);
    if (low) api->free(low);
    if (tot) api->free(tot);
    if (b) api->free(b);
    if (b0 && b0 != b) api->free(b0);
    api->free(d0);
    return err;
}

static void wait_release(void) {
    static const uint8_t keys[] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_ERASE, KPHB_KEY_MENU};
    for (int t = 0; t < 150; t++) {
        int any = 0;
        for (uint32_t i = 0; i < sizeof(keys); i++) any |= api->key_is_down(keys[i]) != 0u;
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
    main_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    status[0] = 0;
    dcim_scan(&dcim);
    count = dcim.n;
    api->printf("[TRAILS] open, %u DNG in %s\n", dcim.n, dcim.dir);
    draw();
    wait_release();

    static const uint8_t nav[6] = {KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_OK, KPHB_KEY_INFO};
    static const int8_t step[4] = {-1, 1, 10, -10};
    uint32_t prev = 63u;
    while (!leave()) {
        uint32_t now = 0;
        for (uint32_t k = 0; k < 6u; k++) now |= (api->key_is_down(nav[k]) ? 1u : 0u) << k;
        uint32_t hit = now & ~prev;
        prev = now;
        for (uint32_t k = 0; k < 4u; k++)
            if (hit >> k & 1u) {
                int32_t v = (int32_t)count + step[k];
                count = (uint32_t)(v > (int32_t)dcim.n ? (int32_t)dcim.n : v);
                if (v < 2) count = dcim.n < 2u ? dcim.n : 2u;
            }
        if (hit & 32u) average ^= 1;
        if ((hit & 16u) && count >= 2u) {
            const char *err = blend();
            if (err) {
                put_s(status, err);
                api->printf("[TRAILS] %s\n", err);
            }
            draw();
            wait_release();
            prev = 63u;
        } else if (hit) {
            draw();
        }
        api->sleep_ms(15);
    }

    api->osd_set_fb(ofb, ow, oh, op);
    wait_release();
    api->free(fb);
    api->printf("[TRAILS] close\n");
    api->exit_task();
}
