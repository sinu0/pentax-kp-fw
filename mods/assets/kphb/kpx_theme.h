/*
 * KPx themes, shared by the launcher (menu.c) and the apps' own screens: KPHB\THEME.CFG names one, an app reads it
 * at start (kpx_theme_load) and draws in the same colours. With "mixed" an app takes the mods tab's palette (the
 * tab it is started from).
 */
#ifndef KPX_THEME_H
#define KPX_THEME_H
#include <stdint.h>
#include "kphb_api.h"

/* Themes (KPHB\THEME.CFG holds the cfg name; no file or an unknown name = the first). Black ground, the text in one
 * colour and its darker steps, white as the accent (selection, trim); colour only with a meaning. 0xAABBGGRR. */
#define RGB(r, g, b) (0xFF000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
typedef struct {
    const char *cfg, *name;
    uint32_t bg, panel, line, muted, dim, text, hi, trim, mark, ok;
} theme_t;
static const theme_t THEMES[] = {
    /* text #3CF5C8; dim 65 %, muted 35 %, line 25 % of it */
    {"mint", "electric mint", RGB(0, 0, 0), RGB(10, 10, 10), RGB(0x0F, 0x3D, 0x32), RGB(0x15, 0x56, 0x46),
     RGB(0x27, 0x9F, 0x82), RGB(0x3C, 0xF5, 0xC8), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
     RGB(255, 255, 255)},
    /* text #FF91A4 */
    {"pink", "baby pink", RGB(0, 0, 0), RGB(10, 10, 10), RGB(0x40, 0x24, 0x29), RGB(0x59, 0x33, 0x39),
     RGB(0xA6, 0x5E, 0x6B), RGB(0xFF, 0x91, 0xA4), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
     RGB(255, 255, 255)},
    /* text #008CFF; dim 75 %: at 65 % the blue is too dark on black */
    {"blue", "plasma blue", RGB(0, 0, 0), RGB(10, 10, 10), RGB(0x00, 0x23, 0x40), RGB(0x00, 0x3D, 0x70),
     RGB(0x00, 0x69, 0xBF), RGB(0x00, 0x8C, 0xFF), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
     RGB(255, 255, 255)},
    /* text #FFD60A, a warm signal yellow */
    {"yellow", "signal yellow", RGB(0, 0, 0), RGB(10, 10, 10), RGB(0x40, 0x35, 0x03), RGB(0x59, 0x4B, 0x04),
     RGB(0xA6, 0x8B, 0x07), RGB(0xFF, 0xD6, 0x0A), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
     RGB(255, 255, 255)},
    /* the first look: deep blue-black, indigo hairlines, an aqua selection, a little pink trim, yellow for unsaved */
    {"midnight", "midnight", 0xFF120A0Au, 0xFF1A0F0Fu, 0xFF4A2626u, 0xFF885A5Eu, 0xFFC8969Au, 0xFFFFE6E8u,
     0xFFFFF000u, 0xFFD62BFFu, 0xFF00F2FFu, 0xFF6EAE5Fu},
    /* mixed: one of the others per tab (TAB_PALETTE); these values only stand in */
    {"mixed", "mixed", RGB(0, 0, 0), RGB(10, 10, 10), RGB(0x0F, 0x3D, 0x32), RGB(0x15, 0x56, 0x46),
     RGB(0x27, 0x9F, 0x82), RGB(0x3C, 0xF5, 0xC8), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
     RGB(255, 255, 255)},
};
#define N_THEMES ((int)(sizeof(THEMES) / sizeof(THEMES[0])))
#define THEME_CFG "C:\\KPHB\\THEME.CFG"
#define THEME_YELLOW 3
#define THEME_MIDNIGHT 4
#define THEME_MIXED 5
/* the accent (the "*" of a 3D LUT look): the opposite colour of each theme, in THEMES order */
static const uint32_t ACCENT[] = {RGB(0xFF, 0xD6, 0x0A), RGB(0x00, 0x8C, 0xFF), RGB(0xFF, 0xD6, 0x0A),
                                  RGB(0x00, 0x8C, 0xFF), RGB(0xFF, 0x2B, 0xD6), RGB(0xFF, 0xD6, 0x0A)};
typedef char accent_size_check[sizeof(ACCENT) / sizeof(ACCENT[0]) == N_THEMES ? 1 : -1];
#define THEME_MODS_PALETTE 0   /* menu.c TAB_PALETTE[TAB_MODS]: electric mint */

/* The theme KPHB\THEME.CFG names (no file or an unknown word = the first; older cards: NEON.ON = midnight, mixed2 =
 * mixed). Every byte of the word must match a cfg name. */
__attribute__((unused)) static int kpx_theme_read(const kphb_api_t *api) {
    char b[16];
    uint32_t h = 0, size = 0, n = 0;
    if (!api->file_open(THEME_CFG, KPHB_O_RDONLY, &h)) {
        if (api->file_open("C:\\KPHB\\NEON.ON", KPHB_O_RDONLY, &h)) {
            api->file_close(h);
            return THEME_MIDNIGHT;
        }
        return 0;
    }
    api->file_size(h, &size);
    if (size >= sizeof(b)) size = sizeof(b) - 1u;
    if (!api->file_read(h, b, size)) size = 0;
    api->file_close(h);
    b[size] = 0;
    while (b[n] > ' ') n++;
    for (int i = 0; i < N_THEMES; i++) {
        const char *c = THEMES[i].cfg;
        uint32_t k = 0;
        while (k < n && c[k] && c[k] == b[k]) k++;
        if (k == n && !c[k]) return i;
    }
    if (n == 6u && b[0] == 'm' && b[1] == 'i' && b[2] == 'x' && b[3] == 'e' && b[4] == 'd' && b[5] == '2') return THEME_MIXED;
    return 0;
}

/* For an app: the palette to draw with, and its accent */
__attribute__((unused)) static const theme_t *kpx_pal = &THEMES[0];
__attribute__((unused)) static uint32_t kpx_accent;
__attribute__((unused)) static void kpx_theme_load(const kphb_api_t *api) {
    int t = kpx_theme_read(api);
    if (t == THEME_MIXED) t = THEME_MODS_PALETTE;
    kpx_pal = &THEMES[t];
    kpx_accent = ACCENT[t];
}
#endif
