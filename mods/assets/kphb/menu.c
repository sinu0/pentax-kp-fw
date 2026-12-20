/*
 * KPx, the KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + the hotkey button (settings: AF/AE-L by default, Fx1, Fx2, Fx3 = +/- or MENU) held 300 ms
 * (not while the shutter is pressed) opens the menu: the stock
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
 *   settings:     menu theme (KPHB\THEME.CFG, no file = electric mint), mods at boot (KPHB\MODS.OFF = off), auto
 *                 launch (KPHB\AUTO.ON = on: the menu opens by itself after power-on; no file = off), the
 *                 DebugMode label (on/off = debug_banner), USB as stock, tab=settings apps.
 *   about:        in italic: the film per Custom Image style (OK selects that Custom Image), board version, uptime, a key tester.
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

#include "kpx_theme.h"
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
#define C_ACCENT (ACCENT[palette])
#define C_OK     (T->ok)
#define C_ERR    RGB(0xFF, 0x50, 0x50)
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
enum { TAB_LOOKS, TAB_MODS, TAB_SETTINGS, TAB_CRASH, N_TAB_IDS };
static const char *const TABS[N_TAB_IDS] = {"looks", "mods", "settings", "crash"};
static const char *const TAB_NAME[N_TAB_IDS] = {"looks", "mods", "settings", "crash"};
/* the mixed themes: one palette per tab (looks, mods, settings, crash) */
static const uint8_t TAB_PALETTE[N_TAB_IDS] = {2, 0, THEME_YELLOW, 1};   /* blue, mint, yellow, pink */
/* the console's text while the tab bar has the focus */
static const char *const TAB_DESC[N_TAB_IDS] = {
    "The looks of the Custom Image presets: look set, strength and 3D LUTs, then what each preset looks like. OK on a "
    "preset selects it in the camera. * = a 3D LUT look, it needs 3D LUTs on.",
    "Apps and camera mods by topic. Apps start at once; mods (tagged restart) apply at the next start, with mods at "
    "boot on. Most are untested on a camera: try one at a time.",
    "Menu theme, mods at boot, auto launch, the hotkey, the DebugMode label and USB; at the end the board and a key tester. "
    "Every change is saved at once.",
    "The fault the agent caught last. OK deletes CRASH.TXT.",
};
/* The mods tab's topics, in this order; an app (APPS.INI cat=) or a mod (MOD_CAT) is in one of them, or on settings */
enum { CAT_LIVE, CAT_FOCUS, CAT_ASTRO, CAT_MOVIE, CAT_IMAGE, CAT_TOOLS, N_CATS, CAT_SETTINGS = 0xFE, CAT_NONE = 0xFF };
/* the list headings: the topics, then the presets (looks) and the board (settings) */
enum { HEAD_PRESETS = N_CATS, HEAD_BOARD, N_HEADS };
static const char *const CAT_NAME[N_HEADS] = {"live view", "focus & af", "astro", "movie", "image", "tools",
                                              "custom image presets", "board & keys"};
static int n_tabs;   /* 4 while there is a crash record (or was, at open), else 3 */

typedef struct {
    char name[32];
    char bin[64];
    char desc[64];
    int bg;        /* bg=1: runs in the background beside the camera (overlays) */
    int warn;      /* warn=1: drives the camera's hardware (focus motor, encoder): a warning before it starts */
    uint8_t cat;   /* cat=live|focus|astro|movie|image|tools|settings; without it: live for bg=1, else tools */
} app_t;

static app_t apps[MAX_APPS];
static int n_apps;
static int usb_app = -1;   /* the USB connect app in APPS.INI, run by OK on the USB row */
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
    {KPHB_KEY_XVAVSET, "+/-"},
};
#define N_KEYS (sizeof(KEYS) / sizeof(KEYS[0]))
typedef char keys_size_check[N_KEYS <= 32u ? 1 : -1];

/* --- MODS.INI (keys and ranges as patcher.c accepts them) --- */

typedef struct {
    const char *key, *label;
    int16_t min, max, step, def;
    const char *const *choices;  /* optional labels for (val - min); NULL = numeric */
    uint8_t is_text;             /* 1: MODS.INI stores choices[val - min] instead of integer */
} mod_def_t;

static const char *const EYE_CHOICES[]    = {"right", "left"};
static const char *const BANNER_CHOICES[] = {".", "none"};
static const char *const AFC_CHOICES[]    = {"1:sticky", "2:calm", "3:stock", "4:fast", "5:snappy"};
static const char *const CROP_CHOICES[]   = {"1.3x", "1.7x"};

/* by group (MOD_GROUP); MODS.INI is written in this order, read in any */
static const mod_def_t MODS[] = {
    /* image */
    {"crop_43_mode",        "Crop 4:3 ->",        0,    1,  1,    1, CROP_CHOICES, 1},    /* K-3 III 1.3x / 1.7x */
    /* af */
    {"afc_sensitivity",     "AF.C Sensitivity",   1,    5,  1,    5, AFC_CHOICES, 0},     /* K-3 III 5-level AF.C */
    {"lv_af_speed",         "LV AF speed",     5000,12000,500, 9000, 0, 0},               /* still LV screw-drive */
    {"eye_af_side",         "Eye AF (LV face)",   1,    2,  1,    1, EYE_CHOICES, 0},     /* off = stock auto */
    {"focus_limit_pulses",  "Focus limit pulses", 500,16000,500, 3000, 0, 0},               /* universal AF limiter */
    /* video */
    {"bitrate_factor_pct",  "Movie bitrate",    100,  200, 10,  150, 0, 0},
    {"zebra_high",          "Zebra high",       200,  255,  5,  235, 0, 0},
    {"zebra_low",           "Zebra low",          0,   64,  4,   16, 0, 0},
    {"movie_af_speed",      "Movie AF speed",   400, 2500, 50, 1250, 0, 0},
    {"movie_af_wobble_pct", "Movie AF wobble",  25,  150,  5,   75, 0, 0},
    /* astro */
    {"astrotracer_speed_pct","AstroTracer speed", 25,  100, 25,   50, 0, 0},               /* 50 = Type 2 half-speed */
    /* system */
    {"usb_normal",          "USB as stock",       1,    1,  1,    1, 0, 0},               /* MSC/PTP instead of "PC DEBUG" */
    {"debug_banner",        "DebugMode label",    0,    1,  1,    0, BANNER_CHOICES, 1},  /* text value */
};
#define N_MODS ((int)(sizeof(MODS) / sizeof(MODS[0])))
/* The tab of each mod: the image ones under looks, zebra under views, focus / AF / astro tracking and the video
 * bitrate and time limit (heat, the AF and SR motors) under experimental, USB under settings. debug_banner is the
 * settings row "DebugMode label" (on/off), not a row of its own. */
static const uint8_t MOD_CAT[] = {CAT_IMAGE, CAT_FOCUS, CAT_FOCUS, CAT_FOCUS, CAT_FOCUS, CAT_MOVIE,
                                  CAT_LIVE, CAT_LIVE, CAT_MOVIE, CAT_MOVIE, CAT_ASTRO, CAT_SETTINGS, CAT_NONE};
/* the mods that drive the hardware (AF and SR motors, the movie encoder): a warning before one is switched on.
 * By MODS order: lv_af_speed, focus_limit_pulses, bitrate_factor_pct, movie_af_speed, movie_af_wobble_pct,
 * astrotracer_speed_pct. */
static const uint8_t MOD_WARN[] = {0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 1, 0, 0};
typedef char mod_warn_size_check[sizeof(MOD_WARN) / sizeof(MOD_WARN[0]) == N_MODS ? 1 : -1];
typedef char mod_cat_size_check[sizeof(MOD_CAT) / sizeof(MOD_CAT[0]) == N_MODS ? 1 : -1];
#define MOD_USB (N_MODS - 2)     /* usb_normal: the settings row USB (R_USB), with the USB connect app */
#define MOD_DEBUG (N_MODS - 1)   /* debug_banner: choices ".", "none"; on with "none" = no label */
/* the console's text for each mod (" Applies after a restart." follows) */
static const char *const MOD_HELP[] = {
    "The 4:3 crop setting becomes a 1.3x or 1.7x crop, as on the K-3 III.",
    "AF.C tracking in five steps, from sticky (holds through obstacles) to snappy (jumps to new subjects).",
    "Live view contrast AF speed with screw-drive lenses. Higher is faster, but may hunt.",
    "Live view face detection focuses on the right or the left eye. Off: the camera picks.",
    "How far the AF may drive the lens, in motor pulses, so it does not hunt through the whole range.",
    "Movie bitrate in % of stock: more detail, bigger files. The card must keep up.",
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
/* italic = read only (presets, board, key tester); upright = something OK / LEFT / RIGHT changes */
static int slant(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 1, 1); }

/* The header's KPx (the launcher's name): heavy geometric letters, italic, the x's down stroke with an inline stripe.
 * Runs per row (count, then start/length pairs), made by logo/kpx.py. The former KPX+ is kept in logo/kpxplus.h. */
#include "logo/kpx.h"
#define KPX_VERSION "0.8"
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

/* LCD OSD1 registers (as the loader's osd_set_fb writes them). The stock ScreenLcdController (0x406bf1d0) stops and
 * starts the layer (TRG, 0x4064e160 / 0x4064e114) and switches its areas (AREN, 0x4064e328) at run time, and the
 * stock GUI flips SA0 to its own buffers: any of these shows the camera's view (live view) through the menu. */
#define OSD1_REG(o)  (*(volatile uint32_t *)(0x200C7000u + (o)))
#define OSD1_TRG     0x100u
#define OSD1_RPGCTL  0x110u
#define OSD1_IDT     0x200u
#define OSD1_ISIZE0  0x400u
#define OSD1_SA0     0x440u
#define OSD1_HGA0    0x4C0u
#define OSD1_AREN    0x540u

static uint32_t retake_log;   /* the first few retakes are logged with what was changed */

/* 1 when OSD1 shows ours exactly as osd_set_fb set it, except maybe its address */
static int osd_layer_ours(void) {
    /* the fields as the stock driver masks them: running = TRG & 3 == 3 (0x4064e0e4), 10 area bits, format bits 0..2 */
    return (OSD1_REG(OSD1_TRG) & 3u) == 3u && (OSD1_REG(OSD1_AREN) & 0x3FFu) == 1u && (OSD1_REG(OSD1_IDT) & 7u) == 0u &&
           (OSD1_REG(OSD1_ISIZE0) & 0x3FFFFFFFu) == ((uint32_t)H << 16 | (uint32_t)W) &&
           (OSD1_REG(OSD1_HGA0) & 0xFFFFu) == KPHB_LCD_PITCH;
}

/* double buffered: draw() fills the hidden buffer, show() puts it on screen in one register update. While the layer is
 * ours only SA0 changes (latched at the next frame); restarting the running layer on every redraw made it blink. */
static void show(void) {
    api->dcache_clean(fb, W * H * 4u);
    if (shown && osd_layer_ours()) {
        OSD1_REG(OSD1_SA0) = (uint32_t)fb;
        OSD1_REG(OSD1_RPGCTL) = 1u;
    } else {
        api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
    }
    shown = fb;
}

/* Keep OSD1 on our buffer and running: something outside the paused tasks may still stop it, switch its areas or flip
 * it to a stock buffer. */
static void keep_osd(void) {
    if (!shown) return;
    uint32_t sa = OSD1_REG(OSD1_SA0);
    if (sa == (uint32_t)shown && osd_layer_ours()) return;
    if (retake_log < 4u) {
        retake_log++;
        api->printf("[MENU] OSD1 retaken: sa 0x%x trg 0x%x aren 0x%x idt 0x%x\n", sa, OSD1_REG(OSD1_TRG),
                    OSD1_REG(OSD1_AREN), OSD1_REG(OSD1_IDT));
    }
    api->osd_set_fb((uint32_t)shown, W, H, KPHB_LCD_PITCH);
    retakes++;
}

/* uptime seconds and the held keys: the board and key tester rows redraw when this changes */
static uint32_t info_state(void) {
    uint32_t held = 0;
    for (uint32_t i = 0; i < N_KEYS; i++)
        if (api->key_is_down(KEYS[i].id)) held |= 1u << i;
    return (api->ticks_ms() / 1000u) * 2654435761u ^ held;
}

/* --- APPS.INI --- */

/* APPS.INI without warn= (cards from before 2026-12-20): the apps that move the focus motor or run the encoder */
static int has(const char *s, const char *needle);
static int app_warn_default(const char *bin) {
    static const char *const RISKY[] = {"FOCSTACK", "STARAF", "FINEFOC", "MJPEG", "ASTRO3"};
    for (uint32_t i = 0; i < sizeof(RISKY) / sizeof(RISKY[0]); i++)
        if (has(bin, RISKY[i])) return 1;
    return 0;
}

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
                cur->warn = -1;   /* no warn= line (older APPS.INI): by its file name (app_warn_default) */
                cur->cat = CAT_NONE;
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len > 4 && starts(line, "cat=")) {
            const char *v = line + 4;
            uint32_t n = len - 4;
            cur->cat = str_eq_n(v, "settings", n) ? CAT_SETTINGS : CAT_NONE;
            for (int c = 0; c < N_CATS; c++)
                if (str_eq_n(v, CAT_NAME[c], n) || (c == CAT_LIVE && str_eq_n(v, "live", n)) ||
                    (c == CAT_FOCUS && str_eq_n(v, "focus", n))) cur->cat = (uint8_t)c;
        } else if (cur && len > 4 && starts(line, "tab=")) {   /* older cards: only settings is kept */
            if (str_eq_n(line + 4, "settings", len - 4)) cur->cat = CAT_SETTINGS;
        } else if (cur && len >= 6 && starts(line, "warn=")) {
            cur->warn = line[5] == '1';
        } else if (cur && len >= 4 && line[0] == 'b' && line[1] == 'g' && line[2] == '=') {
            cur->bg = line[3] == '1';
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
    for (int i = 0; i < n_apps; i++) {
        if (apps[i].cat == CAT_NONE) apps[i].cat = apps[i].bg ? CAT_LIVE : CAT_TOOLS;
        if (apps[i].warn < 0) apps[i].warn = app_warn_default(apps[i].bin);
    }
    api->printf("[MENU] %d apps in APPS.INI\n", n_apps);
}

/* --- FILMS.TXT (kp2/tools/kpfilms.py): "<style>  -> <film>  (details)" per line --- */

/* The styles in the order of the camera's Custom Image menu (not the order of the internal preset ids) */
static const char *const STYLES[] = {"Bright", "Natural", "Portrait", "Landscape", "Vibrant", "Radiant", "Muted",
                                     "Flat", "Bleach Bypass", "Reversal Film", "Monochrome", "Cross Processing"};
#define N_STYLES ((int)(sizeof(STYLES) / sizeof(STYLES[0])))
/* The camera's Custom Image. Read: setting 0xE6 (as fxhold's mono preset), whose value is the internal preset id, here
 * per STYLES entry (kp2 tools/kpfilms.py PRESET). Set: the firmware's own remote command `camctl_setci N` (debug shell),
 * which also switches the image pipeline (preset byte 0x410848F6, when the menu gives the camera back); writing setting
 * 0xE6 alone does not. The agent runs it (AGENT.IN `shell ...`): run from the menu's own task, the menu no longer
 * opened afterwards (QEMU). Sent once at close (ci_apply); the looks tab redraws each second (live_state).
 * Its N is the remote API's order (QEMU, fw 1.31: 0 Natural .. 4 Vibrant, 5 Radiant, 6 Muted, 7 Bleach Bypass,
 * 8 Reversal Film, 9 Monochrome, 10 Cross Processing, 12 Flat). */
static const uint8_t STYLE_PRESET[] = {1, 0, 2, 3, 4, 8, 5, 10, 7, 6, 11, 9};
static const uint8_t STYLE_SETCI[] = {1, 0, 2, 3, 4, 5, 6, 12, 7, 8, 9, 10};
typedef char style_preset_size_check[sizeof(STYLE_PRESET) == N_STYLES && sizeof(STYLE_SETCI) == N_STYLES ? 1 : -1];
#define FW_SETTING_FACTORY 0x4105C808u
#define FW_SETTING_GET     0x40731F34u
#define SETTING_CUSTOM_IMAGE 0xE6u

/* the STYLES index of the camera's Custom Image, -1 if unknown */
#ifdef KPX_SIM
uint32_t sim_custom_image(void);   /* the browser preview (sim/sim.c): no firmware to ask */
#endif
static int custom_image(void) {
#ifdef KPX_SIM
    uint32_t v = sim_custom_image();
#else
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return -1;
    uint32_t v = ((uint32_t (*)(uint32_t, uint32_t, uint32_t))FW_SETTING_GET)(svc, SETTING_CUSTOM_IMAGE, 0xFFu) & 0xFFu;
#endif
    for (int i = 0; i < N_STYLES; i++)
        if (STYLE_PRESET[i] == v) return i;
    return -1;
}

static int agent_cmd(const char *cmd);

static int set_custom_image(int i) {
    if (i < 0 || i >= N_STYLES) return 0;
    char cmd[32];
    put_s(put_u(put_s(cmd, "shell camctl_setci "), STYLE_SETCI[i]), "\n");
    return agent_cmd(cmd);
}
/* OK on a preset only chooses it (ci_pending); the camera gets one camctl_setci, for the last choice, once the menu
 * has given it back (ci_apply). Sent at each OK while the stock tasks were paused, a quick run of choices queued
 * preset loads, and a KP crashed in UiService during one (docs/handoff.md, 2026-12-20). */
static int ci_pending = -1;
static int ci_shown(void) { return ci_pending >= 0 ? ci_pending : custom_image(); }
static void ci_apply(void) {
    if (ci_pending < 0) return;
    int good = set_custom_image(ci_pending);
    api->printf("[MENU] custom image %s (%d) %s\n", STYLES[ci_pending], STYLE_PRESET[ci_pending], good ? "sent" : "failed");
    ci_pending = -1;
}
static char films[N_STYLES][52];
static uint8_t film_lut_only[N_STYLES];   /* the look is a 3D LUT alone ("(Adobe ..."): stock with LUTs off */
static uint8_t film_lut[N_STYLES];        /* the look adds a 3D LUT to its base ("(with 3D LUT)") */
static int n_films;                       /* -1: no FILMS.TXT on the card */

/* --- look set and strength (agent `style`; KPHB\STYLE.CFG = "<set> <pct>", no file = film 100) --- */
#define STYLE_CFG "C:\\KPHB\\STYLE.CFG"
#define STYLE_N   5
static const char *const STYLE_CFG_NAME[STYLE_N] = {"stock", "film", "modern", "adobe", "kf"};
static const char *const STYLE_LABEL[STYLE_N] = {"pentax", "film", "modern", "luts", "pentax kf"};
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
    for (int i = 0; i < N_STYLES; i++) films[i][0] = film_lut_only[i] = film_lut[i] = 0;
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
                else if (starts(v, "(with 3D LUT")) film_lut[i] = 1;
            n_films++;
        }
        line = next ? end + 1 : end;
    }
    api->printf("[MENU] %d films in FILMS.TXT\n", n_films);
}

static int save_mods(void);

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
    int retired_n = 0;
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
        /* Muted -> Mono has no row any more (the patcher still knows it): an active line is kept commented out */
        int retired = !known && !off && eq < len && str_eq_n(line, "custom_image_mono", eq);
        if (retired) retired_n++;
        if (!known && len && !str_eq_n(line, MODS_HEADER, len) && extra_len + len + 3u < sizeof(mods_extra)) {
            if (retired) mods_extra[extra_len++] = '#';
            for (uint32_t i = 0; i < len; i++) mods_extra[extra_len++] = line[i];
            mods_extra[extra_len++] = '\r';
            mods_extra[extra_len++] = '\n';
        }
        line = *end ? end + 1 : end;
    }
    if (retired_n) api->printf("[MENU] MODS.INI: custom_image_mono turned off (%d)\n", save_mods());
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
#define AGENT_IN "C:\\KPHB\\AGENT.IN"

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

/* Queues a command line for the agent: appended, so commands written before its next poll (250 ms) are all kept
 * (the agent deletes AGENT.IN after it reads it). Creates the file when there is none. */
static int agent_cmd(const char *cmd) {
    uint32_t h = 0, n = 0;
    while (cmd[n]) n++;
    if (!api->file_open(AGENT_IN, KPHB_O_APPEND, &h) && !api->file_open(AGENT_IN, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, cmd, n);
    api->file_close(h);
    return ok;
}

/* 1 when the card file and the agent command were written */
static int set_lut(int on) {
    int ok = on ? (api->file_delete(LUT_OFF_PATH), !file_exists(LUT_OFF_PATH))
                : write_file(LUT_OFF_PATH, "3D LUT grading off (launcher menu)\r\n");
    ok &= agent_cmd(on ? "lut master on\n" : "lut master off\n");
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
    ok &= agent_cmd(cmd);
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

/* --- auto launch (settings tab): KPHB\AUTO.ON = open the menu by itself once after power-on. No file (older
 * cards too) = off, the default */
#define AUTO_ON_PATH "C:\\KPHB\\AUTO.ON"
#define AUTO_DELAY_MS 2500u   /* after the menu task starts: the camera's own screen is up by then */
static uint8_t auto_on;

/* The hotkey: GREEN + a second button, chosen in settings (KPHB\HOTKEY.CFG: afael, fx1, fx2, fx3 or menu; no file
 * or an unknown word = afael, the AF/AE-L button). */
#define HOTKEY_CFG "C:\\KPHB\\HOTKEY.CFG"
enum { HK_AFAEL, HK_FX1, HK_FX2, HK_FX3, HK_MENU, N_HK };
static const char *const HK_CFG[N_HK] = {"afael", "fx1", "fx2", "fx3", "menu"};
static const char *const HK_NAME[N_HK] = {"af/ae-l", "fx1 (raw)", "fx2 erase", "fx3 (+/-)", "menu"};
static const char *const HK_LONG[N_HK] = {"GREEN + AF/AE-L", "GREEN + Fx1 (RAW)", "GREEN + Fx2 (ERASE)", "GREEN + Fx3 (+/-)",
                                          "GREEN + MENU"};
static int hotkey = HK_AFAEL;
static void load_hotkey(void) {
    char b[16];
    uint32_t h = 0, size = 0, n = 0;
    hotkey = HK_AFAEL;
    if (!api->file_open(HOTKEY_CFG, KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size >= sizeof(b)) size = sizeof(b) - 1u;
    if (!api->file_read(h, b, size)) size = 0;
    api->file_close(h);
    b[size] = 0;
    while (b[n] > ' ') n++;
    for (int i = 0; i < N_HK; i++)
        if (n && str_eq_n(b, HK_CFG[i], n) && !HK_CFG[i][n]) hotkey = i;
}
static int set_hotkey(int i) {
    char cfg[16];
    put_s(put_s(cfg, HK_CFG[i]), "\r\n");
    int ok = write_file(HOTKEY_CFG, cfg);
    if (ok) hotkey = i;
    api->printf("[MENU] hotkey %s (%d)\n", HK_CFG[i], ok);
    return ok;
}
/* the chosen second button is down (AF/AE-L: also the AF mode buttons, as before) */
static int hotkey_down(void) {
    switch (hotkey) {
    case HK_AFAEL:
        return api->key_is_down(KPHB_KEY_AFSTART) || api->key_is_down(KPHB_KEY_AFMODE) || api->key_is_down(KPHB_KEY_AFMDSEL);
    case HK_FX1: return api->key_is_down(KPHB_KEY_RAW) != 0;
    case HK_FX2: return api->key_is_down(KPHB_KEY_ERASE) != 0;
    case HK_MENU: return api->key_is_down(KPHB_KEY_MENU) != 0;
    default: return api->key_is_down(KPHB_KEY_XVAVSET) != 0;
    }
}

static int set_auto(int on) {
    int ok = on ? write_file(AUTO_ON_PATH, "open the KPx launcher at power-on (launcher menu)\r\n")
                : (api->file_delete(AUTO_ON_PATH), !file_exists(AUTO_ON_PATH));
    if (ok) auto_on = (uint8_t)on;
    api->printf("[MENU] auto launch %s (%d)\n", on ? "on" : "off", ok);
    return ok;
}

/* --- menu theme (looks tab, last row; KPHB\THEME.CFG = the cfg name, no file or an unknown name = the first) --- */
static void load_theme(void) { theme = kpx_theme_read(api); }

static int set_theme(int i) {
    palette = i >= THEME_MIXED ? 0 : i;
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
enum { R_APP, R_MOD, R_LOOKSET, R_STRENGTH, R_LUT, R_THEME, R_MASTER, R_AUTO, R_HOTKEY, R_DEBUG, R_USB, R_FILM, R_BOARD, R_KEYS, R_HEAD };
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
    add_row(TAB_LOOKS, R_HEAD, HEAD_PRESETS);
    for (int i = 0; i < N_STYLES; i++) add_row(TAB_LOOKS, R_FILM, i);
    add_row(TAB_SETTINGS, R_THEME, 0);
    add_row(TAB_SETTINGS, R_MASTER, 0);
    add_row(TAB_SETTINGS, R_AUTO, 0);
    add_row(TAB_SETTINGS, R_HOTKEY, 0);
    add_row(TAB_SETTINGS, R_DEBUG, MOD_DEBUG);
    /* USB: one row for the USB as stock mod (LEFT/RIGHT, at the next start) and the USB connect app (OK, now) */
    usb_app = -1;
    for (int i = 0; i < n_apps; i++)
        if (has(apps[i].bin, "USBCONN")) usb_app = i;
    add_row(TAB_SETTINGS, R_USB, MOD_USB);
    for (int i = 0; i < n_apps; i++)
        if (apps[i].cat == CAT_SETTINGS && i != usb_app) add_row(TAB_SETTINGS, R_APP, i);
    for (int m = 0; m < N_MODS; m++)
        if (MOD_CAT[m] == CAT_SETTINGS && m != MOD_USB) add_row(TAB_SETTINGS, R_MOD, m);
    add_row(TAB_SETTINGS, R_HEAD, HEAD_BOARD);
    add_row(TAB_SETTINGS, R_BOARD, 0);
    add_row(TAB_SETTINGS, R_KEYS, 0);
    for (int c = 0; c < N_CATS; c++) {   /* mods tab: a heading per topic that has something, its apps, its mods */
        int head = n_rows[TAB_MODS];
        add_row(TAB_MODS, R_HEAD, c);
        for (int i = 0; i < n_apps; i++)
            if (apps[i].cat == c) add_row(TAB_MODS, R_APP, i);
        for (int m = 0; m < N_MODS; m++)
            if (MOD_CAT[m] == c) add_row(TAB_MODS, R_MOD, m);
        if (n_rows[TAB_MODS] == head + 1) n_rows[TAB_MODS] = head;   /* empty topic: no heading */
    }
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
    {"Gold 200", 0, "Warm consumer colour negative: golden light, warm skin, gentle contrast. The holiday snapshot."},
    {"Portra", 0, "Portrait colour negative: true, warm skin tones, low contrast, soft highlights."},
    {"Velvia", 0, "Landscape slide film: deep, saturated greens and blues, strong contrast."},
    {"Pro 400H", 0, "Airy pastel colour, cool greens, soft contrast."},
    {"Kodachrome", 0, "Classic slide film: rich reds, deep blues, dense shadows."},
    {"Ektar", 0, "Fine-grain colour negative, the most saturated: vivid and crisp."},
    {"Provia", 0, "Neutral slide film: accurate colour, clean contrast, clear skies."},
    {"Tri-X", 0, "Classic black and white on grade 3 paper. The Filter Effect (yellow, orange, red) still works."},
    {"Vision3 500T", "2383", "Tungsten movie negative on a cinema print: teal shadows, warm skin, a soft roll-off."},
    {"5218", "2383", "Tungsten movie negative on a warm cinema print: rich and contrasty."},
    {"5218", "2395", "Tungsten movie negative on a softer, cooler cinema print."},
    {"REALA", 0, "Daylight movie negative on a gentle print: natural colour."},
    {"F125", "2393", "Daylight negative on a neutral print: clean and natural."},
    {"F125", "2395", "Daylight negative on a cooler, softer print."},
    {"ETERNA", "3510", "Low-saturation cinema negative: muted greens, quiet colour."},
    {"ETERNA", "2395", "Low-saturation cinema negative on a cooler print: muted, cross-printed colour."},
    {"5205", 0, "Daylight cinema negative on a cool print."},
    {"Candlelight", 0, "A warm orange glow, as by candlelight."},
    {"NightFromDay", 0, "Day for night: dark and blue, a night scene shot in daylight."},
    {"Soft Punch", 0, "Gentle contrast with a little more colour. Kind to people."},
    {"Clean Punch", 0, "Crisp contrast and clean, saturated colour."},
    {"Forest Green", 0, "Rich greens and earthy tones."},
    {"Sunset Red colours", 0, "Sunset red colours on cross-processing curves: shifted, surreal tones."},
    {"Sunset Red", 0, "Warm reds and oranges, glowing evening light."},
    {"FOV Classic Yellow", 0, "A warm, nostalgic yellow cast."},
    {"Cinema", 0, "Muted, filmic colour with soft contrast."},
    {"Teal & Orange", 0, "The blockbuster grade: cool teal shadows, warm orange skin."},
    {"B&W", 0, "Black and white on grade 4 paper: hard, punchy contrast."},
    {"Warm Gold", 0, "A warm golden cast over everything."},
    {"Rich", 0, "Deep, dense colour."},
    {"Powder Blue", 0, "Soft, cool, powdery blues."},
    {"Calm", 0, "Quiet, low contrast colour."},
    {"709", 0, "Flat video-standard rendering, made for grading later."},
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

/* A film name as it fits the presets' column: without "(...)" details and a trailing " print", ".." if still long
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
        put_s(p, a->bg ? ". OK to start or stop." : ". OK runs it; it comes back here.");
        break;
    }
    case R_MOD: put_s(put_s(line, MOD_HELP[rw->idx]), " OK on/off, left/right value. Applies after a restart."); break;
    case R_LOOKSET:
        put_s(line, "Which looks the Custom Image presets get: pentax (the camera's own), or a set on the card. "
                    "Re-select Custom Image in camera menu to apply.");
        break;
    case R_STRENGTH:
        put_s(line, "How much of the look set replaces the camera's look, 0 to 100 %. Re-select Custom Image in camera menu to apply.");
        break;
    case R_LUT: put_s(line, "Apply advanced 3D LUT film grading to JPEGs, adds ca. 4 s per shot processing time. "
                       "Not supported by all looks."); break;
    case R_THEME:
        put_s(line, "The colours of this menu: electric mint, baby pink, plasma blue, signal yellow, midnight, or mixed: one colour per tab.");
        break;
    case R_MASTER:
        put_s(line, "Apply the mods (rows tagged restart) at power-on. Off: the camera starts stock. After a restart. "
                    "Caution: most are untested on a camera!");
        break;
    case R_AUTO:
        put_s(line, "Open this menu by itself after power-on, instead of holding the hotkey. Half-press closes it as usual.");
        break;
    case R_HOTKEY:
        put_s(put_s(put_s(line, "The button held with GREEN to open this menu: AF/AE-L, Fx1 (RAW), Fx2 (ERASE), Fx3 "
                                "(+/-) or MENU. Now "), HK_LONG[hotkey]), ". Works at once.");
        break;
    case R_USB:
        put_s(line, "USB cable in: debug (PC DEBUG) or stock (drive, PTP). Left/right: after a restart. "
                    "OK: connect now (PTP).");
        break;
    case R_DEBUG:
        put_s(line, "The red DebugMode label on the screen. OK on/off; after a restart, with mods at boot on.");
        break;
    case R_FILM: {
        int i = rw->idx;
        p = put_s(line, STYLES[i]);
        p = put_s(p, ": ");
        if (film_shown(i)) {   /* the 3D LUT only where the look has one */
            short_film(p, films[i], 0);
            while (*p) p++;
            p = put_s(put_s(p, ". "), look_desc(films[i]));
            if (film_lut_only[i]) put_s(p, " A 3D LUT look.");
            else if (film_lut[i]) put_s(p, lut_on ? " With a 3D LUT." : " Its 3D LUT is off: base look only.");
        } else {
            p = put_s(p, films[i][0] ? "3D LUT look, shown with 3D LUTs on. Now stock: " : "the camera's own. ");
            put_s(p, STOCK_DESC[i]);
        }
        break;
    }
    case R_BOARD: {
        p = put_s(line, "KPx v" KPX_VERSION ". Board version 0x");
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
    int top = list_top(sel < 0 ? 0 : sel, n), number = 0;
    for (int i = 0; i < top; i++) number += rows[tab][i].kind != R_HEAD;
    for (int r = 0; r < VIS_ROWS && top + r < n; r++) {
        int i = top + r, y = ROW_Y + r * ROW_H, on_sel = i == sel;
        const row_t *rw = &rows[tab][i];
        if (rw->kind == R_HEAD) {   /* a heading (a topic of the mods tab, the presets, the board): a rule, never selected */
            int x = label(40, y + 1, CAT_NAME[rw->idx], C_TRIM, 2) + 12;
            fill(x, y + 16, 688 - x, 1, C_LINE);
            continue;
        }
        uint32_t c = row_start(y, on_sel, ++number), off = on_sel ? C_DARK : C_DIM;
        char v[52];
        switch (rw->kind) {
        case R_APP: {
            const app_t *a = &apps[rw->idx];
            if (a->bg) check_box(y, rw->idx == running, c);   /* only an overlay can be active while the menu is open */
            label(100, y, a->name, c, 2);
            if (tab == TAB_MODS) label(628, y + 8, a->bg ? "on/off" : "run", on_sel ? C_DARK : C_MUTED, 1);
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
        case R_AUTO:
            check_box(y, auto_on, auto_on ? c : off);
            setting(y, "Auto launch", auto_on ? "on" : "off", auto_on ? c : off);
            break;
        case R_HOTKEY: setting(y, "Hotkey green +", HK_NAME[hotkey], c); break;
        case R_USB:
            setting(y, "USB", mod_on[MOD_USB] ? "stock" : "debug", c);
            label(628, y + 8, "restart", on_sel ? C_DARK : mod_changed(MOD_USB) ? C_MARK : C_MUTED, 1);
            break;
        case R_DEBUG:
            setting(y, "DebugMode label", debug_label_shown() ? "on" : "off", c);
            label(628, y + 8, "restart", on_sel ? C_DARK : mod_changed(MOD_DEBUG) ? C_MARK : C_MUTED, 1);
            break;
        case R_FILM: {   /* italic; "*" in front: a 3D LUT alone; the box: the camera's Custom Image, OK selects it */
            int k = rw->idx, shown_ = film_shown(k);
            check_box(y, k == ci_shown(), on_sel ? C_DARK : (shown_ ? C_TEXT : C_DIM));
            int fx = 330;
            if (shown_ && film_lut_only[k]) {   /* the "*" in the theme's accent */
                short_film(v, films[k], FILM_CHARS - 1);
                fx = slant(fx, y, "*", on_sel ? C_DARK : C_ACCENT, 2);
            } else if (shown_) short_film(v, films[k], FILM_CHARS);
            else put_s(v, films[k][0] ? "stock (luts off)" : (n_films < 0 ? "?" : "stock"));
            slant(100, y, str_eq_n("Cross Processing", STYLES[k], 16) ? "Cross Process" : STYLES[k],
                  on_sel ? C_DARK : (shown_ ? C_TEXT : C_DIM), 2);
            slant(fx, y, v, on_sel ? C_DARK : !shown_ ? C_DIM : C_TEXT, 2);
            break;
        }
        case R_BOARD: slant(100, y, "KPx v" KPX_VERSION ", board, uptime", on_sel ? C_DARK : C_TEXT, 2); break;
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

/* What the open menu redraws on by itself: the board and key tester rows on the uptime and the held keys (only while
 * selected), the looks tab each second (the Custom Image box follows the camera). Else 0. */
static uint32_t live_state(int tab, int sel) {
    if (sel >= 0 && sel < tab_rows(tab) && (rows[tab][sel].kind == R_BOARD || rows[tab][sel].kind == R_KEYS))
        return info_state();
    return tab == TAB_LOOKS ? api->ticks_ms() / 1000u : 0;
}

/* The row after (dir 1) or before (dir -1) `sel`, headings skipped. Before the first: -1 (the tab bar); after the last,
 * or on a tab without rows: -2. Logs an app or mod row (tests find their row by name). */
static int next_row(int tab, int sel, int dir) {
    int n = tab_rows(tab);
    for (sel += dir; sel >= 0 && sel < n; sel += dir) {
        const row_t *rw = &rows[tab][sel];
        if (rw->kind == R_HEAD) continue;
        if (rw->kind == R_APP) api->printf("[MENU] at %s\n", apps[rw->idx].name);
        else if (rw->kind == R_MOD || rw->kind == R_USB) api->printf("[MENU] at %s\n", MODS[rw->idx].key);
        return sel;
    }
    return sel < 0 ? -1 : -2;
}

/* The warning before a feature that drives the hardware starts: a box in the crash red over the menu */
static int warn_open, warn_yes;
static row_t warn_row;
#define WARN_X 60
#define WARN_Y 95
#define WARN_W 600
#define WARN_H 285
static void draw_warning(void) {
    fill(WARN_X, WARN_Y, WARN_W, WARN_H, C_BG);
    box(WARN_X, WARN_Y, WARN_W, WARN_H, C_ERR, 3);
    text(WARN_X + 24, WARN_Y + 18, "Untested!", C_ERR, 3);
    text(WARN_X + 24, WARN_Y + 78, warn_row.kind == R_APP ? apps[warn_row.idx].name : MODS[warn_row.idx].label, C_TEXT, 2);
    text(WARN_X + 24, WARN_Y + 114, "Proceed with caution!", C_ERR, 2);
    text(WARN_X + 24, WARN_Y + 144, "Switch off and/or pull battery", C_ERR, 2);
    text(WARN_X + 24, WARN_Y + 174, "if camera gets stuck.", C_ERR, 2);
    for (int b = 0; b < 2; b++) {   /* cancel, ok */
        int x = WARN_X + 24 + b * 290, on = b == warn_yes;
        if (on) fill(x, WARN_Y + 222, 262, 42, C_ERR);
        else box(x, WARN_Y + 222, 262, 42, C_ERR, 2);
        text(x + (b ? 115 : 83), WARN_Y + 229, b ? "ok" : "cancel", on ? C_BG : C_ERR, 2);
    }
}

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
    fill(hx, 22, (unsaved ? 560 : 556) - hx, 1, C_LINE);
    if (unsaved) label(576, 6, "restart", C_MARK, 2);
    else text(568, 14, "v" KPX_VERSION "  fw 1.31", C_DIM, 1);

    /* tabs share the width: 231 px each for three, 172 for four */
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
        con_text(line, 1, "left/right: switch   down: select entry", C_DIM);
    } else if (tab == TAB_CRASH) {
        con_text(0, max, TAB_DESC[tab], C_TEXT);
    } else if (sel < tab_rows(tab)) {
        row_help(&rows[tab][sel], max);
    }
    fill(8, CON_Y, W - 16, 1, C_LINE);
    if (status[0]) con_text(4, 1, status, status_color());
    if (warn_open) draw_warning();
    show();
}

static void say_saved(void) {
    put_s(status, !save_mods() ? "could not write MODS.INI: card locked?"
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
            char *p = put_s(status, rc == 1 ? "started: " :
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
    case R_FILM: {   /* OK: chooses this preset; the camera switches to it when the menu closes (ci_apply) */
        if (!ok) return 0;
        ci_pending = rw->idx == custom_image() ? -1 : rw->idx;   /* back to the one in use: nothing to send */
        api->printf("[MENU] custom image %s (%d) chosen\n", STYLES[rw->idx], STYLE_PRESET[rw->idx]);
        copy_str(put_s(status, "Custom Image at close: "), STYLES[rw->idx], 16, sizeof(status) - 23u);
        return 0;
    }
    case R_USB:   /* LEFT/RIGHT: debug or stock at the next start (usb_normal); OK: USB connect now */
        if (dir) {
            if (mod_on[MOD_USB] != (dir > 0)) {
                mod_on[MOD_USB] = (uint8_t)(dir > 0);
                mod_val[MOD_USB] = 1;
                say_saved();
            }
            return 0;
        }
        if (usb_app < 0) {
            put_s(status, "no USB connect in APPS.INI");
            return 0;
        } else {
            row_t app = {R_APP, (uint8_t)usb_app};
            return row_key(&app, 1, 0);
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
                                                : "could not write STYLE.CFG: card locked?");
        return 0;
    }
    case R_STRENGTH: {
        int pct = ok ? (style_pct >= 100 ? 0 : style_pct + 10) : style_pct + 10 * dir;   /* OK: up in tens, round to 0 */
        pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
        put_s(status, set_style(style_set, pct) ? "strength changed: re-select Custom Image"
                                                : "could not write STYLE.CFG: card locked?");
        return 0;
    }
    case R_LUT: {
        int want = ok ? !lut_on : dir > 0;
        if (want != lut_on || ok)
            put_s(status, set_lut(want) ? (want ? "3D LUTs on (now and after restart)" : "3D LUTs off (now and after restart)")
                                        : "could not write LUT.OFF: card locked?");
        return 0;
    }
    case R_THEME: {
        int t = (theme + (ok ? 1 : dir) + N_THEMES) % N_THEMES;
        if (set_theme(t)) put_s(put_s(status, "theme "), THEMES[t].name);
        else put_s(status, "could not write THEME.CFG: card locked?");
        return 0;
    }
    case R_MASTER: {
        int want = ok ? !mods_master : dir > 0;
        if (want != mods_master || ok)
            put_s(status, !set_mods(want) ? "could not write MODS.OFF: card locked?"
                          : !want ? "mods off after restart"
                          : has_patcher() ? "mods on after restart"
                                          : "on, but no KPHB\\PATCHER.KPH on the card");
        return 0;
    }
    case R_HOTKEY: {
        int k = (hotkey + (ok ? 1 : dir) + N_HK) % N_HK;
        if (set_hotkey(k)) put_s(put_s(status, "hotkey "), HK_LONG[k]);
        else put_s(status, "could not write HOTKEY.CFG: card locked?");
        return 0;
    }
    case R_AUTO: {
        int want = ok ? !auto_on : dir > 0;
        if (want != auto_on || ok)
            put_s(status, !set_auto(want) ? "could not write AUTO.ON: card locked?"
                          : want ? "auto launch on: opens after power-on" : "auto launch off");
        return 0;
    }
    default:   /* the board, the key tester and headings: only to read */
        return 0;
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

/* tab: TAB_CRASH when a caught fault opened the menu, else -1 (looks). It opens with the tab bar focused, so that
 * LEFT/RIGHT pick a tab at once; DOWN or OK go into the list. */
/* What an open menu shows, read from the card (menu_session; the browser preview, sim/, calls it too) */
static void menu_load(int tab) {
    load_mods();
    mark_saved();
    load_style();
    load_films();
    load_theme();
    palette = theme >= THEME_MIXED ? 0 : theme;
    build_rows();
    mods_master = !file_exists(MODS_OFF_PATH);
    ci_pending = -1;
    warn_open = 0;
    auto_on = (uint8_t)file_exists(AUTO_ON_PATH);
    load_hotkey();
    lut_on = (uint8_t)!file_exists(LUT_OFF_PATH);
    bsod = tab == TAB_CRASH;   /* crash_new() just copied the record from the agent */
    if (!bsod) load_crash();
    n_tabs = crash[0] ? 4 : 3;
}

enum { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_INFO };

/* One press of UP, DOWN, LEFT, RIGHT, OK or INFO in the open menu (not on the blue screen); updates tab and sel.
 * 1: an app ran full screen (its last key is not a press here). */
/* Does OK on this row start something that drives the hardware? Then the warning first. Only switching on or
 * starting: switching off, stopping and changing a value need none. */
static int needs_warning(const row_t *rw, int ok) {
    if (!ok) return 0;
    if (rw->kind == R_APP) {   /* an overlay: not when it stops, nor when another overlay runs (it cannot start) */
        const app_t *ap = &apps[rw->idx];
        return ap->warn && !(ap->bg && running >= 0);
    }
    if (rw->kind == R_MOD) return MOD_WARN[rw->idx] && !mod_on[rw->idx];
    return 0;
}

static int menu_key(int k, int *tab_p, int *sel_p) {
    int tab = *tab_p, sel = *sel_p, ran = 0;
    int ok = k == K_OK, dir = k == K_LEFT ? -1 : k == K_RIGHT ? 1 : 0;
    if (warn_open) {   /* the warning: LEFT/RIGHT pick cancel or ok, OK takes it, any other key cancels */
        if (dir) warn_yes = dir > 0;
        else {
            int go = ok && warn_yes;
            api->printf("[MENU] warning %s\n", go ? "ok" : "cancel");
            warn_open = 0;
            if (go) ran = row_key(&warn_row, 1, 0);
            else put_s(status, "cancelled");
        }
        return ran;
    }
    if (k == K_UP && sel >= 0) sel = next_row(tab, sel, -1);   /* above the first row: the tab bar (-1) */
    else if (k == K_DOWN) {
        int to = next_row(tab, sel, 1);
        if (to >= 0) sel = to;   /* past the last row: stays */
    }
    if (k == K_INFO || (sel < 0 && dir)) {   /* INFO, or LEFT/RIGHT on the tab bar: another tab */
        int next = k == K_INFO || dir > 0;   /* no %: the app links no divide routine */
        tab = next ? (tab + 1 < n_tabs ? tab + 1 : 0) : (tab > 0 ? tab - 1 : n_tabs - 1);
        sel = sel < 0 ? -1 : next_row(tab, -1, 1);   /* the focus stays on the tab bar, or the first row */
        if (sel < -1) sel = -1;
        status[0] = 0;
    } else if (ok && tab == TAB_CRASH) {   /* the crash tab has no rows: OK deletes the record */
        if (crash[0]) {
            int gone = api->file_delete("C:\\KPHB\\CRASH.TXT");
            crash[0] = 0;
            put_s(status, gone ? "CRASH.TXT deleted" : "no CRASH.TXT on the card");
        }
    } else if (sel < 0) {   /* OK on the tab bar: into the list */
        if (ok && next_row(tab, -1, 1) >= 0) sel = next_row(tab, -1, 1);
    } else {
        if (sel < tab_rows(tab) && needs_warning(&rows[tab][sel], ok)) {
            warn_row = rows[tab][sel];
            warn_open = 1;
            warn_yes = 0;   /* cancel is the default */
            api->printf("[MENU] warning %s\n", warn_row.kind == R_APP ? apps[warn_row.idx].name : MODS[warn_row.idx].key);
        } else if ((ok || dir) && sel < tab_rows(tab) && row_key(&rows[tab][sel], ok, dir)) ran = 1;
    }
    *tab_p = tab;
    *sel_p = sel;
    return ran;
}

static void menu_session(int tab) {
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    /* Read the card before pausing stock tasks to avoid contending on FileSystemService locks */
    menu_load(tab);
    if (tab < 0) tab = TAB_LOOKS;
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int sel = -1;   /* -1: the tab bar */
    uint32_t info = 0;
    retakes = 0;
    retake_log = 0;
    shown = 0;
    uint8_t prev[6] = {1, 1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[6] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO};
    draw(tab, sel);
    wait_release();
    for (;;) {
        /* MENU, ERASE or a half-press of the shutter close the menu */
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_SWS)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;
        int dirty = 0;
        if (live_state(tab, sel) != info) {
            info = live_state(tab, sel);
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
                if (menu_key(k, &tab, &sel)) down = 0;   /* an app ran full screen: its last key is not a press here */
            }
            prev[k] = down;
        }
        if (dirty) draw(tab, sel);
        keep_osd();
        api->sleep_ms(4);   /* a stock change shows for at most about one frame */
    }
    api->osd_set_fb(ofb, ow, oh, op);
    shown = 0;
    wait_release();
    api->camera_pause(0);
    api->printf("[MENU] close (OSD1 taken back %u times)\n", retakes);
    ci_apply();   /* the preset chosen in the menu, now that the camera runs again */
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
    load_hotkey();
    api->printf("[MENU] resident: hold %s to open\n", HK_LONG[hotkey]);
    uint32_t held = 0;
    if (file_exists(AUTO_ON_PATH)) {   /* auto launch: once per power-on, after the camera's own screen is up */
        api->sleep_ms(AUTO_DELAY_MS);
        api->printf("[MENU] auto launch\n");
        menu_session(crash_new() ? TAB_CRASH : -1);   /* a fault caught meanwhile: its tab, as the loop would */
    }
    for (;;) {
        api->sleep_ms(50);
        /* GREEN + the chosen button (settings: AF/AE-L, Fx1, Fx2, Fx3 or MENU) is the hotkey */
        int combo = api->key_is_down(KPHB_KEY_GREEN) && hotkey_down() &&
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
