/*
 * Live View Subject Tracker (Tier 2.5 software approximation of K-3 III subject tracking).
 *
 * Background Live View KPHB app (bg=1), started/stopped from the Launcher Apps tab.
 * Reads the live 720x480 Y-plane (LCD_MAIN + M_YSA0, pitch 0x780).
 *   - Press RAW/Fx1 in Live View to lock a 24x24 luminance template at center (360, 240).
 *   - Every 60 ms (~16 fps), runs coarse-to-fine integer SAD (Sum of Absolute Differences)
 *     template matching over a +/-36 px search window around the last position, updates
 *     the tracked box (tx, ty) with gentle adaptive blending (7/8 old + 1/8 new) when
 *     match confidence is high, and draws a green tracking box + HUD on OSD0.
 *   - Press RAW/Fx1 again to re-lock at center.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

#define LCD_MAIN  0x200C4000u
#define LCD_OSD0  0x200C6000u
#define R(a)      (*(volatile uint32_t *)(a))
#define TRG       0x100u
#define IDT       0x200u
#define TISIZE    0x204u
#define M_ISIZE   0x204u
#define M_YSA0    0x210u
#define M_YHGA    0x240u
#define O_ISIZE0  0x400u
#define O_SA0     0x440u
#define O_HGA0    0x4C0u
#define O_AREN    0x540u

#define W 720u
#define H 480u
#define Y_PITCH 0x780u

#define TPL_SZ   24
#define TPL_HALF (TPL_SZ / 2)
#define SRCH_RAD 36
#define MARGIN   40

#define HUD_X 16u
#define HUD_Y 40u
#define HUD_W 268u
#define HUD_H 86u

static const kphb_api_t *api;
static uint8_t tpl[TPL_SZ * TPL_SZ];

static int in_liveview(void) {
    return (R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u &&
           R(LCD_MAIN + M_ISIZE) == ((H << 16) | W) && R(LCD_MAIN + M_YHGA) == Y_PITCH;
}

static void osd0_show(uint32_t *fb) {
    R(LCD_OSD0 + IDT) = 0u;
    R(LCD_OSD0 + TISIZE) = (H << 16) | W;
    R(LCD_OSD0 + O_ISIZE0) = (H << 16) | W;
    R(LCD_OSD0 + O_HGA0) = W * 4u;
    R(LCD_OSD0 + O_SA0) = (uint32_t)fb;
    R(LCD_OSD0 + O_AREN) = 1u;
    R(LCD_OSD0 + TRG) = 1u;
}

static uint32_t udiv(uint32_t n, uint32_t d) {
    if (!d) return 0u;
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

static void box(uint32_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = y; j < y + h && j < H; j++)
        for (uint32_t i = x; i < x + w && i < W; i++) fb[j * W + i] = c;
}

static void rect_outline(uint32_t *fb, int cx, int cy, int half, uint32_t c) {
    int x0 = cx - half, y0 = cy - half, x1 = cx + half, y1 = cy + half;
    if (x0 < 2) x0 = 2;
    if (y0 < 2) y0 = 2;
    if (x1 > (int)W - 3) x1 = (int)W - 3;
    if (y1 > (int)H - 3) y1 = (int)H - 3;
    box(fb, (uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0 + 1), 2u, c);
    box(fb, (uint32_t)x0, (uint32_t)(y1 - 1), (uint32_t)(x1 - x0 + 1), 2u, c);
    box(fb, (uint32_t)x0, (uint32_t)y0, 2u, (uint32_t)(y1 - y0 + 1), c);
    box(fb, (uint32_t)(x1 - 1), (uint32_t)y0, 2u, (uint32_t)(y1 - y0 + 1), c);
    /* Center crosshair */
    box(fb, (uint32_t)(cx - 5), (uint32_t)cy, 11u, 1u, c);
    box(fb, (uint32_t)cx, (uint32_t)(cy - 5), 1u, 11u, c);
}

static void text1(uint32_t *fb, uint32_t x, uint32_t y, const char *s, uint32_t c) {
    for (; *s && x + 8u <= W; s++, x += 8u) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (uint32_t r = 0; r < 16u; r++)
            for (uint32_t b = 0; b < 8u; b++)
                if (g[r] & (0x80u >> b)) fb[(y + r) * W + (x + b)] = c;
    }
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_u(char *p, uint32_t v) {
    char tmp[12]; int n = 0;
    do { uint32_t q = udiv(v, 10u); tmp[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
}

/* 0 = too flat to follow: every plain place looks the same, and the box would wander off with a perfect match */
static int grab_template(const uint8_t *yplane, int cx, int cy) {
    uint32_t sum = 0u, dev = 0u;
    for (int dy = 0; dy < TPL_SZ; dy++) {
        const uint8_t *row = yplane + (uint32_t)(cy - TPL_HALF + dy) * Y_PITCH + (uint32_t)(cx - TPL_HALF);
        for (int dx = 0; dx < TPL_SZ; dx++) sum += tpl[dy * TPL_SZ + dx] = row[dx];
    }
    const uint32_t mean = udiv(sum, TPL_SZ * TPL_SZ);
    for (uint32_t i = 0; i < TPL_SZ * TPL_SZ; i++) dev += tpl[i] > mean ? tpl[i] - mean : mean - tpl[i];
    return dev >= 4u * TPL_SZ * TPL_SZ;
}

/* SAD over 24x24 patch with stride `s` (s=2 for coarse, s=1 for fine) */
static uint32_t patch_sad(const uint8_t *yplane, int cx, int cy, int s) {
    uint32_t sad = 0u;
    for (int dy = 0; dy < TPL_SZ; dy += s) {
        const uint8_t *row = yplane + (uint32_t)(cy - TPL_HALF + dy) * Y_PITCH + (uint32_t)(cx - TPL_HALF);
        const uint8_t *trow = tpl + dy * TPL_SZ;
        for (int dx = 0; dx < TPL_SZ; dx += s) {
            int d = (int)row[dx] - (int)trow[dx];
            sad += (uint32_t)(d < 0 ? -d : d);
        }
    }
    return sad;
}

static uint32_t track_step(const uint8_t *yplane, int *tx, int *ty) {
    int bx = *tx, by = *ty;
    uint32_t best = patch_sad(yplane, bx, by, 2);   /* of equal places, the one where it was */

    /* 1. Coarse search (+/-SRCH_RAD, step 4, subsampled 2x2) */
    int x0 = *tx - SRCH_RAD, x1 = *tx + SRCH_RAD;
    int y0 = *ty - SRCH_RAD, y1 = *ty + SRCH_RAD;
    if (x0 < MARGIN) x0 = MARGIN;
    if (y0 < MARGIN) y0 = MARGIN;
    if (x1 > (int)W - MARGIN) x1 = (int)W - MARGIN;
    if (y1 > (int)H - MARGIN) y1 = (int)H - MARGIN;

    for (int y = y0; y <= y1; y += 4) {
        for (int x = x0; x <= x1; x += 4) {
            uint32_t s = patch_sad(yplane, x, y, 2);
            if (s < best) { best = s; bx = x; by = y; }
        }
    }

    /* 2. Fine search (+/-3 px around coarse best, step 1, full 24x24) */
    int fx = bx, fy = by;
    best = patch_sad(yplane, bx, by, 1);
    for (int dy = -3; dy <= 3; dy++) {
        int y = by + dy;
        if (y < MARGIN || y > (int)H - MARGIN) continue;
        for (int dx = -3; dx <= 3; dx++) {
            int x = bx + dx;
            if (x < MARGIN || x > (int)W - MARGIN) continue;
            uint32_t s = patch_sad(yplane, x, y, 1);
            if (s < best) { best = s; fx = x; fy = y; }
        }
    }

    /* Mean Absolute Difference per pixel (0..255) */
    uint32_t mad = udiv(best, (uint32_t)(TPL_SZ * TPL_SZ));
    if (mad < 38u) {
        *tx = fx;
        *ty = fy;
        /* Gentle adaptive template update when match is strong */
        if (mad < 20u) {
            for (int dy = 0; dy < TPL_SZ; dy++) {
                const uint8_t *row = yplane + (uint32_t)(fy - TPL_HALF + dy) * Y_PITCH + (uint32_t)(fx - TPL_HALF);
                uint8_t *trow = tpl + dy * TPL_SZ;
                for (int dx = 0; dx < TPL_SZ; dx++) {
                    trow[dx] = (uint8_t)(((uint32_t)trow[dx] * 7u + (uint32_t)row[dx] + 4u) >> 3);
                }
            }
        }
    }
    return mad;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    int mine = 0, locked = 0, flat = 0;
    int tx = (int)(W / 2u), ty = (int)(H / 2u);
    int prev_x = tx, prev_y = ty;
    uint8_t prev_raw = 0;
    uint32_t frames = 0u;
    api->printf("[LVTRACK] running\n");

    while (!api->stop_requested()) {
        api->sleep_ms(60);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            locked = 0;
            prev_raw = 0;
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[LVTRACK] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);
        }

        const uint8_t *yplane = (const uint8_t *)R(LCD_MAIN + M_YSA0);
        if ((uint32_t)yplane < 0x40000000u) continue;

        /* Erase previous tracking box */
        rect_outline(fb, prev_x, prev_y, TPL_HALF + 6, 0u);

        uint8_t raw_now = (uint8_t)(api->key_is_down(KPHB_KEY_RAW) != 0u);
        uint32_t mad = 0u;
        if (raw_now && !prev_raw) {
            tx = (int)(W / 2u);
            ty = (int)(H / 2u);
            locked = grab_template(yplane, tx, ty);
            flat = !locked;
            frames = 0u;
            api->printf(locked ? "[LVTRACK] lock center=(%d,%d)\n" : "[LVTRACK] no detail at (%d,%d)\n", tx, ty);
        } else if (locked) {
            mad = track_step(yplane, &tx, &ty);
            frames++;
            if ((frames % 8u) == 0u) {
                api->printf("[LVTRACK] pos=(%d,%d) mad=%u fr=%u\n", tx, ty, mad, frames);
            }
        }
        prev_raw = raw_now;

        /* Draw tracking box (green if locked, yellow aim reticle if idle) */
        uint32_t col = locked ? (mad < 25u ? 0xFF50F070u : 0xFFF0D040u) : 0xB0E0E0E0u;
        rect_outline(fb, tx, ty, TPL_HALF + 6, col);
        prev_x = tx; prev_y = ty;

        /* Draw HUD */
        box(fb, HUD_X, HUD_Y, HUD_W, HUD_H, 0xB8101420u);
        box(fb, HUD_X, HUD_Y, HUD_W, 2u, 0xFF50F070u);
        text1(fb, HUD_X + 8u, HUD_Y + 6u, "LV SUBJECT TRACKER (SAD)", 0xFF50F070u);
        char line[40], *p;
        if (locked) {
            p = put_s(line, "LOCK xy=("); p = put_u(p, (uint32_t)tx); *p++ = ',';
            p = put_u(p, (uint32_t)ty); put_s(p, ")");
            text1(fb, HUD_X + 8u, HUD_Y + 28u, line, 0xFFF0F0F0u);
            p = put_s(line, "ERR(MAD):"); p = put_u(p, mad); put_s(p, "  RAW=relock");
            text1(fb, HUD_X + 8u, HUD_Y + 50u, line, 0xFF90D0FFu);
        } else {
            text1(fb, HUD_X + 8u, HUD_Y + 28u, flat ? "No detail there, press RAW" : "Aim center, press RAW", 0xFFF0D060u);
            text1(fb, HUD_X + 8u, HUD_Y + 50u, "24x24 integer SAD tracker", 0xFF90A0B0u);
        }
        api->dcache_clean(fb, W * H * 4u);
    }

    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    api->free(fb);
    api->printf("[LVTRACK] stopped\n");
}
