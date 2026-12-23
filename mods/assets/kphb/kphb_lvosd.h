#ifndef KPHB_LVOSD_H
#define KPHB_LVOSD_H
/* Overlay on OSD layer 0 over still live view, for background apps (the GUI draws on OSD1 above it). */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_hud.h"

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

static inline int in_liveview(void) {
    return (R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u &&
           R(LCD_MAIN + M_ISIZE) == ((H << 16) | W) && R(LCD_MAIN + M_YHGA) == Y_PITCH;
}

static inline void osd0_show(uint32_t *fb) {
    R(LCD_OSD0 + IDT) = 0u;
    R(LCD_OSD0 + TISIZE) = (H << 16) | W;
    R(LCD_OSD0 + O_ISIZE0) = (H << 16) | W;
    R(LCD_OSD0 + O_HGA0) = W * 4u;
    R(LCD_OSD0 + O_SA0) = (uint32_t)fb;
    R(LCD_OSD0 + O_AREN) = 1u;
    R(LCD_OSD0 + TRG) = 1u;
}

static inline uint32_t udiv(uint32_t n, uint32_t d) {
    if (!d) return 0u;
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

static inline void box(uint32_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = y; j < y + h && j < H; j++)
        for (uint32_t i = x; i < x + w && i < W; i++) fb[j * W + i] = c;
}

static inline void text1(uint32_t *fb, uint32_t x, uint32_t y, const char *s, uint32_t c) {
    for (; *s && x + 8u <= W; s++, x += 8u) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (uint32_t r = 0; r < 16u; r++)
            for (uint32_t b = 0; b < 8u; b++)
                if (g[r] & (0x80u >> b)) fb[(y + r) * W + (x + b)] = c;
    }
}

static inline char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static inline char *put_u(char *p, uint32_t v) {
    char tmp[12]; int n = 0;
    do { uint32_t q = udiv(v, 10u); tmp[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
}
static inline char *put_i(char *p, int32_t v) {
    if (v < 0) { *p++ = '-'; v = -v; }
    return put_u(p, (uint32_t)v);
}

static inline char *put_tenths(char *p, uint32_t v10) {
    const uint32_t v = udiv(v10, 10u);
    p = put_u(p, v);
    *p++ = '.';
    return put_u(p, v10 - v * 10u);
}

/* Keep OSD0 on `fb` while live view shows; 0 = no live view, or the GUI uses the layer. Call it every pass. */
static inline int osd0_hold(uint32_t *fb, int *mine) {
    int ours = R(LCD_OSD0 + O_SA0) == (uint32_t)fb, on = R(LCD_OSD0 + O_AREN) & 1u;
    if (!in_liveview() || (on && !ours)) {
        if (*mine && ours) R(LCD_OSD0 + O_AREN) = 0u;
        *mine = 0;
        return 0;
    }
    if (!*mine || !on || (R(LCD_OSD0 + TRG) & 3u) != 3u) osd0_show(fb);   /* the GUI turns the layer off on entering live view */
    *mine = 1;
    return 1;
}

/* The shared box over live view, drawn when it changes; call it every pass. 0 = not on the screen, as osd0_hold */
static inline int hud_show(const kphb_api_t *api, uint32_t *fb, int *mine, uint32_t state, const char *a, const char *b) {
    static char seen[2][HUD_COLS + 1u];
    static uint32_t seen_state;
    const char *const s[2] = {a, b};
    int same = *mine && state == seen_state;
    if (!osd0_hold(fb, mine)) return 0;
    for (uint32_t l = 0; l < 2u; l++)
        for (uint32_t i = 0, end = 0; i < HUD_COLS; i++) {
            const char c = end ? 0 : s[l][i];
            if (!c) end = 1;
            if (seen[l][i] != c) same = 0;
            seen[l][i] = c;
        }
    seen_state = state;
    if (same) return 1;
    hud_paint(fb, HUD_X, HUD_Y, HUD_W, HUD_BG, state, a, b);
    api->dcache_clean(fb + HUD_Y * W, HUD_H * W * 4u);
    return 1;
}

static inline void osd0_release(uint32_t *fb) {
    if (R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
}

#endif
