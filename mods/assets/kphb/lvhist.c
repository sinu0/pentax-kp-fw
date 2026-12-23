/*
 * Live-view waveform overlay (background KPHB app, started and stopped from the launcher menu): brightness bottom to top
 * for every place left to right in the picture, so it shows where something is too bright. The camera has its own
 * histogram, so this app no longer draws one (its name on the card stays LVHIST).
 *
 * Every 100 ms, while the LCD shows live view (main layer YCbCr 4:2:0, 720x480, luma pitch 0x780), it samples the
 * luma plane the display is showing (address read again each pass: the firmware rotates 4 buffers) and draws the
 * waveform on OSD layer 0, which the stock GUI leaves off in live view (it draws on OSD1 above it).
 * Outside live view it hides itself; the GUI switching the layer off with our buffer still on it (it does on entering
 * live view) is undone. Movie live view puts the GUI's own buffer on OSD0 (the 16:9 mask): then the box is drawn into
 * that buffer, but only into one whose box area was fully transparent when first seen, and cleared again on stop.
 * Grey lines at 0, 25, 50, 75 and 100 %; samples at 250 or above are red.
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
#define COLS 256u
#define ROWS 128u    /* two luma levels each */
#define BOX_X 16u    /* the box on the 720x480 layer: bottom left, clear of the AF frame */
#define BOX_Y 268u
#define BOX_W (COLS + 8u)
#define BOX_H (ROWS + 8u)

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

/* samples of each brightness (0 = darkest) in each column; every 4th row, 256 places across: 30720 samples */
static uint8_t wave[ROWS][COLS];

static void sample(void) {
    const uint8_t *y = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    for (uint32_t i = 0; i < ROWS; i++)
        for (uint32_t c = 0; c < COLS; c++) wave[i][c] = 0;
    for (uint32_t row = 0; row < H; row += 4u) {
        const volatile uint8_t *p = (const volatile uint8_t *)(y + row * 0x780u);
        for (uint32_t c = 0; c < COLS; c++) wave[p[c * 45u >> 4] >> 1][c]++;   /* 45/16 = 720/256; at most 120 */
    }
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

static void draw(uint32_t *fb) {
    sample();
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0x90000000u);                   /* translucent black, 0xAABBGGRR */
    for (uint32_t i = 0; i < 5u; i++) box(fb, BOX_X + 4u, BOX_Y + 3u + i * (ROWS / 4u), COLS, 1u, 0x90808080u);
    for (uint32_t i = 0; i < ROWS; i++) {
        uint32_t *d = fb + (BOX_Y + BOX_H - 5u - i) * W + BOX_X + 4u;
        for (uint32_t c = 0; c < COLS; c++) {
            uint32_t n = wave[i][c];
            if (!n) continue;
            uint32_t v = n > 10u ? 255u : 95u + n * 16u;                /* one sample in 120 can be seen, a flat area is full */
            d[c] = i >= 125u ? 0xFF3030FFu : 0xE0000000u | v << 16 | v << 8 | v;
        }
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
            draw(sb);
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
        draw(fb);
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
