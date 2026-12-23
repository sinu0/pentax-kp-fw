/*
 * Star Trails: the last N DNG shots of the newest DCIM folder become one picture (INFO picks the way):
 *   Lighten: the brightest value of every pixel, so the stars draw their trails and the ground stays as in one shot.
 *   Comet: Lighten, but what older shots left fades, so every star ends its trail in a bright head. For even spacing.
 *   Average: the mean, as one long exposure behind an ND filter (smooth water, no passers-by), with less noise.
 *   HDR: a bracket or a burst of 2..8 shots, also hand-held, into one 16-bit picture (kphb_hdr.h, kphb_align.h): highlights
 *   from the short ones, clean shadows from the long ones or from many.
 *
 *   Focus stack: every part from the shot that is sharpest there (kphb_focus.h), for the series of Fine Focus and Stack.
 *
 *   Star stack: the mean with the sky held still (kphb_stars.h): round stars and less noise without a tracker. The ground
 *   blurs. A shot without stars that fit the first one (clouds) is left out.
 *
 * Interactive app from the Launcher's Apps tab. Works on the raw values: C:\KPHB\TRAILS\TRnnnn.DNG keeps the header, EXIF,
 * colours and white balance of the first shot of the series, so any raw converter opens it as a KP picture. The big
 * preview (half size) and the thumbnail are made from the result; the 720 x 480 one in the maker notes is still the first shot's.
 * The shots themselves are only read.
 * From five shots on, hot pixels are taken out without a dark frame: the sky moves and they do not, so they stand alone in the
 * darkest value of every pixel over the series. Star stack does it before it moves a shot, with the shots up to that one.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"
#include "kphb_dng.h"

static const kphb_api_t *api;
#include "kphb_dcim.h"
#include "kphb_view.h"
#include "kphb_hdr.h"
#include "kphb_focus.h"
#include "kphb_stars.h"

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
static int main_on;
enum { LIGHTEN, COMET, AVERAGE, HDR, FOCUS, STACK };
static uint32_t way;
static const char *const way_name[] = {"Lighten", "Comet", "Average", "HDR / low noise", "Focus stack", "Star stack"};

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
    text(16, 8, "Trails, ND, HDR, Focus", C_TEXT, 2);
    if (dcim.n >= 2u) {
        p = put_s(line, "< Last "); p = put_u(p, count); p = put_s(p, " shots >  "); put_s(p, way_name[way]);
        text(20, 90, line, C_TEXT, 2);
        dcim_path(&dcim, dcim.n - count, line);
        text(20, 140, line, C_DIM, 2);
        dcim_path(&dcim, dcim.n - 1u, line);
        text(20, 180, line, C_DIM, 2);
        text(20, 250, way == HDR ? "A bracket or a burst, the best shot first; hand-held works too. New file,"
                    : way == FOCUS ? "The frames of a focus stack, in their order. OK makes a new file,"
                    : way == STACK ? "Night sky from a tripod: round stars and less noise. The ground blurs;"
                                   : "Same camera settings in all of them. OK makes a new file,", C_DIM, 1);
        text(20, 270, way == STACK ? "Average keeps it sharp. The first shot needs clear stars. OK makes a new file."
                                   : "the shots stay as they are. Keep the battery charged.", C_DIM, 1);
    } else {
        text(20, 90, "Needs two or more DNG pictures", C_TEXT, 2);
        text(20, 130, "in the newest DCIM folder.", C_TEXT, 2);
    }
    text(20, H - 80, status, C_WARN, 2);
    text(20, H - 30, "LEFT/RIGHT 1  UP/DOWN 10  INFO way  OK start (hold MENU: stop)  ERASE/MENU back", C_DIM, 1);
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

/* The packed picture and the first shot's header and preview (a new one, when there is one) to the card. 0 = done */
static const char *finish(dng_wr_t *o, const dng_t *d0, uint8_t *b0, uint32_t sz0, view_t *view, char *path) {
    uint32_t len = dng_write_end(o), rest = d0->off + d0->len, tail_len = sz0 - rest;
    const uint8_t *tail = b0 + rest;
    if (!len) return "Cannot pack the picture";
    dng_patch(b0, d0, len);
    view_end(view, d0, b0, len, &tail, &tail_len);
    return save(b0, d0, o->start, len, tail, tail_len, path) ? 0 : "Cannot write (card full?)";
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

/* From red (the first shot) over green to blue (the last), as 0xFFBBGGRR; pos 0..1024 */
static uint32_t map_color(uint32_t pos) {
    const uint32_t up = pos & 255u, down = 255u - up;
    return pos < 256u ? 0xFF0000FFu | up << 8 : pos < 512u ? 0xFF00FF00u | down : pos < 768u ? 0xFF00FF00u | up << 16
         : pos < 1024u ? 0xFFFF0000u | down << 8 : 0xFFFF0000u;
}

/* Which shot every part of a focus stack comes from, until a key is pressed. Grey: no shot has fine detail there, so it is
 * plain, or none of them was focused on it. */
static void focus_map(const fs_t *f) {
    static uint32_t used[256];
    const uint32_t each = count > 2u ? reciprocal(count - 1u) >> 22 : 1024u, one = reciprocal(f->w * f->h);
    char line[48], *p;
    uint32_t grey = 0u;
    for (uint32_t i = 0; i < 256u; i++) used[i] = 0u;
    fill(0, 48, W, H - 48, C_BG);
    for (uint32_t y = 0, i = 0; y < f->h; y++)
        for (uint32_t x = 0; x < f->w; x++, i++) {
            const uint32_t s = f->from[i], plain = f->best[i] < FS_CLEAR;
            if (plain) grey++; else used[s]++;
            if (x < 400u && y < 300u) fb[(y + 64u) * W + x + 16u] = plain ? 0xFF404040u : map_color(s * each);
        }
    text(430, 60, "The sharpest shot, % of the area", C_DIM, 1);
    for (uint32_t s = 0; s < count && s < 14u; s++) {   /* shortcut: a longer series is all in the map, not in this list */
        const uint32_t part = (uint32_t)((uint64_t)(used[s] * 100u) * one >> 32);
        fill(430, 84 + 18 * (int)s, 24, 14, map_color(s * each));
        p = put_s(line, "Shot "); p = put_u(p, s + 1u); p = put_s(p, "  "); p = put_u(p, part);
        if (!used[s]) put_s(p, "  not used");
        text(464, 84 + 18 * (int)s, line, C_TEXT, 1);
    }
    fill(430, 340, 24, 14, 0xFF404040u);
    p = put_s(line, "No detail  "); put_u(p, (uint32_t)((uint64_t)(grey * 100u) * one >> 32));
    text(464, 340, line, C_TEXT, 1);
    text(20, H - 80, status, C_WARN, 2);
    text(20, H - 30, "Grey where there is detail in the scene: a focus step is missing there. OK: back", C_DIM, 1);
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
    wait_release();
    while (!leave() && !api->key_is_down(KPHB_KEY_OK) && !api->key_is_down(KPHB_KEY_INFO)) api->sleep_ms(15);
}

/* HDR and Focus stack: both line the shots up first */
static const char *merge(void) {
    const int focus = way == FOCUS;
    static hdr_t h;
    static hdr_look_t look;
    static al_pic_t pics[2];
    static al_move_t move, step;
    static fs_t fs;
    const uint32_t first = dcim.n - count, t0 = api->ticks_ms();
    const char *err = "Not enough memory";
    uint8_t *b0 = 0, *b = 0, *strip = 0, *set = 0;
    uint16_t *img = 0, *room = 0, *line = 0, *base = 0;   /* base: the focus stack so far */
    uint32_t *maps = 0, *blocks = 0;
    int32_t *sum = 0;
    view_t *view = 0;
    uint32_t sz0 = 0, sz = 0, done = 0, w = 0, rows = 0;
    dng_t *d0 = (dng_t *)api->alloc(2u * sizeof(dng_t)), *d = d0 + 1;
    char path[40], *p;
    if (!d0) return err;
    hdr_start(&h);
    for (uint32_t i = 0; i < count; i++) {
        p = put_s(status, "Shot "); p = put_u(p, i + 1u); p = put_s(p, " of "); p = put_u(p, count);
        draw();
        b = load(first + i, &sz);
        dng_t *cur = i ? d : d0;
        if (!b || !dng_open(b, sz, cur) || !cur->packed) { err = "Cannot read a shot"; goto out; }
        if (i && (d->w != w || d->h != rows)) { err = "The shots differ in size"; goto out; }
        if (!i) {
            w = d0->w;
            rows = d0->h & ~1u;
            if (rows != d0->h) { err = "Cannot read a shot"; goto out; }
            img = (uint16_t *)api->alloc(w * rows * 2u);
            if (focus) {
                base = (uint16_t *)api->alloc(w * rows * 2u);
                blocks = (uint32_t *)api->alloc(fs_room(w, rows));
            } else {
                sum = (int32_t *)api->alloc(w * rows * 4u);
                set = (uint8_t *)api->alloc(w * rows);
            }
            room = (uint16_t *)api->alloc(2u * al_pic_room(w, rows));
            maps = (uint32_t *)api->alloc(2u * al_map_room(w, rows));
            line = (uint16_t *)api->alloc(w * 2u);
            if (!img || !(focus ? base && blocks : sum && set) || !room || !maps || !line) goto out;
        }
        if (focus && cur->black != d0->black) { err = "The shots differ in ISO"; goto out; }
        dng_rd_t r;
        uint16_t *to = focus && !i ? base : img;
        dng_read_start(&r, cur, b);
        for (uint32_t y = 0; y < rows; y++) {
            const uint32_t at = y * w;
            dng_row(&r, cur, to + at);
            if (r.bad) { err = "Cannot read a shot"; goto out; }
            if (!i && !focus) hdr_first(d0, img + at, sum + at, set + at);
            if (!(y & 255u) && leave()) { err = "Stopped"; goto out; }
        }
        /* HDR: every shot against the first. Focus: against the one before, which is blurred much the same */
        const uint32_t half = al_pic_room(w, rows) / 2u;
        const uint32_t k = focus ? i & 1u : i ? 1u : 0u;
        al_pic_t *pic = pics + k, *ref = pics + (focus ? k ^ 1u : 0u);
        al_pic(pic, room + k * half, to, w, rows, cur->black);
        if (focus) {
            if (!i) {
                move = (al_move_t){0, 0, 0, 0};
                fs_start(&fs, blocks, w, rows);
            } else {
                al_find(&step, ref, pic, 4u * (d->white - d->black), maps);
                al_then(&move, &step);
            }
            fs_detail(&fs, pic, &move);
            const uint32_t n = fs_choose(&fs, i);
            for (uint32_t y = 0; n && y < rows; y++) {
                al_row(&move, img, w, rows, y, line);
                fs_row(&fs, w, y, line, base + y * w);
            }
            if (i) api->printf("[TRAILS] shot %u: %u of %u blocks, moved %d %d, scale %d of 65536\n", i + 1u, n, fs.w * fs.h, move.x >> 15, move.y >> 15, move.scale);
        } else if (i) {
            /* a cell of the shot that burns out first counts: white less black, four times */
            al_find(&move, ref, pic, 4u * (d->white - d->black), maps);
            for (uint32_t y = 0; y < rows; y += 8u) {
                al_row(&move, img, w, rows, y, line);
                hdr_measure(&h, d, line, sum + y * w, set + y * w);
            }
            uint32_t t = hdr_exposure(&h, i);
            if (!t) { err = "Too different: smaller EV steps"; goto out; }
            for (uint32_t y = 0; y < rows; y++) {
                al_row(&move, img, w, rows, y, line);
                hdr_add(&h, i, d, line, sum + y * w, set + y * w);
            }
            api->printf("[TRAILS] shot %u: exposure %u of 1024, moved %d %d\n", i + 1u, t, move.x >> 15, move.y >> 15);
        }
        if (i) {
            api->free(b);
        } else {
            b0 = b;
            sz0 = sz;
        }
        b = 0;
        done++;
    }
    put_s(status, "Writing...");
    draw();
    {
        const uint32_t room = w * rows * 2u + w * 8u + 1024u;
        dng_wr_t o;
        strip = (uint8_t *)api->alloc(room);
        if (!strip) goto out;
        view = view_start(d0, b0, sz0);
        if (focus) {
            dng_write_start(&o, d0, b0, strip, room);
        } else {
            hdr_look_start(&look, &h, d0);
            if (!hdr_tags(d0, b0, sz0, &h)) { err = "Not a KP picture"; goto out; }
            dng_write_start16(&o, d0, strip, room);
        }
        for (uint32_t y = 0; y < rows; y += 2u) {
            uint16_t *a = focus ? base + y * w : img, *c = a + w;
            if (!focus) {
                hdr_row(&h, w, sum + y * w, set + y * w, a);
                hdr_row(&h, w, sum + (y + 1u) * w, set + (y + 1u) * w, c);
            }
            dng_put_row(&o, d0, a);
            dng_put_row(&o, d0, c);
            if (!view) continue;
            if (!focus) hdr_look(&look, w, a, c);
            view_row(view, d0, y, a);
            view_row(view, d0, y + 1u, c);
        }
        err = finish(&o, d0, b0, sz0, view, path);
        if (err) goto out;
    }
    p = put_s(status, "Saved "); p = put_s(p, path + 15); p = put_s(p, " of "); p = put_u(p, done); put_s(p, " shots");
    api->printf("[TRAILS] saved %s %s %ux%u shots=%u %u ms\n", path, focus ? "Focus" : "HDR", w, rows, done, api->ticks_ms() - t0);
    if (focus) focus_map(&fs);
out:
    view_free(view);
    if (strip) api->free(strip);
    if (img) api->free(img);
    if (room) api->free(room);
    if (maps) api->free(maps);
    if (line) api->free(line);
    if (base) api->free(base);
    if (blocks) api->free(blocks);
    if (sum) api->free(sum);
    if (set) api->free(set);
    if (b) api->free(b);
    if (b0 && b0 != b) api->free(b0);
    api->free(d0);
    return err;
}

typedef struct { al_pic_t pic; st_t a[ST_MAX], b[ST_MAX]; st_move_t move, last; uint32_t na, from, hot; } sky_t;

/* Star stack: shot i from its file onto the sums, the sky as in the first shot, whose stars are found with last = 0 and which
 * goes in at the end (last = 1), when the hot pixels are known best. 0 = it does not fit or cannot be read */
static int sky_shot(sky_t *s, const dng_t *d, const uint8_t *b, uint32_t i, int last, uint16_t *img, uint16_t *room, uint16_t *low, uint32_t *sum) {
    const uint32_t w = d->w, h = d->h;
    dng_rd_t r;
    dng_read_start(&r, d, b);
    for (uint32_t y = 0; y < h; y++) {
        dng_row(&r, d, img + y * w);
        if (r.bad || (!(y & 255u) && leave())) return 0;
    }
    for (uint32_t y = 0; !last && y < h; y++) darkest(low + y * w, img + y * w, w);
    s->hot = 0u;
    for (uint32_t y = 0; y < h; y++) s->hot += cool_row(low, w, h, y, img + y * w);
    if (last) {
        for (uint32_t k = 0; k < ST_TERMS; k++) s->move.x[k] = s->move.y[k] = 0;
    } else {
        al_pic(&s->pic, room, img, w, h, d->black);
        const uint32_t n = st_find(i ? s->b : s->a, &s->pic);
        if (!i) {
            s->na = n;
            return n >= ST_FEW;
        }
        for (uint32_t k = 0; k < ST_TERMS; k++) { s->move.x[k] = s->last.x[k]; s->move.y[k] = s->last.y[k]; }
        st_guess(&s->move, s->from, i);
        const uint32_t fit = st_find_move(&s->move, s->a, s->na, s->b, n);
        api->printf("[TRAILS] shot %u: %u stars, %u of %u fit, moved %d %d\n", i + 1u, n, fit, s->na, s->move.x[0] >> 16, s->move.y[0] >> 16);
        if (!fit) return 0;
        for (uint32_t k = 0; k < ST_TERMS; k++) { s->last.x[k] = s->move.x[k]; s->last.y[k] = s->move.y[k]; }
        s->from = i;
    }
    for (uint32_t y = 0; y < h; y++) st_add(&s->move, img, w, h, y, sum + y * w);
    return 1;
}

/* 0 = done, else what went wrong */
static const char *blend(void) {
    const int stack = way == STACK, average = way == AVERAGE || stack;
    static sky_t sky;
    static uint32_t parts[ST_SHOTS + 1u];   /* Star stack: a pixel at the edge is not in every shot */
    /* comet, of 65536: over the whole series about 1/50 of the light is left, whatever the number of shots */
    const uint32_t fade = way == COMET ? reciprocal(count + 4u) >> 14 : 0u;
    const uint32_t first = dcim.n - count;
    const char *err = "Not enough memory";
    uint8_t *b0 = 0, *b = 0, *strip = 0;
    uint16_t *sum = 0, *row = 0, *low = 0, *img = 0, *room = 0;
    uint32_t hot = 0;
    view_t *view = 0;
    uint32_t *tot = 0;     /* average: the sums; `sum` is the picture in lighten mode */
    uint32_t sz0 = 0, sz = 0, done = 0, skipped = 0, t0 = api->ticks_ms();
    uint32_t dark = 0;     /* the raw value of no light */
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
        } else if (i && d->black != d0->black) {
            err = "The shots differ in ISO"; goto out;
        } else {
            dng_rd_t r;
            if (!i) {
                uint32_t n = d0->w * d0->h;
                dark = d0->black;
                if (average) tot = (uint32_t *)api->alloc(n * 4u);
                else sum = (uint16_t *)api->alloc(n * 2u);
                row = (uint16_t *)api->alloc(d0->w * 2u);
                if (!(average ? (void *)tot : (void *)sum) || !row) goto out;
                for (uint32_t k = 0; average && k < n; k++) tot[k] = 0u;
                if (count >= HOT_SHOTS || stack) low = (uint16_t *)api->alloc(n * 2u);   /* without it the hot pixels stay */
                for (uint32_t k = 0; low && k < n; k++) low[k] = 0xFFFFu;
                if (stack) {
                    img = (uint16_t *)api->alloc(n * 2u);
                    room = (uint16_t *)api->alloc(al_pic_room(d0->w, d0->h));
                    if (!low || !img || !room) goto out;
                    for (uint32_t k = 0; k < ST_TERMS; k++) sky.last.x[k] = sky.last.y[k] = 0;
                    sky.from = 0u;
                }
            }
            if (stack) {
                const int fits = sky_shot(&sky, cur, b, i, 0, img, room, low, tot);
                if (!fits && leave()) { err = "Stopped"; goto out; }
                if (!fits && !i) { err = "Too few stars in the first shot"; goto out; }
                done += (uint32_t)fits;
            } else if (average) {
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
                if (!r.bad) dng_row(&r, cur, i ? row : s);
                if (r.bad && (!i || !fade)) break;
                for (uint32_t x = 0; r.bad && x < d0->w; x++) row[x] = 0u;   /* below the tear the older light fades all the same */
                for (uint32_t x = 0; i && fade && x < d0->w; x++) if (s[x] > dark) s[x] = (uint16_t)(s[x] - ((s[x] - dark) * fade >> 16));
                for (uint32_t x = 0; i && x < d0->w; x++) if (row[x] > s[x]) s[x] = row[x];
                if (low && !r.bad) darkest(low + y * d0->w, i ? row : s, d0->w);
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
    if (stack) {
        if (done < 2u) { err = "No shot has the stars of the first"; goto out; }
        if (!sky_shot(&sky, d0, b0, 0u, 1, img, room, low, tot)) { err = "Stopped"; goto out; }
        hot = sky.hot;
        for (uint32_t n = 2u; n <= done; n++) parts[n] = reciprocal(n);
        api->free(img); api->free(room); api->free(low);
        img = room = low = 0;
    }
    {
        uint32_t scale = reciprocal(done);
        /* brighter pixels and more detail than one shot: up to 16 bits a sample, the noise of one shot is about 9 */
        uint32_t room = d0->w * d0->h * 2u + d0->w * 8u + 1024u;
        dng_wr_t o;
        strip = (uint8_t *)api->alloc(room);
        if (!strip) goto out;
        dng_write_start(&o, d0, b0, strip, room);
        view = view_start(d0, b0, sz0);
        for (uint32_t y = 0; y < d0->h; y++) {
            const uint32_t *s = tot + y * d0->w;
            for (uint32_t x = 0; stack && x < d0->w; x++) {
                const uint32_t n = s[x] >> 24, v = s[x] & 0xFFFFFFu;
                row[x] = n == 1u ? (uint16_t)v : (uint16_t)((uint64_t)(v + (n >> 1)) * parts[n] >> 32);
            }
            for (uint32_t x = 0; average && !stack && x < d0->w; x++)
                row[x] = done == 1u ? (uint16_t)s[x] : (uint16_t)((uint64_t)(s[x] + (done >> 1)) * scale >> 32);
            uint16_t *line = average ? row : sum + y * d0->w;
            if (low && done >= HOT_SHOTS) hot += cool_row(low, d0->w, d0->h, y, line);
            dng_put_row(&o, d0, line);
            if (view) view_row(view, d0, y, line);
        }
        err = finish(&o, d0, b0, sz0, view, path);
        if (err) goto out;
    }
    p = put_s(status, "Saved "); p = put_s(p, path + 15); p = put_s(p, " of "); p = put_u(p, done); p = put_s(p, " shots");
    if (skipped) { p = put_s(p, stack ? ", left out: " : ", unread: "); p = put_u(p, skipped); }
    if (hot) { p = put_s(p, ", hot pixels: "); put_u(p, hot); }
    api->printf("[TRAILS] saved %s %s %ux%u shots=%u unread=%u hot=%u %u ms\n", path, way_name[way], d0->w, d0->h, done, skipped, hot,
                api->ticks_ms() - t0);
    err = 0;
out:
    view_free(view);
    if (strip) api->free(strip);
    if (row) api->free(row);
    if (sum) api->free(sum);
    if (low) api->free(low);
    if (img) api->free(img);
    if (room) api->free(room);
    if (tot) api->free(tot);
    if (b) api->free(b);
    if (b0 && b0 != b) api->free(b0);
    api->free(d0);
    return err;
}

/* A focus series was just shot (focstack.c leave_note): its number of shots, once; 0 = no note */
static uint32_t series_note(void) {
    static const char path[] = "C:\\KPHB\\FOCSTACK.LST";
    uint32_t h, sz, n = 0;
    char b[4];
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    if (api->file_size(h, &sz) && sz && sz <= 2u && api->file_read(h, b, sz))
        for (uint32_t i = 0; i < sz && b[i] >= '0' && b[i] <= '9'; i++) n = n * 10u + (uint32_t)(b[i] - '0');
    api->file_close(h);
    api->file_delete(path);
    return n;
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
    const uint32_t series = series_note();
    if (series >= 2u && series <= dcim.n) {
        way = FOCUS;
        count = series;
    }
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
                const uint32_t limit = way == HDR ? HDR_MAX : way == STACK ? ST_SHOTS : DCIM_MAX;
                const int32_t most = (int32_t)(dcim.n > limit ? limit : dcim.n);
                count = (uint32_t)(v > most ? most : v);
                if (v < 2) count = dcim.n < 2u ? dcim.n : 2u;
            }
        if (hit & 32u) {
            way = way == STACK ? LIGHTEN : way + 1u;
            const uint32_t usual = way == HDR ? 3u : way == FOCUS ? 5u : way == STACK ? 10u : dcim.n;   /* a bracket; the stack app's default */
            if (way != COMET && way != AVERAGE) count = usual < dcim.n ? usual : dcim.n;
        }
        if ((hit & 16u) && count >= 2u) {
            const char *err = way == HDR || way == FOCUS ? merge() : blend();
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
