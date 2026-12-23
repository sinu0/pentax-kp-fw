/*
 * Graduated ND Filter Shooting / 2-Shot Software Gradient Blender
 * (backported from Pentax K-3 Mark III v2.10 / K-1 Mark II v2.40 `GradNdCommonProcess`).
 *
 * Interactive KPHB app launched from the Launcher Apps tab.
 * Blends two bracketed exposures on SD card (C:\KPHB\GRADND\SHOT1.DNG + SHOT2.DNG
 * [the KP's own 14-bit lossless JPEG or plain 16 bits; header and EXIF stay those of SHOT1, the KP's preview is made anew],
 * or C:\KPHB\GRADND\SHOT1.PPM + SHOT2.PPM [24-bit RGB P6]) across a configurable
 * tilted horizon with smoothstep (Hermite) transition alpha:
 *   - Horizon Y:   10%..90% (step 5%)
 *   - Transition:  Hard (10%) / Medium (25%) / Soft (50%)
 *   - Tilt Angle:  -30..+30 deg (step 5 deg)
 *   - Mode:        Normal (top=Shot1, bot=Shot2) / Reverse (top=Shot2, bot=Shot1)
 *
 * Without these files it takes the last two DNG shots of the newest DCIM folder.
 * Writes blended output to C:\KPHB\GRADND\OUT.DNG (or OUT.PPM).
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"
#include "kphb_dng.h"

#define W KPHB_LCD_W
#define H KPHB_LCD_H

#define C_BG   0xFF141820u
#define C_BAR  0xFF284058u
#define C_SEL  0xFF30A8F0u
#define C_TEXT 0xFFF0F0F0u
#define C_DIM  0xFF98A4B4u
#define C_OK   0xFF60E878u
#define C_WARN 0xFFF0D050u
#define C_DARK 0xFF101010u

/* Q8 sin/cos LUT for 0..30 deg in 5-deg steps (index 0..6) */
static const int32_t SIN_Q8[7] = {0, 22, 44, 66, 88, 108, 128};
static const int32_t COS_Q8[7] = {256, 255, 252, 247, 241, 232, 222};

static const uint32_t TRANS_PCT[3] = {10u, 25u, 50u};
static const char *const TRANS_LBL[3] = {"Hard (10%)", "Medium (25%)", "Soft (50%)"};

static const kphb_api_t *api;
#include "kphb_dcim.h"
#include "kphb_view.h"
static uint32_t *fb;
static char status[72];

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
static char *put_i(char *p, int32_t v) {
    if (v < 0) { *p++ = '-'; v = -v; }
    return put_u(p, (uint32_t)v);
}

/* The graduated filter's weight of shot 2 (0..256) from a pixel's signed distance to the tilted horizon (Q8 pixels).
 * The divisions are done once per image: the Cortex-A9 has no divide instruction, and a photo has 24 million pixels. */
typedef struct { int32_t sin_a, cos_a, hy, hw_q8; uint32_t recip; int reverse; } grad_t;

static void grad_init(grad_t *g, uint32_t img_h, uint32_t horiz_pct, uint32_t trans_idx, int32_t tilt_deg, int reverse) {
    int idx = (tilt_deg < 0 ? -tilt_deg : tilt_deg) / 5;
    if (idx > 6) idx = 6;
    g->sin_a = tilt_deg < 0 ? -SIN_Q8[idx] : SIN_Q8[idx];
    g->cos_a = COS_Q8[idx];
    g->hy = (int32_t)(img_h * horiz_pct / 100u);
    int32_t half_w = (int32_t)(img_h * TRANS_PCT[trans_idx] / 200u);
    if (half_w < 1) half_w = 1;
    g->hw_q8 = half_w << 8;
    g->recip = udiv(0xFFFFFFFFu, (uint32_t)half_w << 1) + 1u;   /* 2^32 / (2 * half_w), rounded up */
    g->reverse = reverse;
}

/* Distance at the left end of row y; it grows by sin_a per pixel */
static int32_t grad_row(const grad_t *g, uint32_t y, uint32_t img_w) {
    return -(int32_t)(img_w >> 1) * g->sin_a + ((int32_t)y - g->hy) * g->cos_a;
}

static inline uint32_t grad_alpha(const grad_t *g, int32_t d_q8) {
    uint32_t a;
    if (d_q8 <= -g->hw_q8) {
        a = 0u;
    } else if (d_q8 >= g->hw_q8) {
        a = 256u;
    } else {
        uint32_t t = (uint32_t)(((uint64_t)(uint32_t)(d_q8 + g->hw_q8) * g->recip) >> 32);   /* 0..255 across the band */
        /* Hermite smoothstep: t*t*(3 - 2*t) in Q8 */
        a = (t * t * (768u - (t << 1))) >> 16;
        if (a > 256u) a = 256u;
    }
    return g->reverse ? (256u - a) : a;
}

/* Parse binary P6 PPM header ("P6\nW H\n255\n") */
static int parse_ppm(const uint8_t *buf, uint32_t sz, uint32_t *w, uint32_t *h, uint32_t *hdr_len) {
    if (sz < 11u || buf[0] != 'P' || buf[1] != '6') return 0;
    uint32_t p = 2u;
    uint32_t vals[3];
    vals[0] = vals[1] = vals[2] = 0u;
    for (int k = 0; k < 3; k++) {
        while (p < sz && (buf[p] == ' ' || buf[p] == '\t' || buf[p] == '\r' || buf[p] == '\n' || buf[p] == '#')) {
            if (buf[p] == '#') { while (p < sz && buf[p] != '\n') p++; }
            else p++;
        }
        if (p >= sz || buf[p] < '0' || buf[p] > '9') return 0;
        uint32_t v = 0u;
        while (p < sz && buf[p] >= '0' && buf[p] <= '9') { v = v * 10u + (uint32_t)(buf[p++] - '0'); }
        vals[k] = v;
    }
    if (p >= sz) return 0;
    p++; /* single whitespace after maxval */
    if (!vals[0] || !vals[1] || vals[2] != 255u) return 0;
    if (p + vals[0] * vals[1] * 3u > sz) return 0;
    *w = vals[0]; *h = vals[1]; *hdr_len = p;
    return 1;
}

static uint8_t *load_file(const char *path, uint32_t *out_sz) {
    uint32_t h = 0, sz = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    if (!api->file_size(h, &sz) || sz == 0u || sz > 64u * 1024u * 1024u) { api->file_close(h); return 0; }
    uint8_t *buf = (uint8_t *)api->alloc(sz);
    if (!buf) { api->file_close(h); return 0; }
    int ok = api->file_read(h, buf, sz);
    api->file_close(h);
    if (!ok) { api->free(buf); return 0; }
    *out_sz = sz;
    return buf;
}

/* Shot 2 into shot 1. The strip to write in place of shot 1's: *out (0 = shot 1's own memory), *len bytes; 0 = failed */
static int blend_dng(uint8_t *b1, uint32_t sz1, const uint8_t *b2, uint32_t sz2, dng_t *i1, uint8_t **out, uint32_t *len, view_t **view,
                     uint32_t horiz_pct, uint32_t trans_idx, int32_t tilt_deg, int reverse) {
    dng_t *i2 = i1 + 1;
    if (!dng_open(b1, sz1, i1) || !dng_open(b2, sz2, i2) || i1->w != i2->w || i1->h != i2->h || i1->bits != i2->bits) return 0;
    uint32_t w = i1->w, room = i1->len + i2->len + w * 8u + 1024u, bad = 0u;
    uint16_t *r1 = (uint16_t *)api->alloc(w * 4u), *r2 = r1 + w;
    *out = i1->packed ? (uint8_t *)api->alloc(room) : 0;
    if (!r1 || (i1->packed && !*out)) { if (r1) api->free(r1); return 0; }
    dng_rd_t a1, a2;
    dng_wr_t o;
    grad_t g;
    const int32_t lift = (int32_t)i1->black - (int32_t)i2->black;   /* another ISO can have another black level */
    dng_read_start(&a1, i1, b1);
    dng_read_start(&a2, i2, b2);
    if (*out) dng_write_start(&o, i1, b1, *out, room);
    *view = *out ? view_start(i1, b1, sz1) : 0;
    grad_init(&g, i1->h, horiz_pct, trans_idx, tilt_deg, reverse);
    for (uint32_t y = 0; y < i1->h && !bad; y++) {
        uint8_t *line = b1 + i1->off + y * w * 2u;
        int32_t d = grad_row(&g, y, w);
        dng_row(&a1, i1, r1);
        dng_row(&a2, i2, r2);
        for (uint32_t x = 0; lift && x < w; x++) {
            int32_t v = r2[x] + lift;
            r2[x] = (uint16_t)(v < 0 ? 0 : v > (int32_t)i1->white ? (int32_t)i1->white : v);
        }
        for (uint32_t x = 0; x < w; x++, d += g.sin_a) {
            uint32_t a = grad_alpha(&g, d);
            if (a) r1[x] = (uint16_t)(((uint32_t)r1[x] * (256u - a) + (uint32_t)r2[x] * a + 128u) >> 8);
        }
        if (*out) dng_put_row(&o, i1, r1);
        if (*view) view_row(*view, i1, y, r1);
        else for (uint32_t x = 0; x < w; x++) { line[2u * x] = (uint8_t)r1[x]; line[2u * x + 1u] = (uint8_t)(r1[x] >> 8); }
        bad = a1.bad | a2.bad | (*out ? o.bad : 0u);
    }
    api->free(r1);
    *len = *out && !bad ? dng_write_end(&o) : i1->len;
    if (bad || !*len) return 0;
    dng_patch(b1, i1, *len);
    return 1;
}

static int run_blend(uint32_t horiz_pct, uint32_t trans_idx, int32_t tilt_deg, int reverse) {
    uint32_t sz1 = 0, sz2 = 0;
    int is_dng = 0;
    uint8_t *b1 = load_file("C:\\KPHB\\GRADND\\SHOT1.DNG", &sz1);
    uint8_t *b2 = b1 ? load_file("C:\\KPHB\\GRADND\\SHOT2.DNG", &sz2) : 0;
    if (b1 && b2) {
        is_dng = 1;
    } else {
        if (b1) api->free(b1);
        if (b2) api->free(b2);
        b1 = load_file("C:\\KPHB\\GRADND\\SHOT1.PPM", &sz1);
        b2 = b1 ? load_file("C:\\KPHB\\GRADND\\SHOT2.PPM", &sz2) : 0;
        if (!b1 || !b2) {
            if (b1) api->free(b1);
            if (b2) api->free(b2);
            static dcim_t dcim;
            char path[40];
            b1 = b2 = 0;
            if (dcim_scan(&dcim) >= 2u) {
                dcim_path(&dcim, dcim.n - 2u, path);
                b1 = load_file(path, &sz1);
                dcim_path(&dcim, dcim.n - 1u, path);
                b2 = b1 ? load_file(path, &sz2) : 0;
            }
            is_dng = 1;
            if (!b2) {
                if (b1) api->free(b1);
                put_s(status, "Need two DNG shots, or C:\\KPHB\\GRADND\\SHOT1+SHOT2");
                api->printf("[GRADND] missing input pair\n");
                return 0;
            }
            api->printf("[GRADND] the last two shots, up to %s\n", path);
        }
    }

    uint32_t img_w = 0, img_h = 0;
    grad_t g;
    int ok = 0;
    dng_t *info = 0;
    uint8_t *strip = 0;
    view_t *view = 0;
    uint32_t strip_len = 0;
    const char *out_path = is_dng ? "C:\\KPHB\\GRADND\\OUT.DNG" : "C:\\KPHB\\GRADND\\OUT.PPM";
    if (is_dng) {
        info = (dng_t *)api->alloc(2u * sizeof(dng_t));
        ok = info && blend_dng(b1, sz1, b2, sz2, info, &strip, &strip_len, &view, horiz_pct, trans_idx, tilt_deg, reverse);
        if (ok) { img_w = info->w; img_h = info->h; }
    } else {
        uint32_t w1, h1, o1, w2, h2, o2;
        if (parse_ppm(b1, sz1, &w1, &h1, &o1) && parse_ppm(b2, sz2, &w2, &h2, &o2) && w1 == w2 && h1 == h2) {
            img_w = w1; img_h = h1;
            uint8_t *p1 = b1 + o1;
            const uint8_t *p2 = b2 + o2;
            grad_init(&g, img_h, horiz_pct, trans_idx, tilt_deg, reverse);
            for (uint32_t y = 0; y < img_h; y++) {
                int32_t d = grad_row(&g, y, img_w);
                for (uint32_t x = 0; x < img_w; x++, p1 += 3, p2 += 3, d += g.sin_a) {
                    uint32_t a = grad_alpha(&g, d), ia = 256u - a;
                    if (!a) continue;
                    p1[0] = (uint8_t)((p1[0] * ia + p2[0] * a + 128u) >> 8);
                    p1[1] = (uint8_t)((p1[1] * ia + p2[1] * a + 128u) >> 8);
                    p1[2] = (uint8_t)((p1[2] * ia + p2[2] * a + 128u) >> 8);
                }
            }
            ok = 1;
        }
    }

    if (ok) {
        if (KPHB_HAS(api, file_mkdir)) api->file_mkdir("C:\\KPHB\\GRADND");
        api->file_delete(out_path);
        uint32_t oh = 0;
        if (api->file_open(out_path, KPHB_O_CREATE, &oh)) {
            if (strip) {
                const uint8_t *tail = b1 + info->off + info->len;
                uint32_t tail_len = sz1 - info->off - info->len;
                view_end(view, info, b1, strip_len, &tail, &tail_len);
                ok = api->file_write(oh, b1, info->off) && api->file_write(oh, strip, strip_len) &&
                     (!tail_len || api->file_write(oh, tail, tail_len));
            } else {
                ok = api->file_write(oh, b1, sz1);
            }
            api->file_close(oh);
        } else {
            ok = 0;
        }
    }

    view_free(view);
    if (strip) api->free(strip);
    if (info) api->free(info);
    api->free(b1);
    api->free(b2);
    if (ok) {
        char *p = put_s(status, "Saved "); p = put_s(p, out_path);
        p = put_s(p, " ("); p = put_u(p, img_w); *p++ = 'x'; p = put_u(p, img_h); put_s(p, ")");
        api->printf("[GRADND] blend done fmt=%s %ux%u horiz=%u trans=%u tilt=%d rev=%d out=%s\n",
                    is_dng ? "DNG" : "PPM", img_w, img_h, horiz_pct, TRANS_PCT[trans_idx], tilt_deg, reverse, out_path);
    } else {
        put_s(status, "Blend failed (format/size mismatch or write error)");
        api->printf("[GRADND] blend failed\n");
    }
    return ok;
}

static void draw(int sel, uint32_t horiz_pct, uint32_t trans_idx, int32_t tilt_deg, int reverse) {
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "Grad ND Shooting (2-Shot Blend)", C_TEXT, 2);

    /* Right-side live gradient mask preview (240x160) */
    int px = 452, py = 72, pw = 240, ph = 160;
    grad_t g;
    grad_init(&g, (uint32_t)ph, horiz_pct, trans_idx, tilt_deg, reverse);
    for (int j = 0; j < ph; j++) {
        int32_t d = grad_row(&g, (uint32_t)j, (uint32_t)pw);
        for (int i = 0; i < pw; i++, d += g.sin_a) {
            uint32_t a = grad_alpha(&g, d);
            uint32_t v = 24u + ((a * 190u) >> 8);
            uint32_t c = 0xFF000000u | (v << 16) | ((v * 3u >> 2) << 8) | (v >> 1);
            if (a >= 120u && a <= 136u) c = 0xFF40D8FFu; /* horizon centerline */
            fb[(py + j) * (int)W + (px + i)] = c;
        }
    }
    text(px, py + ph + 8, "Gradient Mask Preview", C_DIM, 1);

    /* Left-side parameter controls */
    char line[48], *p;
    for (int i = 0; i < 4; i++) {
        int y = 72 + i * 54;
        uint32_t bg = i == sel ? C_SEL : 0xFF222A38u;
        uint32_t fg = i == sel ? C_DARK : C_TEXT;
        fill(20, y, 408, 44, bg);
        if (i == 0) {
            p = put_s(line, "Horizon Y:  "); p = put_u(p, horiz_pct); put_s(p, " %");
        } else if (i == 1) {
            p = put_s(line, "Transition: "); put_s(p, TRANS_LBL[trans_idx]);
        } else if (i == 2) {
            p = put_s(line, "Tilt Angle: "); if (tilt_deg > 0) *p++ = '+'; p = put_i(p, tilt_deg); put_s(p, " deg");
        } else {
            p = put_s(line, "Direction:  "); put_s(p, reverse ? "Reverse" : "Normal");
        }
        text(32, y + 6, line, fg, 2);
    }

    text(20, 304, "Input: KPHB\\GRADND\\SHOT1+SHOT2, else the last two DNG shots", C_DIM, 1);
    text(20, 326, "Press OK to blend -> C:\\KPHB\\GRADND\\OUT (.DNG / .PPM)", C_OK, 1);
    text(20, H - 56, status, C_WARN, 1);
    text(20, H - 30, "UP/DOWN select   LEFT/RIGHT adjust   OK blend   ERASE/MENU back", C_DIM, 1);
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

    int sel = 0, reverse = 0;
    uint32_t horiz_pct = 50u, trans_idx = 1u;
    int32_t tilt_deg = 0;
    put_s(status, "Ready (K-3 III / K-1 II Grad ND Software Composite)");
    api->printf("[GRADND] open\n");
    draw(sel, horiz_pct, trans_idx, tilt_deg, reverse);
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
                else if (k == 1 && sel < 3) sel++;
                else if (k == 2 || k == 3) {
                    int dir = (k == 3) ? 1 : -1;
                    if (sel == 0) {
                        int v = (int)horiz_pct + dir * 5;
                        if (v < 10) v = 10;
                        if (v > 90) v = 90;
                        horiz_pct = (uint32_t)v;
                    } else if (sel == 1) {
                        int v = (int)trans_idx + dir;
                        if (v < 0) v = 0;
                        if (v > 2) v = 2;
                        trans_idx = (uint32_t)v;
                    } else if (sel == 2) {
                        tilt_deg += dir * 5;
                        if (tilt_deg < -30) tilt_deg = -30;
                        if (tilt_deg > 30) tilt_deg = 30;
                    } else {
                        reverse ^= 1;
                    }
                } else if (k == 4) {
                    put_s(status, "Blending exposures...");
                    draw(sel, horiz_pct, trans_idx, tilt_deg, reverse);
                    run_blend(horiz_pct, trans_idx, tilt_deg, reverse);
                    wait_release();
                    prev[4] = 1;
                }
            }
            prev[k] = d;
        }
        if (dirty) draw(sel, horiz_pct, trans_idx, tilt_deg, reverse);
        api->sleep_ms(15);
    }

    api->osd_set_fb(ofb, ow, oh, op);
    wait_release();
    api->free(fb);
    api->printf("[GRADND] close\n");
    api->exit_task();
}
