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
#include "kphb_lvosd.h"

/* Central search ROI for star detection */
#define ROI_X0 240u
#define ROI_Y0 120u
#define ROI_W  240u
#define ROI_H  240u
#define STAR_RAD 12

static const kphb_api_t *api;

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

static void draw_hud(uint32_t *fb, int *mine, const star_res_t *r, uint32_t best10) {
    char a[40], b[40];
    if (!r->locked) {
        hud_show(api, fb, mine, HUD_READY, "No bright star", "Put one in the middle");
        return;
    }
    put_s(put_tenths(put_s(a, "Star size "), r->fwhm10), " px");
    put_s(put_tenths(put_s(b, "best "), best10), "   smaller = sharper");
    hud_show(api, fb, mine, r->fwhm10 <= best10 + 3u ? HUD_ON : HUD_READY, a, b);   /* green: as sharp as it was at best */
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

    int mine = 0, was = 0;
    uint32_t best10 = 999u, frames = 0u, logged_lock = 0u;
    api->printf("[STARFWHM] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        if (!osd0_hold(fb, &mine)) {
            best10 = 999u;
            was = 0;
            continue;
        }
        if (!was) api->printf("[STARFWHM] on OSD0\n");
        was = 1;
        star_res_t res;
        measure_star(&res);
        if (res.locked && res.fwhm10 < best10) best10 = res.fwhm10;
        draw_hud(fb, &mine, &res, best10);
        frames++;
        if (res.locked && (!logged_lock || frames == 10u)) {
            logged_lock = 1u;
            api->printf("[STARFWHM] lock xy=(%u,%u) peak=%u bg=%u fwhm10=%u best10=%u\n",
                        res.px, res.py, res.peak, res.bg, res.fwhm10, best10);
        }
    }
    osd0_release(fb);
    api->free(fb);
    api->printf("[STARFWHM] stopped\n");
}
