/*
 * Live View Star FWHM Focus Assist overlay (backported from Pentax K-3 Mark III v2.20 /
 * K-1 Mark II v2.51 Astrophoto Assist `AstroCalcFwhm` / `VIEW_Fwhm`).
 *
 * Background KPHB app (bg=1), started and stopped from the Launcher Apps tab.
 * Every 100 ms in Live View (YCbCr 4:2:0, 720x480, pitch 0x780), scans the central 240x240
 * ROI for the brightest point source (star), computes background floor, peak contrast, and
 * 2D equivalent Full-Width at Half-Maximum:
 *     FWHM = 2 * sqrt(area_above_half_max / pi)
 * in 0.1-pixel units (pure integer math, no VFP). Displays live FWHM, best (minimum) FWHM,
 * peak/bg levels, and a focus sharpness bar on OSD layer 0.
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

/* Central search ROI for star detection */
#define ROI_X0 240u
#define ROI_Y0 120u
#define ROI_W  240u
#define ROI_H  240u
#define STAR_RAD 12

/* HUD box on OSD0 (top-left, clear of bottom info bar) */
#define BOX_X 16u
#define BOX_Y 48u
#define BOX_W 232u
#define BOX_H 112u

static const kphb_api_t *api;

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

static uint32_t isqrt32(uint32_t x) {
    uint32_t op = x, res = 0u, one = 1u << 30;
    while (one > op) one >>= 2;
    while (one != 0u) {
        if (op >= res + one) { op -= res + one; res += one << 1; }
        res >>= 1;
        one >>= 2;
    }
    return res;
}

static void box(uint32_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = y; j < y + h && j < H; j++)
        for (uint32_t i = x; i < x + w && i < W; i++) fb[j * W + i] = c;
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
    char tmp[11]; int n = 0;
    do { uint32_t q = udiv(v, 10u); tmp[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
}

typedef struct {
    int locked;
    uint32_t px, py;
    uint32_t peak, bg;
    uint32_t fwhm10;  /* FWHM in 0.1 px units */
} star_res_t;

static void measure_star(star_res_t *res) {
    const uint8_t *yplane = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    res->locked = 0;
    if ((uint32_t)yplane < 0x40000000u) return;

    /* 1. Estimate background on ROI border (step 4) */
    uint32_t bg_sum = 0, bg_cnt = 0;
    for (uint32_t x = ROI_X0; x < ROI_X0 + ROI_W; x += 4u) {
        bg_sum += yplane[ROI_Y0 * Y_PITCH + x] + yplane[(ROI_Y0 + ROI_H - 1u) * Y_PITCH + x];
        bg_cnt += 2u;
    }
    for (uint32_t y = ROI_Y0; y < ROI_Y0 + ROI_H; y += 4u) {
        bg_sum += yplane[y * Y_PITCH + ROI_X0] + yplane[y * Y_PITCH + ROI_X0 + ROI_W - 1u];
        bg_cnt += 2u;
    }
    uint32_t bg = udiv(bg_sum, bg_cnt);

    /* 2. Find brightest pixel in ROI (step 2 coarse, then refine in 3x3) */
    uint32_t peak = 0, px = ROI_X0 + ROI_W / 2u, py = ROI_Y0 + ROI_H / 2u;
    for (uint32_t y = ROI_Y0 + 16u; y < ROI_Y0 + ROI_H - 16u; y += 2u) {
        const uint8_t *row = yplane + y * Y_PITCH;
        for (uint32_t x = ROI_X0 + 16u; x < ROI_X0 + ROI_W - 16u; x += 2u) {
            uint32_t v = row[x];
            if (v > peak) { peak = v; px = x; py = y; }
        }
    }
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            uint32_t v = yplane[(py + (uint32_t)dy) * Y_PITCH + (px + (uint32_t)dx)];
            if (v > peak) { peak = v; px = (uint32_t)((int)px + dx); py = (uint32_t)((int)py + dy); }
        }
    }
    res->px = px; res->py = py; res->peak = peak; res->bg = bg;
    if (peak < bg + 20u) return;

    /* 3. Local background on perimeter of (2*STAR_RAD+1) box around star */
    uint32_t lsum = 0, lcnt = 0;
    for (int d = -STAR_RAD; d <= STAR_RAD; d++) {
        lsum += yplane[(uint32_t)((int)py - STAR_RAD) * Y_PITCH + (uint32_t)((int)px + d)];
        lsum += yplane[(uint32_t)((int)py + STAR_RAD) * Y_PITCH + (uint32_t)((int)px + d)];
        lsum += yplane[(uint32_t)((int)py + d) * Y_PITCH + (uint32_t)((int)px - STAR_RAD)];
        lsum += yplane[(uint32_t)((int)py + d) * Y_PITCH + (uint32_t)((int)px + STAR_RAD)];
        lcnt += 4u;
    }
    uint32_t lbg = udiv(lsum, lcnt);
    res->bg = lbg;
    if (peak < lbg + 20u) return;

    /* 4. Fractional area above half-max: threshold = lbg + (peak - lbg)/2 */
    uint32_t thr = lbg + ((peak - lbg) >> 1);
    uint32_t area = 0u;
    for (int dy = -STAR_RAD + 1; dy < STAR_RAD; dy++) {
        const uint8_t *row = yplane + (uint32_t)((int)py + dy) * Y_PITCH;
        for (int dx = -STAR_RAD + 1; dx < STAR_RAD; dx++) {
            if (row[(uint32_t)((int)px + dx)] >= thr) area++;
        }
    }
    if (area == 0u) area = 1u;
    /* FWHM * 10 = 20 * sqrt(area / pi) = sqrt(area * 400 / 3.14159) ~= isqrt32(area * 12732 / 100) */
    uint32_t fwhm10 = isqrt32(udiv(area * 12732u + 50u, 100u));
    if (fwhm10 < 10u) fwhm10 = 10u;
    res->fwhm10 = fwhm10;
    res->locked = 1;
}

static void draw_hud(uint32_t *fb, const star_res_t *r, uint32_t best10) {
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0xB0101418u);
    box(fb, BOX_X, BOX_Y, BOX_W, 2u, 0xFFE89B2Cu);
    text1(fb, BOX_X + 8u, BOX_Y + 6u, "STAR FWHM (Astro Assist)", 0xFFE89B2Cu);
    char line[36], *p;
    if (r->locked) {
        uint32_t w = udiv(r->fwhm10, 10u), d = r->fwhm10 - w * 10u;
        p = put_s(line, "FWHM: "); p = put_u(p, w); *p++ = '.'; p = put_u(p, d); put_s(p, " px");
        uint32_t col = (r->fwhm10 <= best10 + 3u) ? 0xFF60E870u : 0xFFF0E060u;
        text1(fb, BOX_X + 8u, BOX_Y + 28u, line, col);

        uint32_t bw = udiv(best10, 10u), bd = best10 - bw * 10u;
        p = put_s(line, "BEST: "); p = put_u(p, bw); *p++ = '.'; p = put_u(p, bd); put_s(p, " px");
        text1(fb, BOX_X + 8u, BOX_Y + 48u, line, 0xFF80D0FFu);

        p = put_s(line, "PEAK:"); p = put_u(p, r->peak); p = put_s(p, "  BG:"); put_u(p, r->bg);
        text1(fb, BOX_X + 8u, BOX_Y + 68u, line, 0xFFD0D8E0u);

        /* Sharpness bar: fuller = smaller FWHM (1.0 px = full, >= 12.0 px = empty) */
        uint32_t bar_w = BOX_W - 16u;
        uint32_t fill_w = r->fwhm10 >= 120u ? 4u : udiv((120u - r->fwhm10) * bar_w, 110u);
        if (fill_w > bar_w) fill_w = bar_w;
        box(fb, BOX_X + 8u, BOX_Y + 90u, bar_w, 12u, 0xFF303840u);
        box(fb, BOX_X + 8u, BOX_Y + 90u, fill_w, 12u, col);
    } else {
        text1(fb, BOX_X + 8u, BOX_Y + 34u, "No bright star in ROI", 0xFFA0A8B0u);
        p = put_s(line, "PEAK:"); p = put_u(p, r->peak); p = put_s(p, "  BG:"); put_u(p, r->bg);
        text1(fb, BOX_X + 8u, BOX_Y + 60u, line, 0xFF808890u);
    }
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) {
        api->printf("[STARFWHM] needs loader with spawn_kphb\n");
        return;
    }
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    int mine = 0;
    uint32_t best10 = 999u, frames = 0u, logged_lock = 0u;
    api->printf("[STARFWHM] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            best10 = 999u;
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[STARFWHM] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);
        }
        star_res_t res;
        measure_star(&res);
        if (res.locked && res.fwhm10 < best10) best10 = res.fwhm10;
        draw_hud(fb, &res, best10);
        frames++;
        if (res.locked && (!logged_lock || frames == 10u)) {
            logged_lock = 1u;
            api->printf("[STARFWHM] lock xy=(%u,%u) peak=%u bg=%u fwhm10=%u best10=%u\n",
                        res.px, res.py, res.peak, res.bg, res.fwhm10, best10);
        }
    }
    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    api->free(fb);
    api->printf("[STARFWHM] stopped\n");
}
