/*
 * Live View Tone Curve overlay (backported from Pentax K-3 Mark III v1.31 `ToneCurveView`).
 *
 * Background KPHB app (bg=1), started and stopped from the Launcher Apps tab.
 * In Live View, reads the live Milbeaut M-7M hardware 256-entry Gamma Y/R/G/B LUTs
 * (0x24123500..0x241238FF, written by GammaService::UpdateParameter @ 0x4032db58) when
 * populated by the real ISP, or falls back to plotting the live luma cumulative tone curve
 * (CDF) of the LV Y-plane so it works seamlessly on both real hardware and QEMU.
 * Draws a translucent 168x152 curve graph with 4x4 grid + identity diagonal on OSD0 (top-right).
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

/* Hardware Milbeaut M-7M Gamma LUTs (GammaService::UpdateParameter @ 0x4032db58) */
#define ISP_GAMMA_Y 0x24123800u

#define W 720u
#define H 480u
#define Y_PITCH 0x780u

/* Curve box on OSD0 (top-right, clear of lvhist bottom-left and starfwhm top-left) */
#define BOX_X 536u
#define BOX_Y 48u
#define BOX_W 168u
#define BOX_H 156u
#define PLOT_X (BOX_X + 20u)
#define PLOT_Y (BOX_Y + 24u)
#define PLOT_S 128u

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

/* Fill curve[0..127] in 0..127. Returns 1 if hardware ISP GammaY LUT was read, 0 if LV CDF fallback. */
static int sample_curve(uint8_t curve[PLOT_S]) {
    /* Try live hardware GammaY LUT first (real camera ISP writes non-zero monotonic curve) */
    const volatile uint8_t *hw = (const volatile uint8_t *)ISP_GAMMA_Y;
    uint32_t nz = 0;
    for (uint32_t i = 0; i < 256u; i += 8u)
        if (hw[i] != 0u) nz++;
    if (nz >= 8u && hw[248] > hw[8]) {
        for (uint32_t i = 0; i < PLOT_S; i++) curve[i] = (uint8_t)(hw[i * 2u] >> 1);
        return 1;
    }
    /* Fallback: compute live cumulative tonal distribution (CDF) from LV Y-plane */
    static uint32_t hist[PLOT_S];
    for (uint32_t i = 0; i < PLOT_S; i++) hist[i] = 0u;
    const uint8_t *yplane = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    uint32_t total = 0u;
    for (uint32_t row = 0; row < H; row += 8u) {
        const volatile uint32_t *p = (const volatile uint32_t *)(yplane + row * Y_PITCH);
        for (uint32_t col = 0; col < W / 4u; col += 2u) {
            uint32_t v = p[col];
            for (int b = 0; b < 4; b++, v >>= 8) {
                hist[(v & 0xFFu) >> 1]++;
                total++;
            }
        }
    }
    if (!total) total = 1u;
    uint32_t acc = 0u;
    for (uint32_t i = 0; i < PLOT_S; i++) {
        acc += hist[i];
        uint32_t yv = udiv(acc * (PLOT_S - 1u), total);
        curve[i] = (uint8_t)(yv >= PLOT_S ? PLOT_S - 1u : yv);
    }
    return 0;
}

static void draw_curve(uint32_t *fb, const uint8_t curve[PLOT_S], int is_hw) {
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0xB0101418u);
    box(fb, BOX_X, BOX_Y, BOX_W, 2u, 0xFF60D8FFu);
    text1(fb, BOX_X + 8u, BOX_Y + 5u, is_hw ? "TONE CURVE (ISP)" : "TONE CURVE (LV)", 0xFF60D8FFu);

    /* Plot background + 4x4 grid */
    box(fb, PLOT_X, PLOT_Y, PLOT_S, PLOT_S, 0xD0181C22u);
    for (uint32_t g = 0; g <= PLOT_S; g += 32u) {
        uint32_t gx = PLOT_X + (g == PLOT_S ? PLOT_S - 1u : g);
        uint32_t gy = PLOT_Y + (g == PLOT_S ? PLOT_S - 1u : g);
        box(fb, gx, PLOT_Y, 1u, PLOT_S, 0xFF38404Cu);
        box(fb, PLOT_X, gy, PLOT_S, 1u, 0xFF38404Cu);
    }
    /* Identity diagonal (linear reference) */
    for (uint32_t i = 0; i < PLOT_S; i += 2u) {
        fb[(PLOT_Y + (PLOT_S - 1u - i)) * W + (PLOT_X + i)] = 0xFF506070u;
    }
    /* Active curve (2px thick, bright cyan/white) */
    uint32_t col = is_hw ? 0xFF60F080u : 0xFFF0F8FFu;
    for (uint32_t i = 0; i < PLOT_S; i++) {
        uint32_t py = PLOT_Y + (PLOT_S - 1u - curve[i]);
        fb[py * W + (PLOT_X + i)] = col;
        if (py > PLOT_Y) fb[(py - 1u) * W + (PLOT_X + i)] = col;
    }
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) {
        api->printf("[TONECURVE] needs loader with spawn_kphb\n");
        return;
    }
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    static uint8_t curve[PLOT_S];
    int mine = 0;
    uint32_t frames = 0u;
    api->printf("[TONECURVE] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(120);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[TONECURVE] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);
        }
        int is_hw = sample_curve(curve);
        draw_curve(fb, curve, is_hw);
        if (++frames == 5u) {
            api->printf("[TONECURVE] drawn 5 frames mode=%s mid=%u\n",
                        is_hw ? "isp" : "lv", (unsigned)curve[PLOT_S / 2u]);
        }
    }
    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    api->free(fb);
    api->printf("[TONECURVE] stopped\n");
}
