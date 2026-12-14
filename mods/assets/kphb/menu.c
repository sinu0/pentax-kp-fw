/*
 * KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + an AF button (AF, AF mode, AF area) held for 300 ms (not while the shutter is pressed) opens the menu: the stock
 * camera tasks are paused (api->camera_pause), the menu draws on its own OSD1 buffer, and closes with MENU, ERASE, a
 * half-press of the shutter (or the power switch) back to the camera. It opens with the tab bar focused: LEFT/RIGHT
 * change the tab, DOWN or OK go into the list, UP from the first row goes back to the tab bar; INFO is the next tab.
 * Each list tab holds rows of any kind (build_rows): apps of C:\KPHB\APPS.INI (OK runs one full screen and comes
 * back, api->exec_kphb; a bg=1 app is an overlay, OK starts and stops it, api->spawn_kphb, its box filled while it
 * runs), runtime mods of C:\KPHB\MODS.INI (OK on/off, LEFT/RIGHT value, the file written at once, patcher.kphb
 * applies it at the next start; lines it does not know are kept) and the menu's own settings:
 *   views:        overlays (APPS.INI tab=views, or bg=1 without a tab=) and the zebra mods.
 *   looks:        look set, strength (KPHB\STYLE.CFG), 3D LUTs (KPHB\LUT.OFF), all at once; the image mods.
 *   experimental: what moves the focus / AF / SR hardware or is untested: tab=experimental apps (and bg=0 apps
 *                 without a tab=), the AF, astro tracking, bitrate and time limit mods.
 *   settings:     menu theme (KPHB\THEME.CFG, no file = electric mint), mods at boot (KPHB\MODS.OFF = off), the
 *                 DebugMode label (on/off = debug_banner), USB as stock, tab=settings apps.
 *   about:        read only, in italic: the film per Custom Image style, board version, uptime, a key tester.
 *   crash:        only while C:\KPHB\CRASH.TXT (the agent's exception catcher) has a record; OK deletes it. When the
 *                 agent catches a fault (it parks the faulting task, the camera runs on) the menu opens here.
 * Older cards: KPHB\NEON.ON (and no THEME.CFG) = the midnight theme, the look it used to pick.
 * Needs KPHB API v2 (loader_ram.bin).
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

#define W        KPHB_LCD_W
#define H        KPHB_LCD_H
#define MAX_APPS 20
#define VIS_ROWS 6
#define HOLD_MS  300u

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
#define THEME_MIDNIGHT 3
#define THEME_MIXED 4
static int theme;     /* the chosen one */
static int palette;   /* the one drawn with: the chosen one, or with mixed the tab's (draw) */
#define T        (&THEMES[palette])
#define C_BG     (T->bg)
#define C_PANEL  (T->panel)
#define C_LINE   (T->line)
#define C_MUTED  (T->muted)   /* decoration only, never information */
#define C_DIM    (T->dim)
#define C_TEXT   (T->text)
#define C_DARK   (T->bg)      /* text on the selection */
#define C_HI     (T->hi)      /* the selection */
#define C_TRIM   (T->trim)    /* name and frame corners */
#define C_MARK   (T->mark)    /* edited, not saved */
#define C_OK     (T->ok)
#define C_ERR    RGB(0xFF, 0x50, 0x50)
#define C_LUT    0xFF50C0FFu  /* amber: a look that is a 3D LUT alone (about tab) */
#define C_WHITE  0xFFF0F0F0u   /* blue screen only */

/* layout: header, tabs, the framed panel with VIS_ROWS rows, then the console (the bottom third: help and status in
 * the large font) */
#define TAB_Y    44
#define PANEL_Y  90
#define PANEL_H  222
#define CON_Y    322
#define CON_LINE 30
#define CON_CHARS 43
#define ROW_Y    95
#define ROW_H    34

static const kphb_api_t *api;
static uint32_t *fb;        /* the buffer being drawn: never the one on screen */
static uint32_t *bufs[2], *shown;
static uint32_t retakes;   /* times OSD1 was found on another buffer (a stock flip): logged at close */

/* The tabs. The list tabs hold rows of any kind (apps, mods, settings); about and crash draw their own page. */
enum { TAB_VIEWS, TAB_LOOKS, TAB_EXP, TAB_SETUP, TAB_INFO, TAB_CRASH, N_TAB_IDS, TAB_NONE = 0xFF };
static const char *const TABS[N_TAB_IDS] = {"views", "looks", "exp", "setup", "info", "crash"};
static const char *const TAB_NAME[N_TAB_IDS] = {"views", "looks", "experimental", "settings", "info", "crash"};
/* the mixed theme: views electric mint, looks baby pink, experimental plasma blue, settings midnight, info mint, crash
 * baby pink */
static const uint8_t TAB_PALETTE[N_TAB_IDS] = {0, 1, 2, THEME_MIDNIGHT, 0, 1};
/* the console's text while the tab bar has the focus */
static const char *const TAB_DESC[N_TAB_IDS] = {
    "Live view extensions and zebra. OK starts an overlay, it shows in live view; OK again stops it.",
    "The looks of the Custom Image presets: look set, strength, 3D LUTs, and the image mods.",
    "Untested on a camera, or it drives the focus, AF or SR hardware. Try one at a time; a hang needs a battery pull.",
    "Menu theme, mods at boot, the DebugMode label and USB. Every change is saved at once.",
    "The look of each Custom Image preset, the board and a key tester. Read only.",
    "The fault the agent caught last. OK deletes CRASH.TXT.",
};
static int n_tabs;   /* 6 while there is a crash record (or was, at open), else 5 */

typedef struct {
    char name[24];
    char bin[64];
    char desc[64];
    int bg;        /* bg=1: runs in the background beside the camera (overlays) */
    uint8_t tab;   /* tab=views|experimental|settings; without it: views for bg=1, else experimental */
} app_t;

static app_t apps[MAX_APPS];
static int n_apps;
static int running = -1;   /* the overlay this menu started and has not stopped (overlays never end by themselves) */
static char status[48];
static char crash[1024];   /* the last [CRASH] record */
static int bsod;           /* the menu was opened by a caught fault: a blue screen until a key */
#define C_BSOD   0xFFAA0000u   /* 0xAABBGGRR: the classic #0000AA */

/* Set by AGENT.KPHB's exception catcher in api->shared (KPHB_SH_CRASH_*): magic, sequence, record text */
#define CRASH_MAGIC 0x5352434Bu

static const struct { uint8_t id; const char *name; } KEYS[] = {
    {KPHB_KEY_OK, "OK"}, {KPHB_KEY_LEFT, "LEFT"}, {KPHB_KEY_RIGHT, "RIGHT"}, {KPHB_KEY_UP, "UP"},
    {KPHB_KEY_DOWN, "DOWN"}, {KPHB_KEY_INFO, "INFO"}, {KPHB_KEY_LIVE, "LV"}, {KPHB_KEY_AFMODE, "AFMODE"},
    {KPHB_KEY_ERASE, "ERASE"}, {KPHB_KEY_RAW, "RAW"}, {KPHB_KEY_MOVIE, "MOVIE"}, {KPHB_KEY_GREEN, "GREEN"},
    {KPHB_KEY_AFSTART, "AF"}, {KPHB_KEY_SWS, "HALF"}, {KPHB_KEY_SWR, "SHUTTER"}, {KPHB_KEY_MENU, "MENU"},
    {KPHB_KEY_DISP, "PLAY"}, {KPHB_KEY_LIGHT, "LIGHT"}, {KPHB_KEY_GPS, "GPS"}, {KPHB_KEY_DOOR, "DOOR"},
};
#define N_KEYS (sizeof(KEYS) / sizeof(KEYS[0]))

/* --- MODS.INI (keys and ranges as patcher.c accepts them) --- */

typedef struct {
    const char *key, *label;
    int16_t min, max, step, def;
    const char *const *choices;  /* optional labels for (val - min); NULL = numeric */
    uint8_t is_text;             /* 1: MODS.INI stores choices[val - min] instead of integer */
} mod_def_t;

static const char *const EYE_CHOICES[]    = {"right", "left"};
static const char *const BANNER_CHOICES[] = {".", "none"};
static const char *const CIM_CHOICES[]    = {"satobi", "harubeni", "katen", "kyushu", "fuyuno", "gold"};
static const char *const MONO_CHOICES[]   = {"std", "hard", "soft", "red", "orange", "yellow"};
static const char *const AFC_CHOICES[]    = {"1:sticky", "2:calm", "3:stock", "4:fast", "5:snappy"};
static const char *const CROP_CHOICES[]   = {"1.3x", "1.7x"};

/* by group (MOD_GROUP); MODS.INI is written in this order, read in any */
static const mod_def_t MODS[] = {
    /* image */
    {"custom_image_radiant","Radiant -> KF",      0,    5,  1,    0, CIM_CHOICES, 1},     /* 6 KF v1.33 looks */
    {"custom_image_mono",   "Muted -> Mono",      0,    5,  1,    1, MONO_CHOICES, 1},    /* K-3 III Mono / filters */
    {"crop_43_mode",        "Crop 4:3 ->",        0,    1,  1,    1, CROP_CHOICES, 1},    /* K-3 III 1.3x / 1.7x */
    /* af */
    {"afc_sensitivity",     "AF.C Sensitivity",   1,    5,  1,    5, AFC_CHOICES, 0},     /* K-3 III 5-level AF.C */
    {"lv_af_speed",         "LV AF speed",     5000,12000,500, 9000, 0, 0},               /* still LV screw-drive */
    {"eye_af_side",         "Eye AF (LV face)",   1,    2,  1,    1, EYE_CHOICES, 0},     /* off = stock auto */
    {"focus_limit_pulses",  "Focus Limit pls",  500,16000,500, 3000, 0, 0},               /* universal AF limiter */
    /* video */
    {"bitrate_factor_pct",  "Bitrate %",        100,  200, 10,  150, 0, 0},
    {"no_25min_limit",      "No 25 min limit",    1,    1,  1,    1, 0, 0},
    {"zebra_high",          "Zebra high",       200,  255,  5,  235, 0, 0},
    {"zebra_low",           "Zebra low",          0,   64,  4,   16, 0, 0},
    {"movie_af_speed",      "Movie AF speed",   400, 2500, 50, 1250, 0, 0},
    {"movie_af_wobble_pct", "Movie AF wobble %", 25,  150,  5,   75, 0, 0},
    /* astro */
    {"astrotracer_speed_pct","AstroTracer %",    25,  100, 25,   50, 0, 0},               /* 50 = Type 2 half-speed */
    /* system */
    {"usb_normal",          "USB as stock",       1,    1,  1,    1, 0, 0},               /* MSC/PTP instead of "PC DEBUG" */
    {"debug_banner",        "DebugMode label",    0,    1,  1,    0, BANNER_CHOICES, 1},  /* text value */
};
#define N_MODS ((int)(sizeof(MODS) / sizeof(MODS[0])))
/* The tab of each mod: the image ones under looks, zebra under views, focus / AF / astro tracking and the video
 * bitrate and time limit (heat, the AF and SR motors) under experimental, USB under settings. debug_banner is the
 * settings row "DebugMode label" (on/off), not a row of its own. */
static const uint8_t MOD_TAB[] = {TAB_LOOKS, TAB_LOOKS, TAB_LOOKS, TAB_EXP, TAB_EXP, TAB_EXP, TAB_EXP, TAB_EXP, TAB_EXP,
                                  TAB_VIEWS, TAB_VIEWS, TAB_EXP, TAB_EXP, TAB_EXP, TAB_SETUP, TAB_NONE};
typedef char mod_tab_size_check[sizeof(MOD_TAB) / sizeof(MOD_TAB[0]) == N_MODS ? 1 : -1];
#define MOD_DEBUG (N_MODS - 1)   /* debug_banner: choices ".", "none"; on with "none" = no label */
/* the console's text for each mod (" Applies after a restart." follows) */
static const char *const MOD_HELP[] = {
    "Radiant becomes one of the six Pentax KF looks: Satobi, Harubeni, Katen, Kyushu, Fuyuno or Gold.",
    "Muted becomes a K-3 III monochrome: standard, hard, soft, or with a red, orange or yellow filter.",
    "The 4:3 crop setting becomes a 1.3x or 1.7x crop, as on the K-3 III.",
    "AF.C tracking in five steps, from sticky (holds through obstacles) to snappy (jumps to new subjects).",
    "Live view contrast AF speed with screw-drive lenses. Higher is faster, but may hunt.",
    "Live view face detection focuses on the right or the left eye. Off: the camera picks.",
    "How far the AF may drive the lens, in motor pulses, so it does not hunt through the whole range.",
    "Movie bitrate in % of stock: more detail, bigger files. The card must keep up.",
    "Movies keep recording past the 25 minute stop. Watch the heat.",
    "Zebra stripes in live view on highlights at or above this level (0-255).",
    "Zebra stripes in live view on shadows at or below this level (0-255).",
    "How fast the AF moves the focus while a movie records.",
    "How far the movie AF wobbles the focus to find its direction, in % of stock.",
    "AstroTracer speed in % of the sky's motion. 50: half speed, sharp landscape and stars in one shot.",
    "With a USB cable in, the camera is a normal drive or PTP device instead of PC DEBUG.",
    "The DebugMode label.",
};
typedef char mod_help_size_check[sizeof(MOD_HELP) / sizeof(MOD_HELP[0]) == N_MODS ? 1 : -1];
#define MODS_HEADER "# Pentax KP fw 1.31 runtime mods (applied in RAM at boot, zero NAND writes)"

static uint8_t mod_on[N_MODS];
static int16_t mod_val[N_MODS];
static uint8_t saved_on[N_MODS];    /* what MODS.INI holds: a difference is shown as unsaved */
static int16_t saved_val[N_MODS];
static char mods_extra[2048];   /* the lines of MODS.INI that are not ours, kept as they were */
static uint32_t extra_len;

/* --- text and drawing --- */

static void copy_str(char *dst, const char *src, uint32_t n, uint32_t max) {
    uint32_t i = 0;
    for (; i < n && i + 1 < max && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static char *put_u(char *p, uint32_t v) {
    char tmp[11];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}

static char *put_s(char *p, const char *s) {
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}

static int str_eq_n(const char *a, const char *b, uint32_t n) {   /* a[0..n) == the whole of b */
    uint32_t i = 0;
    for (; i < n && b[i] && a[i] == b[i]; i++) {}
    return i == n && !b[i];
}

static int starts(const char *s, const char *prefix) {
    while (*prefix)
        if (*s++ != *prefix++) return 0;
    return 1;
}

static int parse_int(const char *s, uint32_t n) {
    int v = 0;
    for (uint32_t i = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    return v;
}

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h && j < (int)H; j++)
        for (int i = x; i < x + w && i < (int)W; i++) fb[j * (int)W + i] = c;
}

/* the menu's own zero, a narrow oval: the font's has a bar across and reads as 8 */
static const unsigned char ZERO[16] = {0, 0, 0, 0x18, 0x3c, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3c, 0x18, 0, 0, 0, 0};

/* text at scale s (2: 16x32 cells, 45 per line); returns the x after it. lower: show ASCII in lower case (drawing only:
 * the strings keep their case, MODS.INI stores some of them). italic: the rows are sheared, the upper ones further right
 * (up to 3*sc px past the last cell) */
static int glyphs(int x, int y, const char *s, uint32_t c, int sc, int lower, int italic) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        if (lower && ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        const unsigned char *g = ch == '0' ? ZERO : g_font8x16[ch - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc + (italic ? ((15 - r) >> 2) * sc : 0), y + r * sc, sc, sc, c);
    }
    return x;
}

static int text(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 0, 0); }
static int label(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 1, 0); }
/* italic = read only (the Info tab); upright = something OK / LEFT / RIGHT changes */
static int slant(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 1, 1); }

/* The header's KPX+: heavy geometric letters, italic, the X's down stroke with an inline stripe. Runs per row (count,
 * then start/length pairs), made with PIL. */
#define LOGO_W 116
#define LOGO_H 30
static const uint8_t LOGO_RUNS[] = {6,9,7,28,9,40,17,66,7,75,5,84,9,6,9,7,27,9,40,19,67,6,76,4,83,9,6,9,7,26,9,40,20,67,7,76,5,83,9,6,8,7,24,9,39,21,67,6,76,4,81,9,5,8,7,23,9,39,21,68,6,77,13,7,8,7,22,9,39,9,53,8,68,7,77,12,106,6,7,8,7,21,9,39,8,54,7,69,6,78,10,106,6,7,7,7,19,9,38,7,53,7,68,7,77,10,105,6,7,7,7,18,9,38,7,53,7,69,6,77,9,105,6,6,7,7,17,9,38,7,53,7,70,16,105,6,6,7,7,16,9,38,7,53,7,70,15,105,6,5,6,17,37,7,52,7,70,13,104,6,5,6,16,37,7,52,7,70,14,98,18,6,6,7,14,9,37,8,51,8,71,13,98,18,5,6,7,15,9,37,22,72,13,98,18,5,5,7,15,9,36,21,71,14,97,18,6,5,7,15,9,36,20,70,9,81,4,97,18,6,5,7,17,8,36,19,70,9,81,5,97,18,6,5,7,17,9,36,18,69,10,82,4,103,7,6,4,7,17,9,35,8,67,12,82,4,102,6,6,4,7,18,8,35,7,67,13,82,5,102,6,6,4,7,18,9,35,7,66,14,83,4,102,6,6,4,7,19,9,35,7,66,15,83,5,102,6,7,3,7,19,8,34,7,64,9,74,6,83,4,101,6,7,3,7,19,9,34,7,63,10,75,6,84,4,101,6,6,3,7,20,9,34,7,63,9,75,7,84,5,6,3,7,21,9,34,7,62,9,76,6,85,4,6,2,7,20,9,33,7,61,9,75,7,84,5,6,2,7,21,9,33,7,60,9,76,6,85,4,6,2,7,21,10,33,7,59,10,77,6,86,4};
static int logo(int x, int y, uint32_t c) {
    const uint8_t *q = LOGO_RUNS;
    for (int r = 0; r < LOGO_H; r++)
        for (int n = *q++; n > 0; n--, q += 2) fill(x + q[0], y + r, q[1], 1, c);
    return x + LOGO_W;
}

static void box(int x, int y, int w, int h, uint32_t c, int t) {
    fill(x, y, w, t, c);
    fill(x, y + h - t, w, t, c);
    fill(x, y, t, h, c);
    fill(x + w - t, y, t, h, c);
}

/* a bright L in each corner of a frame */
static void corners(int x, int y, int w, int h, uint32_t c) {
    for (int i = 0; i < 4; i++) {
        int rx = i & 1, by = i >> 1;
        fill(rx ? x + w - 14 : x, by ? y + h - 2 : y, 14, 2, c);
        fill(rx ? x + w - 2 : x, by ? y + h - 14 : y, 2, 14, c);
    }
}

static int mod_changed(int i) { return mod_on[i] != saved_on[i] || mod_val[i] != saved_val[i]; }

static void mark_saved(void) {
    for (int i = 0; i < N_MODS; i++) {
        saved_on[i] = mod_on[i];
        saved_val[i] = mod_val[i];
    }
}

static uint32_t status_color(void) {
    if (starts(status, "failed") || starts(status, "could not") || starts(status, "another") ||
        starts(status, "power cycle") || starts(status, "saved, but")) return C_ERR;
    if (starts(status, "started") || starts(status, "saved") || starts(status, "3D LUTs") ||
        starts(status, "theme") || starts(status, "look set") || starts(status, "strength") || starts(status, "mods o"))
        return C_OK;
    return C_TEXT;
}

/* double buffered: draw() fills the hidden buffer, show() puts it on screen in one register update */
static void show(void) {
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
    shown = fb;
}

/* Keep OSD1 on our buffer: something outside the paused tasks may still flip it to a stock buffer. */
static void keep_osd(void) {
    if (shown && api->osd_get_fb(0, 0, 0) != (uint32_t)shown) {
        api->osd_set_fb((uint32_t)shown, W, H, KPHB_LCD_PITCH);
        retakes++;
    }
}

/* what the info tab shows: uptime seconds and the held keys; it is redrawn only when this changes */
static uint32_t info_state(void) {
    uint32_t s = api->ticks_ms() / 1000u;
    for (uint32_t i = 0; i < N_KEYS; i++)
        if (api->key_is_down(KEYS[i].id)) s ^= 1u << (i + 12u);
    return s;
}

/* --- APPS.INI --- */

static void load_apps(void) {
    static char buf[4096];
    uint32_t h = 0, size = 0;
    n_apps = 0;
    if (!api->file_open("C:\\KPHB\\APPS.INI", KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size > sizeof(buf) - 1u) size = sizeof(buf) - 1u;
    if (!api->file_read(h, buf, size)) size = 0;
    api->file_close(h);
    buf[size] = 0;
    app_t *cur = 0;
    for (char *line = buf; *line;) {
        char *end = line;
        while (*end && *end != '\n') end++;
        uint32_t len = (uint32_t)(end - line);
        if (len && line[len - 1] == '\r') len--;
        if (len >= 2 && line[0] == '[' && line[len - 1] == ']') {
            cur = n_apps < MAX_APPS ? &apps[n_apps++] : 0;
            if (cur) {
                copy_str(cur->name, line + 1, len - 2, sizeof(cur->name));
                cur->bin[0] = cur->desc[0] = 0;
                cur->bg = 0;
                cur->tab = TAB_NONE;
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len > 4 && starts(line, "tab=")) {
            cur->tab = str_eq_n(line + 4, "views", len - 4) ? TAB_VIEWS
                     : str_eq_n(line + 4, "settings", len - 4) ? TAB_SETUP
                     : (str_eq_n(line + 4, "experimental", len - 4) || str_eq_n(line + 4, "exp", len - 4)) ? TAB_EXP
                     : TAB_NONE;   /* "tools" (older cards) and unknown: by bg= */
        } else if (cur && len >= 4 && line[0] == 'b' && line[1] == 'g' && line[2] == '=') {
            cur->bg = line[3] == '1';
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
    for (int i = 0; i < n_apps; i++)
        if (apps[i].tab == TAB_NONE) apps[i].tab = apps[i].bg ? TAB_VIEWS : TAB_EXP;
    api->printf("[MENU] %d apps in APPS.INI\n", n_apps);
}

/* --- FILMS.TXT (kp2/tools/kpfilms.py): "<style>  -> <film>  (details)" per line --- */

/* The styles in the order of the camera's Custom Image menu (not the order of the internal preset ids) */
static const char *const STYLES[] = {"Bright", "Natural", "Portrait", "Landscape", "Vibrant", "Radiant", "Muted",
                                     "Flat", "Bleach Bypass", "Reversal Film", "Monochrome", "Cross Processing"};
#define N_STYLES ((int)(sizeof(STYLES) / sizeof(STYLES[0])))
static char films[N_STYLES][52];
static uint8_t film_lut_only[N_STYLES];   /* the look is a 3D LUT alone ("(Adobe ..."): stock with LUTs off */
static int n_films;                       /* -1: no FILMS.TXT on the card */

/* --- look set and strength (agent `style`; KPHB\STYLE.CFG = "<set> <pct>", no file = film 100) --- */
#define STYLE_CFG "C:\\KPHB\\STYLE.CFG"
#define STYLE_N   5
static const char *const STYLE_CFG_NAME[STYLE_N] = {"stock", "film", "modern", "adobe", "kf"};
static const char *const STYLE_LABEL[STYLE_N] = {"pentax", "film", "modern", "adobe", "pentax kf"};
static const char *const STYLE_LIST[STYLE_N] = {0, "C:\\KPHB\\FILMS.TXT", "C:\\KPHB\\MODERN\\FILMS.TXT",
                                                "C:\\KPHB\\ADOBE\\FILMS.TXT", "C:\\KPHB\\KF\\FILMS.TXT"};
static uint8_t style_set = 1, style_pct = 100, style_have[STYLE_N];

static void load_style(void) {
    char b[24];
    uint32_t h = 0, size = 0;
    style_set = 1;
    style_pct = 100;
    for (int i = 0; i < STYLE_N; i++) {   /* pentax needs no files; the others only with their list on the card */
        style_have[i] = i == 0;
        if (i && api->file_open(STYLE_LIST[i], KPHB_O_RDONLY, &h)) {
            api->file_close(h);
            style_have[i] = 1;
        }
    }
    if (!api->file_open(STYLE_CFG, KPHB_O_RDONLY, &h)) {
        if (!style_have[style_set]) style_set = 0;   /* no film set on the card: the camera's own */
        return;
    }
    api->file_size(h, &size);
    if (size >= sizeof(b)) size = sizeof(b) - 1u;
    if (!api->file_read(h, b, size)) size = 0;
    api->file_close(h);
    b[size] = 0;
    const char *v = b;
    while (*v && *v != ' ') v++;
    for (int i = 0; i < STYLE_N; i++)
        if (str_eq_n(b, STYLE_CFG_NAME[i], (uint32_t)(v - b))) style_set = (uint8_t)i;
    while (*v == ' ') v++;
    uint32_t n = 0;
    while (v[n] >= '0' && v[n] <= '9') n++;
    if (n) {
        int pct = parse_int(v, n);
        style_pct = (uint8_t)(pct > 100 ? 100 : pct);
    }
}

static void load_films(void) {
    static char buf[4096];
    uint32_t h = 0, size = 0;
    n_films = -1;
    for (int i = 0; i < N_STYLES; i++) films[i][0] = film_lut_only[i] = 0;
    if (!style_set) {   /* pentax: every style is the camera's own */
        n_films = 0;
        return;
    }
    if (!api->file_open(STYLE_LIST[style_set], KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size > sizeof(buf) - 1u) size = sizeof(buf) - 1u;
    if (!api->file_read(h, buf, size)) size = 0;
    api->file_close(h);
    buf[size] = 0;
    n_films = 0;
    for (char *line = buf; *line;) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char next = *end;
        *end = 0;
        for (int i = 0; i < N_STYLES; i++) {
            if (!starts(line, STYLES[i])) continue;
            const char *v = line;
            for (const char *q = STYLES[i]; *q; q++) v++;
            while (*v == ' ') v++;
            if (!starts(v, "->") || films[i][0]) continue;
            v += 2;
            while (*v == ' ') v++;
            uint32_t n = 0;
            while (v[n] && !(v[n] == ' ' && v[n + 1] == ' ')) n++;
            copy_str(films[i], v, n, sizeof(films[i]));
            for (v += n; *v; v++)
                if (starts(v, "(lut only") || starts(v, "(Adobe")) film_lut_only[i] = 1;   /* "(Adobe": older files */
            n_films++;
        }
        line = next ? end + 1 : end;
    }
    api->printf("[MENU] %d films in FILMS.TXT\n", n_films);
}

static void load_mods(void) {
    static char buf[4096];
    uint32_t h = 0, size = 0;
    for (int i = 0; i < N_MODS; i++) {
        mod_on[i] = 0;
        mod_val[i] = MODS[i].def;
    }
    extra_len = 0;
    if (!api->file_open("C:\\KPHB\\MODS.INI", KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size > sizeof(buf) - 1u) size = sizeof(buf) - 1u;
    if (!api->file_read(h, buf, size)) size = 0;
    api->file_close(h);
    buf[size] = 0;
    for (char *line = buf; *line;) {
        char *end = line;
        while (*end && *end != '\n') end++;
        uint32_t len = (uint32_t)(end - line);
        if (len && line[len - 1] == '\r') len--;
        int off = line[0] == '#', known = 0;
        uint32_t eq = (uint32_t)off;
        while (eq < len && line[eq] != '=') eq++;
        for (int i = 0; eq < len && i < N_MODS; i++) {
            if (!str_eq_n(line + off, MODS[i].key, eq - (uint32_t)off)) continue;
            known = 1;
            mod_on[i] = !off;
            const char *v = line + eq + 1;
            uint32_t vn = len - eq - 1;
            if (MODS[i].is_text && MODS[i].choices) {
                int matched = MODS[i].def;
                for (int c = MODS[i].min; c <= MODS[i].max; c++) {
                    if (str_eq_n(v, MODS[i].choices[c - MODS[i].min], vn)) { matched = c; break; }
                }
                mod_val[i] = (int16_t)matched;
            } else {
                mod_val[i] = (int16_t)parse_int(v, vn);
            }
            if (mod_val[i] < MODS[i].min || mod_val[i] > MODS[i].max) mod_val[i] = MODS[i].def;
        }
        if (!known && len && !str_eq_n(line, MODS_HEADER, len) && extra_len + len + 2u < sizeof(mods_extra)) {
            for (uint32_t i = 0; i < len; i++) mods_extra[extra_len++] = line[i];
            mods_extra[extra_len++] = '\r';
            mods_extra[extra_len++] = '\n';
        }
        line = *end ? end + 1 : end;
    }
}

/* 1 when C:\KPHB\MODS.INI was written */
static int save_mods(void) {
    static char out[4096];
    char *end = out + sizeof(out) - 4u;
    char *p = put_s(out, MODS_HEADER "\r\n");
    for (int i = 0; i < N_MODS && p + 64 < end; i++) {
        if (!mod_on[i]) *p++ = '#';
        p = put_s(p, MODS[i].key);
        *p++ = '=';
        if (MODS[i].is_text && MODS[i].choices) p = put_s(p, MODS[i].choices[mod_val[i] - MODS[i].min]);
        else p = put_u(p, (uint32_t)mod_val[i]);
        p = put_s(p, "\r\n");
    }
    for (uint32_t i = 0; i < extra_len && p < end; i++) *p++ = mods_extra[i];
    *p = 0;
    uint32_t h = 0;
    api->file_delete("C:\\KPHB\\MODS.INI");
    if (!api->file_open("C:\\KPHB\\MODS.INI", KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, out, (uint32_t)(p - out));
    api->file_close(h);
    api->printf("[MENU] MODS.INI saved (%d)\n", ok);
    return ok;
}

/* --- 3D LUT master switch (looks tab; works at once, not through MODS.INI) ---
 * C:\KPHB\LUT.OFF on the card = the agent grades no still with a 3D LUT (FILMS\Pnn.LUT / LUT.BIN), also after a
 * power cycle; no file = on. The running agent hears it through AGENT.IN (`lut master on|off`, polled every 250 ms). */
#define LUT_OFF_PATH "C:\\KPHB\\LUT.OFF"
static uint8_t lut_on = 1;

static int file_exists(const char *path) {
    uint32_t h = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    api->file_close(h);
    return 1;
}

static int write_file(const char *path, const char *s) {
    uint32_t h = 0, n = 0;
    while (s[n]) n++;
    api->file_delete(path);
    if (!api->file_open(path, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, s, n);
    api->file_close(h);
    return ok;
}

/* 1 when the card file and the agent command were written */
static int set_lut(int on) {
    int ok = on ? (api->file_delete(LUT_OFF_PATH), !file_exists(LUT_OFF_PATH))
                : write_file(LUT_OFF_PATH, "3D LUT grading off (launcher menu)\r\n");
    ok &= write_file("C:\\KPHB\\AGENT.IN", on ? "lut master on\n" : "lut master off\n");
    if (ok) lut_on = (uint8_t)on;
    api->printf("[MENU] 3D LUTs %s (%d)\n", on ? "on" : "off", ok);
    return ok;
}

/* 1 when the card file and the agent command were written. The agent takes it at once; the colour matrix of a
 * Custom Image changes when the style is selected again. */
static int set_style(int set, int pct) {
    char cfg[24], cmd[32];
    char *p = put_s(cfg, STYLE_CFG_NAME[set]);
    *p++ = ' ';
    p = put_u(p, (uint32_t)pct);
    put_s(p, "\r\n");
    p = put_s(cmd, "style ");
    p = put_s(p, STYLE_CFG_NAME[set]);
    *p++ = ' ';
    p = put_u(p, (uint32_t)pct);
    put_s(p, "\n");
    int ok = write_file(STYLE_CFG, cfg);
    ok &= write_file("C:\\KPHB\\AGENT.IN", cmd);
    if (ok) {
        style_set = (uint8_t)set;
        style_pct = (uint8_t)pct;
        load_films();
    }
    api->printf("[MENU] looks %s %d (%d)\n", STYLE_CFG_NAME[set], pct, ok);
    return ok;
}

/* --- runtime mods master switch (settings tab; kept on the card at once, read by patcher.kphb at boot) */
#define MODS_OFF_PATH "C:\\KPHB\\MODS.OFF"
static uint8_t mods_master;

static int set_mods(int on) {
    int ok = on ? (api->file_delete(MODS_OFF_PATH), !file_exists(MODS_OFF_PATH))
                : write_file(MODS_OFF_PATH, "runtime mods off (launcher menu)\r\n");
    if (ok) mods_master = (uint8_t)on;
    api->printf("[MENU] mods %s (%d)\n", on ? "on" : "off", ok);
    return ok;
}

/* --- menu theme (looks tab, last row; KPHB\THEME.CFG = the cfg name, no file or an unknown name = the first) --- */
static void load_theme(void) {
    char b[16];
    uint32_t h = 0, size = 0, n = 0;
    theme = 0;
    if (!api->file_open(THEME_CFG, KPHB_O_RDONLY, &h)) {
        if (api->file_open("C:\\KPHB\\NEON.ON", KPHB_O_RDONLY, &h)) {   /* older cards: NEON.ON = that look */
            api->file_close(h);
            theme = THEME_MIDNIGHT;
        }
        return;
    }
    api->file_size(h, &size);
    if (size >= sizeof(b)) size = sizeof(b) - 1u;
    if (!api->file_read(h, b, size)) size = 0;
    api->file_close(h);
    b[size] = 0;
    while (b[n] > ' ') n++;
    for (int i = 0; i < N_THEMES; i++)
        if (str_eq_n(b, THEMES[i].cfg, n)) theme = i;
}

static int set_theme(int i) {
    palette = i == THEME_MIXED ? 0 : i;
    char cfg[16];
    put_s(put_s(cfg, THEMES[i].cfg), "\r\n");
    int ok = write_file(THEME_CFG, cfg);
    if (ok) theme = i;
    api->printf("[MENU] theme %s (%d)\n", THEMES[i].cfg, ok);
    return ok;
}

static int has_patcher(void) {
    uint32_t h = 0;
    /* 8.3 name first, as the loader's load_kphb: FAT32 cards open no long names on the KP */
    if (!api->file_open("C:\\KPHB\\PATCHER.KPH", KPHB_O_RDONLY, &h) &&
        !api->file_open("C:\\KPHB\\PATCHER.KPHB", KPHB_O_RDONLY, &h)) return 0;
    api->file_close(h);
    return 1;
}

static void load_crash(void) {
    uint32_t h = 0, size = 0;
    crash[0] = 0;
    if (!api->file_open("C:\\KPHB\\CRASH.TXT", KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size > sizeof(crash) - 1u) size = sizeof(crash) - 1u;
    if (!api->file_read(h, crash, size)) size = 0;
    api->file_close(h);
    crash[size] = 0;
}

/* A new fault caught by the agent since the last call: copy its record. */
static int crash_new(void) {
    static uint32_t seen;
    const volatile uint32_t *m = KPHB_HAS(api, shared) ? api->shared : 0;
    if (!m) return 0;
    uint32_t seq = m[KPHB_SH_CRASH_SEQ], txt = m[KPHB_SH_CRASH_TEXT];
    if (m[KPHB_SH_CRASH_MAGIC] != CRASH_MAGIC || !seq || seq == seen || txt < 0x44000000u || txt >= 0x80000000u) return 0;
    seen = seq;
    uint32_t i = 0;
    for (const volatile char *t = (const volatile char *)txt; i < sizeof(crash) - 1u && t[i]; i++) crash[i] = t[i];
    crash[i] = 0;
    return 1;
}

/* --- screens --- */

/* The record's lines one by one ("[CRASH] " stripped, at most n-1 chars); returns the next line or 0. */
static const char *crash_line(const char *l, char *row, uint32_t n) {
    if (!*l) return 0;
    uint32_t k = 0;
    if (l[0] == '[' && l[1] == 'C') l += 8;
    while (*l && *l != '\n' && k < n - 1u) row[k++] = *l++;
    row[k] = 0;
    while (*l && *l != '\n') l++;
    return *l ? l + 1 : l;
}

/* Blue screen for a fault the agent caught: what happened, then the record as it is in CRASH.TXT. */
static void draw_bsod(void) {
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, C_BSOD);
    text(40, 24, ":(", C_WHITE, 4);
    text(40, 100, "KPHB caught an error", C_WHITE, 2);
    char row[92];
    const char *l = crash_line(crash, row, sizeof(row));
    int fw = 0;
    for (const char *q = row; *q; q++) if (q[0] == '(' && q[1] == 'f') fw = 1;
    text(40, 140, fw ? "in firmware code (a mod may have caused it)." : "in a KPHB module (one of our mods).", C_WHITE, 1);
    text(40, 158, "That task is stopped; the camera runs on. Power-cycle it soon.", C_WHITE, 1);
    int y = 196;
    for (int first = 1; l && y < (int)H - 64; first = 0) {
        if (!first) l = crash_line(l, row, sizeof(row));
        if (!l || !row[0]) break;
        if (row[0] == 't' && row[1] == 'a') continue;   /* "task N parked ...": said above */
        text(40, y, row, first ? C_WHITE : 0xFFE0C0C0u, 1);
        y += 18;
    }
    text(40, H - 56, "Saved to C:\\KPHB\\CRASH.TXT (and the Studio camera log).", C_WHITE, 1);
    text(40, H - 34, "MENU: back to the camera    INFO: KPHB menu", C_WHITE, 1);
    show();
}

/* first visible row of a list that keeps the selection on screen */
static int list_top(int sel, int total) {
    int top = sel >= VIS_ROWS ? sel - VIS_ROWS + 1 : 0;
    if (top + VIS_ROWS > total) top = total > VIS_ROWS ? total - VIS_ROWS : 0;
    return top;
}

/* a / b by subtraction: the app links no divide routine */
static int ratio(int a, int b) {
    int q = 0;
    for (; a >= b; a -= b) {
        q++;
        __asm__ volatile("" : "+r"(q));   /* or clang turns the loop back into a divide */
    }
    return q;
}

static void scroll_gauge(int top, int total) {
    if (total <= VIS_ROWS) return;
    int h = VIS_ROWS * ROW_H;
    fill(701, ROW_Y, 2, h, C_LINE);
    fill(699, ROW_Y + ratio(h * top, total), 6, ratio(h * VIS_ROWS, total), C_DIM);
}

/* a row's cursor and number; returns the colour for its text */
static uint32_t row_start(int y, int selected, int number) {
    if (selected) {
        fill(14, y, 678, ROW_H - 2, C_HI);
        text(18, y, ">", C_DARK, 2);
    }
    char n[4] = {(char)('0' + number / 10 % 10), (char)('0' + number % 10), 0, 0};
    text(40, y + 8, n, selected ? C_DARK : C_MUTED, 1);
    return selected ? C_DARK : C_TEXT;
}

static void check_box(int y, int on, uint32_t c) {
    box(68, y + 8, 16, 16, c, 2);
    if (on) fill(72, y + 12, 8, 8, c);
}

/* --- the rows of the list tabs (built at each open: build_rows) --- */
enum { R_APP, R_MOD, R_LOOKSET, R_STRENGTH, R_LUT, R_THEME, R_MASTER, R_DEBUG, R_FILM, R_BOARD, R_KEYS };
typedef struct { uint8_t kind, idx; } row_t;
#define MAX_ROWS 40
static row_t rows[TAB_CRASH][MAX_ROWS];   /* the list tabs: all but crash */
static int n_rows[TAB_CRASH];

static void add_row(int tab, int kind, int idx) {
    if (tab < TAB_CRASH && n_rows[tab] < MAX_ROWS) {
        rows[tab][n_rows[tab]].kind = (uint8_t)kind;
        rows[tab][n_rows[tab]++].idx = (uint8_t)idx;
    }
}

/* apps first (in APPS.INI order), then the mods of the tab; looks and settings start with their own rows */
static void build_rows(void) {
    for (int t = 0; t < TAB_CRASH; t++) n_rows[t] = 0;
    add_row(TAB_LOOKS, R_LOOKSET, 0);
    add_row(TAB_LOOKS, R_STRENGTH, 0);
    add_row(TAB_LOOKS, R_LUT, 0);
    add_row(TAB_SETUP, R_THEME, 0);
    add_row(TAB_SETUP, R_MASTER, 0);
    add_row(TAB_SETUP, R_DEBUG, MOD_DEBUG);
    for (int i = 0; i < n_apps; i++) add_row(apps[i].tab, R_APP, i);
    for (int m = 0; m < N_MODS; m++)
        if (MOD_TAB[m] != TAB_NONE) add_row(MOD_TAB[m], R_MOD, m);
    for (int i = 0; i < N_STYLES; i++) add_row(TAB_INFO, R_FILM, i);
    add_row(TAB_INFO, R_BOARD, 0);
    add_row(TAB_INFO, R_KEYS, 0);
}

static int debug_label_shown(void) { return !(mod_on[MOD_DEBUG] && mod_val[MOD_DEBUG] == 1); }

/* a row's name and value: dim when off */
#define VAL_X 480
static void setting(int y, const char *name, const char *value, uint32_t c) {
    label(100, y, name, c, 2);
    label(VAL_X, y, value, c, 2);
}

/* --- the console: the bottom third, help and status in the large font, word-wrapped --- */

/* s from its start, wrapped at spaces to CON_CHARS; at most max lines from line `line`. Returns the next free line. */
static int con_text(int line, int max, const char *s, uint32_t c) {
    char ln[CON_CHARS + 1];
    for (int used = 0; *s && used < max; used++, line++) {
        while (*s == ' ') s++;
        int n = 0, cut = 0;
        while (s[n] && n < CON_CHARS) {
            if (s[n] == ' ') cut = n;
            n++;
        }
        if (s[n] && cut) n = cut;   /* longer than a line: end it at the last space */
        for (int i = 0; i < n; i++) ln[i] = s[i];
        ln[n] = 0;
        label(16, CON_Y + 6 + line * CON_LINE, ln, c, 2);
        s += n;
    }
    return line;
}

static int has(const char *s, const char *needle) {
    for (; *s; s++) {
        int i = 0;
        while (needle[i] && s[i] == needle[i]) i++;
        if (!needle[i]) return 1;
    }
    return 0;
}

/* What a look is like, by a word of its FILMS.TXT entry (the first match; a second word must match too). The sets of
 * kp2 tools/kpsets.py and kpfilms.py; the camera's own looks by the preset (STOCK_DESC). */
typedef struct { const char *key, *also, *text; } look_desc_t;
static const look_desc_t LOOK_DESC[] = {
    {"Gold 200", 0, "Warm consumer colour film: golden light, warm skin, gentle contrast. The holiday snapshot."},
    {"Portra", 0, "The portrait film: true, warm skin tones, low contrast, soft highlights."},
    {"Velvia", 0, "Slide film for landscapes: deep, saturated greens and blues, strong contrast."},
    {"Pro 400H", 0, "Airy pastel colour, cool greens, soft contrast. Weddings and portraits in daylight."},
    {"Kodachrome", 0, "The classic slide film: rich reds, deep blues, dense shadows."},
    {"Ektar", 0, "The most saturated colour negative: vivid, punchy colour, crisp."},
    {"Provia", 0, "Neutral slide film: accurate colour, clean contrast, clear blue skies."},
    {"Tri-X", 0, "Classic black and white on grade 3 paper. The Filter Effect (yellow, orange, red) still works."},
    {"Vision3 500T", "2383", "Movie negative on a cinema print: teal shadows, warm skin, a soft filmic roll-off."},
    {"5218", "2383", "Movie negative (Vision3 500T) on Kodak 2383 print: the warm, contrasty cinema look."},
    {"5218", "2395", "Movie negative (Vision3 500T) on Kodak 2395 print: softer and cooler than 2383."},
    {"REALA", 0, "Fuji Reala 500D movie negative on Kodak 2393 print: natural colour, a gentle print."},
    {"F125", "2393", "Fuji F-125 daylight negative on Kodak 2393 print: clean and neutral."},
    {"F125", "2395", "Fuji F-125 daylight negative on Kodak 2395 print: cooler and softer."},
    {"ETERNA", "3510", "Fuji Eterna 250D on Fuji 3510 print: low saturation cinema, muted greens."},
    {"ETERNA", "2395", "Fuji Eterna 250D on Kodak 2395 print: muted, cross-printed colour."},
    {"5205", 0, "Vision3 250D daylight negative on Fuji 3510 print: daylight cinema, a cool print."},
    {"Candlelight", 0, "A warm orange glow, as by candlelight."},
    {"NightFromDay", 0, "Day for night: dark and blue, a night scene shot in daylight."},
    {"Soft Punch", 0, "Gentle contrast with a little more colour. Kind to people."},
    {"Clean Punch", 0, "Crisp contrast and clean, saturated colour."},
    {"Forest Green", 0, "Rich greens and earthy tones (Sigma)."},
    {"Sunset Red colours", 0, "Sunset red colours on cross-processing curves: shifted, surreal tones."},
    {"Sunset Red", 0, "Warm reds and oranges, glowing evening light (Sigma)."},
    {"FOV Classic Yellow", 0, "A warm, nostalgic yellow cast (Sigma)."},
    {"Cinema", 0, "Muted, filmic colour with soft contrast (Sigma)."},
    {"Teal & Orange", 0, "The blockbuster grade: cool teal shadows, warm orange skin."},
    {"B&W", 0, "Black and white on grade 4 paper: hard, punchy contrast."},
    {"Warm Gold", 0, "A warm golden cast over everything (Sigma fp)."},
    {"Rich", 0, "Deep, dense colour (Sigma fp)."},
    {"Powder Blue", 0, "Soft, cool, powdery blues (Sigma fp)."},
    {"Calm", 0, "Quiet, low contrast colour (Sigma fp)."},
    {"709", 0, "Flat video-standard rendering, made for grading later (Sigma fp)."},
    {"Satobi", 0, "Pentax KF: calm, slightly faded, nostalgic colour."},
    {"Katen", 0, "Pentax KF, summer sky: clear, deep blue skies."},
    {"Harubeni", 0, "Pentax KF, spring: soft pinks and fresh greens."},
    {"Kyushu", 0, "Pentax KF, autumn: warm reds and golden leaves."},
    {"Fuyuno", 0, "Pentax KF, winter: cool, clean, crisp whites."},
    {"Gold", 0, "Pentax KF: warm golden tones, rich and bright."},
};
#define N_LOOK_DESC ((int)(sizeof(LOOK_DESC) / sizeof(LOOK_DESC[0])))
/* the camera's own, in STYLES order */
static const char *const STOCK_DESC[] = {
    "The Pentax default: vivid, crisp and contrasty.",
    "Faithful colour, moderate contrast and saturation.",
    "Soft, warm skin tones and gentle contrast.",
    "Vivid greens and blues, more contrast and sharpness.",
    "Strong saturation, punchy colour.",
    "Bright, rich colour with a deep sky.",
    "Low saturation, quiet tones.",
    "Low contrast and saturation: the most room for editing later.",
    "Desaturated, high contrast, gritty.",
    "The slide film look: saturated colour, deep shadows.",
    "Black and white. The camera menu sets filter effect and toning.",
    "Shifted, surprising colour; each shot can differ.",
};
typedef char stock_desc_size_check[sizeof(STOCK_DESC) / sizeof(STOCK_DESC[0]) == N_STYLES ? 1 : -1];

static const char *look_desc(const char *film) {
    for (int i = 0; i < N_LOOK_DESC; i++)
        if (has(film, LOOK_DESC[i].key) && (!LOOK_DESC[i].also || has(film, LOOK_DESC[i].also))) return LOOK_DESC[i].text;
    return "";
}

/* A film name as it fits the Info tab's column: without "(...)" details and a trailing " print", ".." if still long
 * (chars: the column; 0 = no limit). FILMS.TXT keeps the full text. */
#define FILM_CHARS 22
static void short_film(char *dst, const char *src, uint32_t chars) {
    char t[52];
    uint32_t n = 0;
    int depth = 0;
    for (; *src && n < sizeof(t) - 1u; src++) {
        if (*src == '(') {
            depth++;
            if (n && t[n - 1] == ' ') n--;
        } else if (*src == ')' && depth) depth--;
        else if (!depth) t[n++] = *src;
    }
    t[n] = 0;
    if (n > 6u && str_eq_n(t + n - 6, " print", 6)) t[n -= 6u] = 0;
    if (chars && n > chars) {
        t[chars - 2] = t[chars - 1] = '.';
        t[chars] = 0;
    }
    put_s(dst, t);
}

static int film_shown(int i) { return films[i][0] && !(film_lut_only[i] && !lut_on); }

/* the console's text for the selected row: what it is and what OK / LEFT / RIGHT do. Returns the next free line. */
static int row_help(const row_t *rw, int max) {
    char line[200], *p;
    uint32_t c = C_TEXT;
    switch (rw->kind) {
    case R_APP: {
        const app_t *a = &apps[rw->idx];
        p = put_s(line, a->desc);
        put_s(p, a->bg ? ". OK starts or stops it." : ". OK runs it; it comes back here.");
        break;
    }
    case R_MOD: put_s(put_s(line, MOD_HELP[rw->idx]), " OK on/off, left/right value. Applies after a restart."); break;
    case R_LOOKSET:
        put_s(line, "Which looks the Custom Image presets get: pentax (the camera's own), or a set on the card. "
                    "Then re-select the Custom Image.");
        break;
    case R_STRENGTH:
        put_s(line, "How much of the look set replaces the camera's look, 0 to 100 %. Then re-select the Custom Image.");
        break;
    case R_LUT: put_s(line, "3D LUT film grading of JPEGs, the finest colour, about 4 s more per shot. Works at once."); break;
    case R_THEME:
        put_s(line, "The colours of this menu: electric mint, baby pink, plasma blue, midnight, or mixed: one per tab.");
        break;
    case R_MASTER:
        put_s(line, "Apply the mods (rows tagged restart) at power-on. Off: the camera starts stock. After a restart.");
        break;
    case R_DEBUG:
        put_s(line, "The red DebugMode label on the screen. OK on/off; after a restart, with mods at boot on.");
        break;
    case R_FILM: {
        int i = rw->idx;
        p = put_s(line, STYLES[i]);
        p = put_s(p, ": ");
        if (film_shown(i)) {
            short_film(p, films[i], 0);
            while (*p) p++;
            put_s(put_s(p, ". "), look_desc(films[i]));
        } else {
            p = put_s(p, films[i][0] ? "3D LUT look, shown with 3D LUTs on. Now stock: " : "the camera's own. ");
            put_s(p, STOCK_DESC[i]);
        }
        c = C_TEXT;
        break;
    }
    case R_BOARD: {
        p = put_s(line, "Board version 0x");
        uint32_t bv = *(const volatile uint8_t *)api->board_ver_addr;
        *p++ = "0123456789ABCDEF"[bv >> 4];
        *p++ = "0123456789ABCDEF"[bv & 15u];
        p = put_u(put_s(p, ", up for "), api->ticks_ms() / 1000u);
        p = put_s(put_s(p, " s. Looks: "), STYLE_LABEL[style_set]);
        if (style_set) p = put_s(put_u(put_s(p, " "), style_pct), " %");
        if (style_set && n_films < 0) put_s(p, ", no film list on the card");
        else put_s(p, ".");
        break;
    }
    default: {   /* R_KEYS */
        p = put_s(line, "Keys held: ");
        int none = 1;
        for (uint32_t i = 0; i < N_KEYS; i++)
            if (api->key_is_down(KEYS[i].id) && p < line + 150) {
                p = put_s(put_s(p, KEYS[i].name), " ");
                none = 0;
            }
        if (none) put_s(p, "none. Hold a key to test it (MENU, ERASE and a half-press close the menu).");
        c = none ? C_DIM : C_HI;
    }
    }
    return con_text(0, max, line, rw->kind >= R_FILM ? c : C_TEXT);
}

static void draw_rows(int tab, int sel) {
    int n = n_rows[tab];
    if (!n) label(32, ROW_Y + 8, "nothing here on this card", C_DIM, 2);
    int top = list_top(sel < 0 ? 0 : sel, n);
    for (int r = 0; r < VIS_ROWS && top + r < n; r++) {
        int i = top + r, y = ROW_Y + r * ROW_H, on_sel = i == sel;
        const row_t *rw = &rows[tab][i];
        uint32_t c = row_start(y, on_sel, i + 1), off = on_sel ? C_DARK : C_DIM;
        char v[52];
        switch (rw->kind) {
        case R_APP: {
            const app_t *a = &apps[rw->idx];
            if (a->bg) check_box(y, rw->idx == running, c);   /* only an overlay can be active while the menu is open */
            label(100, y, a->name, c, 2);
            if (tab == TAB_EXP) label(628, y + 8, a->bg ? "on/off" : "run", on_sel ? C_DARK : C_MUTED, 1);
            break;
        }
        case R_MOD: {
            int m = rw->idx;
            if (MODS[m].choices) put_s(v, MODS[m].choices[mod_val[m] - MODS[m].min]);
            else if (MODS[m].min == MODS[m].max) put_s(v, "");
            else put_u(v, (uint32_t)mod_val[m]);
            check_box(y, mod_on[m], mod_on[m] ? c : off);
            setting(y, MODS[m].label, v, mod_on[m] ? c : off);
            label(628, y + 8, "restart", on_sel ? C_DARK : mod_changed(m) ? C_MARK : C_MUTED, 1);
            break;
        }
        case R_LOOKSET: setting(y, "Look set", STYLE_LABEL[style_set], c); break;
        case R_STRENGTH: setting(y, "Strength", (put_s(put_u(v, style_pct), "%"), v), style_set ? c : off); break;
        case R_LUT:
            check_box(y, lut_on, lut_on ? c : off);
            setting(y, "3D LUTs", lut_on ? "on" : "off", lut_on ? c : off);
            break;
        case R_THEME: setting(y, "Theme", THEMES[theme].name, c); break;
        case R_MASTER:
            check_box(y, mods_master, mods_master ? c : off);
            setting(y, "Mods at boot", mods_master ? "on" : "off", mods_master ? c : off);
            break;
        case R_DEBUG:
            setting(y, "DebugMode label", debug_label_shown() ? "on" : "off", c);
            label(628, y + 8, "restart", on_sel ? C_DARK : mod_changed(MOD_DEBUG) ? C_MARK : C_MUTED, 1);
            break;
        case R_FILM: {   /* read only, so italic; amber: a 3D LUT alone */
            int k = rw->idx, shown_ = film_shown(k);
            if (shown_) short_film(v, films[k], FILM_CHARS);
            else put_s(v, films[k][0] ? "stock (luts off)" : (n_films < 0 ? "?" : "stock"));
            slant(100, y, str_eq_n("Cross Processing", STYLES[k], 16) ? "Cross Process" : STYLES[k],
                  on_sel ? C_DARK : (shown_ ? C_TEXT : C_DIM), 2);
            slant(330, y, v, on_sel ? C_DARK : !shown_ ? C_DIM : film_lut_only[k] ? C_LUT : C_TEXT, 2);
            break;
        }
        case R_BOARD: slant(100, y, "Board, uptime, looks", on_sel ? C_DARK : C_TEXT, 2); break;
        default: slant(100, y, "Key tester", on_sel ? C_DARK : C_TEXT, 2);
        }
    }
    scroll_gauge(top, n);
}

static void draw_crash(void) {
    if (!crash[0]) label(32, ROW_Y + 8, "no crash caught", C_DIM, 1);
    int y = ROW_Y + 8;
    char row[86];
    for (const char *l = crash; (l = crash_line(l, row, sizeof(row))) && y < PANEL_Y + PANEL_H - 20; y += 20)
        text(20, y, row, y == ROW_Y + 8 ? C_MARK : C_TEXT, 1);
}

static int tab_rows(int tab) { return tab < TAB_CRASH ? n_rows[tab] : 0; }

static void draw(int tab, int sel) {
    if (bsod) {
        draw_bsod();
        return;
    }
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    palette = theme == THEME_MIXED ? TAB_PALETTE[tab] : theme;
    fill(0, 0, W, H, C_BG);

    /* header: name, the tab's full name, a rule, and the restart mark (a mod changed since the menu opened: saved,
     * applied at the next start) or the firmware */
    int unsaved = 0;
    for (int i = 0; i < N_MODS; i++) unsaved |= mod_changed(i);
    int hx = label(logo(16, 5, C_TRIM) + 12, 14, "// ", C_DIM, 1);
    hx = label(hx, 14, TAB_NAME[tab], C_DIM, 1) + 12;
    fill(hx, 22, (unsaved ? 560 : 616) - hx, 1, C_LINE);
    if (unsaved) label(576, 6, "restart", C_MARK, 2);
    else text(632, 14, "fw 1.31", C_DIM, 1);

    /* tabs share the width: 136 px each for five, 113 for six */
    int tw = ratio(W - 16 - (n_tabs - 1) * 5, n_tabs), numbered = n_tabs < 7;
    for (int i = 0; i < n_tabs; i++) {
        int x = 8 + i * (tw + 5);
        if (i == tab) fill(x, TAB_Y, tw, 38, C_HI);
        else box(x, TAB_Y, tw, 38, sel < 0 ? C_DIM : C_LINE, 1);   /* the tab bar has the focus: brighter frames */
        char num[3] = {'0', (char)('1' + i), 0};
        if (numbered) text(x + 8, TAB_Y + 11, num, i == tab ? C_DARK : C_MUTED, 1);
        text(x + (numbered ? 30 : 8), TAB_Y + 3, TABS[i], i == tab ? C_DARK : (i == TAB_CRASH ? C_ERR : C_DIM), 2);
    }

    fill(8, PANEL_Y, W - 16, PANEL_H, C_PANEL);
    box(8, PANEL_Y, W - 16, PANEL_H, C_LINE, 1);
    corners(8, PANEL_Y, W - 16, PANEL_H, C_TRIM);

    /* the list, then the console: the selected row's help (or the tab's, on the tab bar) and the status line */
    int line = 0, max = status[0] ? 4 : 5;
    if (tab == TAB_CRASH) draw_crash();
    else draw_rows(tab, sel);
    if (sel < 0) {   /* the tab bar has the focus (UP from the first row) */
        fill(8, TAB_Y + 41, W - 16, 2, C_HI);
        line = con_text(0, max - 1, TAB_DESC[tab], C_TEXT);
        con_text(line, 1, "left/right: tab   down: the list", C_DIM);
    } else if (tab == TAB_CRASH) {
        con_text(0, max, TAB_DESC[tab], C_TEXT);
    } else if (sel < tab_rows(tab)) {
        row_help(&rows[tab][sel], max);
    }
    fill(8, CON_Y, W - 16, 1, C_LINE);
    if (status[0]) con_text(4, 1, status, status_color());
    show();
}

static void say_saved(void) {
    put_s(status, !save_mods() ? "could not write MODS.INI"
                  : !mods_master ? "saved, but mods at boot is off (settings)"
                  : (has_patcher() ? "saved: restart the camera to apply"
                                   : "saved, but no KPHB\\PATCHER.KPH on the card"));
}

/* OK (ok = 1), LEFT (dir -1) or RIGHT (dir 1) on a row. 1: an app ran full screen (its keys are not ours). */
static void wait_release(void);

static int row_key(const row_t *rw, int ok, int dir) {
    switch (rw->kind) {
    case R_APP: {
        const app_t *a = &apps[rw->idx];
        if (!ok) return 0;
        if (a->bg) {
            int rc = KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(a->bin) : -1;
            api->printf("[MENU] background %s rc=%d\n", a->bin, rc);
            if (rc == 1) running = rw->idx;
            else if (rc == 0) running = -1;
            char *p = put_s(status, rc == 1 ? "started (shows in live view): " :
                                    rc == 0 ? "stopping: " : rc == -1 ? "another overlay runs: " : "failed: ");
            copy_str(p, a->name, sizeof(a->name), sizeof(status) - (uint32_t)(p - status));
            return 0;
        }
        api->printf("[MENU] run %s\n", a->bin);
        int rc = api->exec_kphb(a->bin);
        api->printf("[MENU] back from %s rc=%d\n", a->name, rc);
        char *p = put_s(status, rc == 0 ? "back from " : (rc == -3 ? "power cycle first: " : "failed: "));
        copy_str(p, a->name, sizeof(a->name), sizeof(status) - (uint32_t)(p - status));
        wait_release();
        shown = 0;   /* the app had OSD1: put ours back */
        return 1;
    }
    case R_MOD: {   /* changed and MODS.INI written at once; it applies at the next start */
        int m = rw->idx, before_on = mod_on[m], before_val = mod_val[m];
        if (ok) mod_on[m] ^= 1u;
        else {
            int v = mod_val[m] + dir * MODS[m].step;
            mod_val[m] = (int16_t)(v < MODS[m].min ? MODS[m].min : (v > MODS[m].max ? MODS[m].max : v));
        }
        if (mod_on[m] != before_on || mod_val[m] != before_val) say_saved();   /* at the end of its range: nothing */
        return 0;
    }
    case R_DEBUG:   /* off = the patcher writes "none" over the label; on = stock */
        if (debug_label_shown()) {
            mod_on[MOD_DEBUG] = 1;
            mod_val[MOD_DEBUG] = 1;
        } else {
            mod_on[MOD_DEBUG] = 0;
        }
        say_saved();
        return 0;
    case R_LOOKSET: {   /* the next set that is on the card; OK steps forward */
        int set = style_set, step = ok ? 1 : dir;
        do set = (set + step + STYLE_N) % STYLE_N; while (!style_have[set]);
        put_s(status, set_style(set, style_pct) ? "look set changed: re-select Custom Image"
                                                : "could not write KPHB\\STYLE.CFG / AGENT.IN");
        return 0;
    }
    case R_STRENGTH: {
        int pct = ok ? (style_pct >= 100 ? 0 : style_pct + 10) : style_pct + 10 * dir;   /* OK: up in tens, round to 0 */
        pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
        put_s(status, set_style(style_set, pct) ? "strength changed: re-select Custom Image"
                                                : "could not write KPHB\\STYLE.CFG / AGENT.IN");
        return 0;
    }
    case R_LUT: {
        int want = ok ? !lut_on : dir > 0;
        if (want != lut_on || ok)
            put_s(status, set_lut(want) ? (want ? "3D LUTs on (now and after restart)" : "3D LUTs off (now and after restart)")
                                        : "could not write KPHB\\LUT.OFF / AGENT.IN");
        return 0;
    }
    case R_THEME: {
        int t = (theme + (ok ? 1 : dir) + N_THEMES) % N_THEMES;
        if (set_theme(t)) put_s(put_s(status, "theme "), THEMES[t].name);
        else put_s(status, "could not write KPHB\\THEME.CFG");
        return 0;
    }
    default: {   /* R_MASTER */
        int want = ok ? !mods_master : dir > 0;
        if (want != mods_master || ok)
            put_s(status, !set_mods(want) ? "could not write KPHB\\MODS.OFF"
                          : !want ? "mods off after restart"
                          : has_patcher() ? "mods on after restart"
                                          : "on, but no KPHB\\PATCHER.KPH on the card");
        return 0;
    }
    }
}

static int any_menu_key(void) {
    static const uint8_t ids[] = {KPHB_KEY_OK, KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_MENU,
                                  KPHB_KEY_ERASE, KPHB_KEY_GREEN, KPHB_KEY_INFO, KPHB_KEY_SWS, KPHB_KEY_SWR};
    for (uint32_t i = 0; i < sizeof(ids); i++)
        if (api->key_is_down(ids[i])) return 1;
    return 0;
}

static void wait_release(void) {
    for (int i = 0; i < 200 && any_menu_key(); i++) api->sleep_ms(25);
}

/* tab: TAB_CRASH when a caught fault opened the menu, else -1 (views). It opens with the tab bar focused, so that
 * LEFT/RIGHT pick a tab at once; DOWN or OK go into the list. */
static void menu_session(int tab) {
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    /* Read the card before pausing stock tasks to avoid contending on FileSystemService locks */
    load_mods();
    mark_saved();
    load_style();
    load_films();
    load_theme();
    palette = theme == THEME_MIXED ? 0 : theme;
    build_rows();
    mods_master = !file_exists(MODS_OFF_PATH);
    lut_on = (uint8_t)!file_exists(LUT_OFF_PATH);
    bsod = tab == TAB_CRASH;   /* crash_new() just copied the record from the agent */
    if (!bsod) load_crash();
    n_tabs = crash[0] ? 6 : 5;
    if (tab < 0) tab = TAB_VIEWS;
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int sel = -1;   /* -1: the tab bar */
    uint32_t info = 0;
    retakes = 0;
    shown = 0;
    uint8_t prev[6] = {1, 1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[6] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO};
    enum { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_INFO };
    draw(tab, sel);
    wait_release();
    for (;;) {
        /* MENU, ERASE or a half-press of the shutter close the menu */
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_SWS)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;
        int dirty = 0;
        if (tab == TAB_INFO && info_state() != info) {
            info = info_state();
            dirty = 1;
        }
        for (int k = 0; k < 6; k++) {
            uint8_t down = (uint8_t)api->key_is_down(nav[k]);
            if (down && !prev[k] && bsod) {   /* a key on the blue screen: the menu, on the crash tab */
                bsod = 0;
                dirty = 1;
                prev[k] = 1;
                continue;
            }
            if (down && !prev[k]) {
                dirty = 1;
                int ok = k == K_OK, dir = k == K_LEFT ? -1 : k == K_RIGHT ? 1 : 0;
                if (k == K_UP && sel >= 0) sel--;   /* up from the first row: the tab bar (sel -1) */
                else if (k == K_DOWN && sel < 0) sel = 0;
                else if (k == K_DOWN && sel + 1 < tab_rows(tab)) sel++;
                if (k == K_INFO || (sel < 0 && dir)) {   /* INFO, or LEFT/RIGHT on the tab bar: another tab */
                    int next = k == K_INFO || dir > 0;   /* no %: the app links no divide routine */
                    tab = next ? (tab + 1 < n_tabs ? tab + 1 : 0) : (tab > 0 ? tab - 1 : n_tabs - 1);
                    sel = sel < 0 ? -1 : 0;   /* the focus stays on the tab bar, or the first row */
                    status[0] = 0;
                    prev[k] = down;
                    continue;
                }
                if (sel < 0) {   /* OK on the tab bar: into the list */
                    if (ok) sel = 0;
                    prev[k] = down;
                    continue;
                }
                if (ok && tab == TAB_CRASH && crash[0]) {
                    int gone = api->file_delete("C:\\KPHB\\CRASH.TXT");
                    crash[0] = 0;
                    put_s(status, gone ? "CRASH.TXT deleted" : "no CRASH.TXT on the card");
                }
                if ((ok || dir) && sel < tab_rows(tab) && row_key(&rows[tab][sel], ok, dir))
                    down = 0;   /* an app ran full screen: its last key is not a press here */
            }
            prev[k] = down;
        }
        if (dirty) draw(tab, sel);
        else keep_osd();
        api->sleep_ms(10);
    }
    api->osd_set_fb(ofb, ow, oh, op);
    shown = 0;
    wait_release();
    api->camera_pause(0);
    api->printf("[MENU] close (OSD1 taken back %u times)\n", retakes);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (api->version < 2u) {
        api->printf("[MENU] needs KPHB API v2 (loader_ram.bin)\n");
        api->exit_task();
    }
    bufs[0] = (uint32_t *)api->alloc(W * H * 4u);
    bufs[1] = (uint32_t *)api->alloc(W * H * 4u);
    if (!bufs[0] || !bufs[1]) {
        api->printf("[MENU] no memory\n");
        api->exit_task();
    }
    load_apps();
    api->printf("[MENU] resident: hold GREEN+AF to open\n");
    uint32_t held = 0;
    for (;;) {
        api->sleep_ms(50);
        /* GREEN + an AF button is the hotkey: stock ignores it. GREEN + INFO still works (the tests use it), but stock
         * also opens its control panel on INFO */
        int combo = api->key_is_down(KPHB_KEY_GREEN) &&
                    (api->key_is_down(KPHB_KEY_INFO) || api->key_is_down(KPHB_KEY_AFSTART) || api->key_is_down(KPHB_KEY_AFMODE) ||
                     api->key_is_down(KPHB_KEY_AFMDSEL)) &&
                    !api->key_is_down(KPHB_KEY_SWS) && !api->key_is_down(KPHB_KEY_SWR);
        held = combo ? held + 50u : 0u;
        if (held >= HOLD_MS) {
            held = 0;
            menu_session(-1);
        }
        if (crash_new()) {
            api->printf("[MENU] showing a caught crash\n");
            menu_session(TAB_CRASH);
        }
    }
}
