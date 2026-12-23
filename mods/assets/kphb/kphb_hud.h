#ifndef KPHB_HUD_H
#define KPHB_HUD_H
/* The box every background app shows: a stripe in the colour of the state and two short lines of large text. */
#include <stdint.h>
#include "font8x16.h"

#define HUD_X      16u    /* over live view: bottom left, clear of the camera's icons, level and AF frame */
#define HUD_Y      350u
#define HUD_W      530u
#define HUD_H      80u
#define HUD_COLS   32u    /* characters a line in HUD_W */
#define HUD_BG     0xB8101420u   /* 0xAABBGGRR */

/* the states */
#define HUD_READY  0xFFFFFFFFu   /* waits for a key */
#define HUD_ON     0xFF60E878u   /* works */
#define HUD_REC    0xFF7070FFu   /* takes a picture or records */

/* Each pixel is written once, so the screen never shows a half-drawn box. A see-through box is as wide as its text;
 * an opaque one (over a copy of the camera's screen) always has the width w. fb is 720 pixels wide. */
static inline void hud_paint(uint32_t *fb, uint32_t x0, uint32_t y0, uint32_t w, uint32_t bg, uint32_t state,
                             const char *a, const char *b) {
    const char *const s[2] = {a, b};
    const uint32_t cols = (w - 18u) >> 4;
    uint32_t len[2] = {0u, 0u}, used = w;
    for (uint32_t i = 0; i < 2u; i++) while (len[i] < cols && s[i][len[i]]) len[i]++;
    if (bg >> 24 != 0xFFu) used = (((len[0] > len[1] ? len[0] : len[1]) + 3u) & ~3u) * 16u + 18u;   /* in steps: a counter does not make it jump */
    if (used > w) used = w;
    for (uint32_t y = 0; y < HUD_H; y++) {
        uint32_t *const d = fb + (y0 + y) * 720u + x0;
        const uint32_t line = y >= 40u, r = (y - (line ? 42u : 6u)) >> 1;   /* rows above the text wrap to a big r */
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t col = (x - 14u) >> 4;
            uint32_t c = x >= used ? 0u : x < 6u ? state : bg;
            if (r < 16u && x >= 14u && col < len[line]) {
                unsigned ch = (unsigned char)s[line][col];
                if (ch < 32u || ch > 126u) ch = '?';
                if (g_font8x16[ch - 32u][r] & (0x80u >> (((x - 14u) >> 1) & 7u))) c = line ? 0xFFE8E8E8u : state;
            }
            d[x] = c;
        }
    }
}

#endif
