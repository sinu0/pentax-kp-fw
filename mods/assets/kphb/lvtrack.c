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
#include "kphb_lvosd.h"

#define TPL_SZ   24
#define TPL_HALF (TPL_SZ / 2)
#define SRCH_RAD 36
#define MARGIN   40

static const kphb_api_t *api;
static uint8_t tpl[TPL_SZ * TPL_SZ];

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

    int mine = 0, was = 0, locked = 0, flat = 0;
    int tx = (int)(W / 2u), ty = (int)(H / 2u);
    int prev_x = tx, prev_y = ty;
    uint8_t prev_raw = 0;
    uint32_t frames = 0u;
    api->printf("[LVTRACK] running\n");

    while (!api->stop_requested()) {
        api->sleep_ms(60);
        if (!osd0_hold(fb, &mine)) {
            locked = 0;
            prev_raw = 0;
            was = 0;
            continue;
        }
        if (!was) api->printf("[LVTRACK] on OSD0\n");
        was = 1;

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

        /* painted every time: the frame around the subject may cross it */
        if (locked) hud_paint(fb, HUD_X, HUD_Y, HUD_W, HUD_BG, mad < 38u ? HUD_ON : HUD_READY, mad < 38u ? "Following" : "Lost it", "RAW: lock on the middle again");
        else hud_paint(fb, HUD_X, HUD_Y, HUD_W, HUD_BG, HUD_READY, "LV Tracker", flat ? "Nothing to hold on to there" : "RAW: lock on the middle");
        api->dcache_clean(fb, W * H * 4u);
    }

    osd0_release(fb);
    api->free(fb);
    api->printf("[LVTRACK] stopped\n");
}
