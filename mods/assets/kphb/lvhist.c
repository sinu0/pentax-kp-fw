/*
 * Live-view luminance histogram overlay (background KPHB app, started and stopped from the launcher menu).
 *
 * Every 100 ms, while the LCD shows live view (main layer YCbCr 4:2:0, 720x480, luma pitch 0x780), it samples the
 * luma plane the display is showing (address read again each pass: the firmware rotates 4 buffers) and draws a
 * 64-bin histogram on OSD layer 0, which the stock GUI leaves off in live view (it draws on OSD1 above it).
 * Outside live view it hides itself; the GUI switching the layer off with our buffer still on it (it does on entering
 * live view) is undone. Movie live view puts the GUI's own buffer on OSD0 (the 16:9 mask): then the box is drawn into
 * that buffer, but only into one whose box area was fully transparent when first seen, and cleared again on stop.
 * Clipping: the right-most bar turns red when more than 1 % of the samples are at 250 or above.
 * Layer and buffer facts: QEMU traces (2026-11-26); layer order and OSD0 on the real KP are not verified.
 */
#include <stdint.h>
#include "kphb_api.h"

#define LCD_MAIN   0x200C4000u
#define LCD_OSD0   0x200C6000u
#define R(a)       (*(volatile uint32_t *)(a))
#define TRG        0x100u
#define IDT        0x200u
#define TISIZE     0x204u
#define M_ISIZE    0x204u
#define M_YSA0     0x210u
#define M_YHGA     0x240u
#define O_ISIZE0   0x400u
#define O_SA0      0x440u
#define O_HGA0     0x4C0u
#define O_AREN     0x540u

#define W 720u
#define H 480u
#define BINS 64u
#define BOX_X 16u    /* histogram box on the 720x480 layer: bottom left, clear of the AF frame */
#define BOX_Y 296u
#define BOX_W (BINS * 4u + 8u)
#define BOX_H 108u

static const kphb_api_t *api;

static int in_liveview(void) {
    return (R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u &&
           R(LCD_MAIN + M_ISIZE) == ((H << 16) | W) && R(LCD_MAIN + M_YHGA) == 0x780u;
}

static void osd0_show(uint32_t *fb) {
    R(LCD_OSD0 + IDT) = 0u;                       /* RGBA8888 */
    R(LCD_OSD0 + TISIZE) = (H << 16) | W;
    R(LCD_OSD0 + O_ISIZE0) = (H << 16) | W;
    R(LCD_OSD0 + O_HGA0) = W * 4u;
    R(LCD_OSD0 + O_SA0) = (uint32_t)fb;
    R(LCD_OSD0 + O_AREN) = 1u;
    R(LCD_OSD0 + TRG) = 1u;
}

static void box(uint32_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = y; j < y + h; j++)
        for (uint32_t i = x; i < x + w; i++) fb[j * W + i] = c;
}

/* luma histogram of every 4th row and 4th pixel (one word load per 4 pixels, ~21600 words) */
static uint32_t sample(uint32_t hist[BINS]) {
    const uint8_t *y = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    uint32_t n = 0, clip = 0;
    for (uint32_t i = 0; i < BINS; i++) hist[i] = 0;
    for (uint32_t row = 0; row < H; row += 4u) {
        const volatile uint32_t *p = (const volatile uint32_t *)(y + row * 0x780u);
        for (uint32_t col = 0; col < W / 4u; col++) {
            uint32_t v = p[col];
            for (int b = 0; b < 4; b++, v >>= 8) {
                uint32_t l = v & 0xFFu;
                hist[l >> 2]++;
                clip += l >= 250u;
            }
            n += 4;
        }
    }
    return clip * 100u > n ? 1u : 0u;   /* n = 86400: no overflow */
}

/* the Cortex-A9 has no divide instruction and we link no libgcc: shift and subtract */
static uint32_t udiv(uint32_t n, uint32_t d) {
    uint32_t q = 0, r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

/* the box area of a GUI buffer is empty: one see-through value everywhere (the GUI clears to 0x01000000, alpha 1) */
static uint32_t g_empty;
static int box_empty(const uint32_t *b) {
    uint32_t v = b[BOX_Y * W + BOX_X];
    if ((v >> 24) > 1u) return 0;
    for (uint32_t j = BOX_Y; j < BOX_Y + BOX_H; j++)
        for (uint32_t i = BOX_X; i < BOX_X + BOX_W; i++)
            if (b[j * W + i] != v) return 0;
    g_empty = v;
    return 1;
}

/* the GUI's OSD0 buffer while it is a 720x480 RGBA layer with the stock pitch, else 0 */
static uint32_t *stock_osd0(void) {
    if (!(R(LCD_OSD0 + O_AREN) & 1u) || R(LCD_OSD0 + IDT) != 0u || R(LCD_OSD0 + O_ISIZE0) != ((H << 16) | W) ||
        R(LCD_OSD0 + O_HGA0) != W * 4u) return 0;
    return (uint32_t *)R(LCD_OSD0 + O_SA0);
}

static void draw(uint32_t *fb, const uint32_t hist[BINS], uint32_t clipped) {
    uint32_t max = 1;
    for (uint32_t i = 0; i < BINS; i++)
        if (hist[i] > max) max = hist[i];
    uint32_t scale = udiv((BOX_H - 8u) << 16, max);   /* 16.16 bar height per sample */
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0x90000000u);                   /* translucent black, 0xAABBGGRR */
    for (uint32_t i = 0; i < BINS; i++) {
        uint32_t h = (hist[i] * scale) >> 16;
        uint32_t c = (i == BINS - 1u && clipped) ? 0xFF3030FFu : 0xE0F0F0F0u;
        box(fb, BOX_X + 4u + i * 4u, BOX_Y + BOX_H - 4u - h, 3u, h, c);
    }
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) {
        api->printf("[LVHIST] needs a loader with spawn_kphb\n");
        return;
    }
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;                   /* fully transparent */
    api->dcache_clean(fb, W * H * 4u);
    static uint32_t hist[BINS];
    uint32_t *adopted[2] = {0, 0};   /* GUI buffers whose box area we draw in (movie live view) */
    uint32_t n_adopted = 0;
    int mine = 0;
    uint32_t frames = 0;
    api->printf("[LVHIST] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            continue;
        }
        if (!mine && (R(LCD_OSD0 + O_AREN) & 1u) && R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {   /* the GUI uses it */
            uint32_t *sb = stock_osd0();
            if (!sb) continue;
            if (sb != adopted[0] && sb != adopted[1]) {
                if (!box_empty(sb)) continue;   /* something of the GUI's is there: leave it */
                adopted[n_adopted++ & 1u] = sb;
                api->printf("[LVHIST] drawing into the GUI's OSD0 buffer 0x%08x\n", (uint32_t)sb);
            }
            draw(sb, hist, sample(hist));
            if (++frames == 10u) api->printf("[LVHIST] drawn 10 frames\n");
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[LVHIST] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;                                                   /* the stock GUI took the layer */
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);   /* entering live view the GUI switches the back layer off but leaves our buffer on it */
        }
        draw(fb, hist, sample(hist));
        if (++frames == 10u) api->printf("[LVHIST] drawn 10 frames\n");
    }
    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    if (in_liveview()) {   /* still on the movie screen: give the GUI buffers their empty box back */
        for (uint32_t i = 0; i < 2u; i++) {
            if (!adopted[i]) continue;
            box(adopted[i], BOX_X, BOX_Y, BOX_W, BOX_H, g_empty);
            api->dcache_clean(adopted[i] + BOX_Y * W, BOX_H * W * 4u);
        }
    }
    api->free(fb);
    api->printf("[LVHIST] stopped\n");
}
