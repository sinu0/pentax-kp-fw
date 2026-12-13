/*
 * KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + an AF button (AF, AF mode, AF area) held for 300 ms (not while the shutter is pressed) opens the menu: the stock
 * camera tasks are paused (api->camera_pause), the menu draws on its own OSD1 buffer, and closes with MENU or ERASE
 * (or the power switch) back to the camera.
 *   Apps tab: the entries of C:\KPHB\APPS.INI ([Name] / bin= / desc= / bg=1); OK runs one (api->exec_kphb) and
 *   comes back; a bg=1 app (an overlay) starts in the background instead (api->spawn_kphb) and OK again stops it.
 *   Its check box is filled while it runs.
 *   Mods tab: row 1 the look set (pentax / film / modern / adobe / pentax kf), row 2 its strength, row 3 3D LUTs, row 4 mods at boot (KPHB/MODS.OFF = off), then the runtime mods of C:\KPHB\MODS.INI (patcher.kphb applies them at the next boot): OK turns one
 *   on/off, LEFT/RIGHT change its value, "Save" writes the file; lines it does not know (patch32=...) are kept.
 *   Info tab: board version, uptime, the film per Custom Image style (C:\KPHB\FILMS.TXT, in the order of the
 *   camera's Custom Image menu) and the keys held now (a live key tester).
 *   Crash tab: the last record of the agent's exception catcher (C:\KPHB\CRASH.TXT); OK deletes it. When the agent
 *   catches a fault (it parks the faulting task, the camera runs on) the menu opens on this tab by itself.
 * INFO goes to the next tab.
 * Two looks: the classic one (default) and a terminal-style neon one, picked by the card file C:\KPHB\NEON.ON.
 * Needs KPHB API v2 (loader_ram.bin).
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

#define W        KPHB_LCD_W
#define H        KPHB_LCD_H
#define MAX_APPS 20
#define VIS_ROWS 9
#define HOLD_MS  300u

/* 0xAABBGGRR. Deep blue-black ground, indigo hairlines, the selection as a bright aqua bar, a little pink trim. */
#define C_BG     0xFF120A0Au
#define C_PANEL  0xFF1A0F0Fu
#define C_LINE   0xFF4A2626u
#define C_MUTED  0xFF885A5Eu   /* decoration only, never information */
#define C_DIM    0xFFC8969Au
#define C_TEXT   0xFFFFE6E8u
#define C_DARK   0xFF120A0Au
#define C_HI     0xFFFFF000u   /* the selection */
#define C_TRIM   0xFFD62BFFu   /* name and frame corners */
#define C_MARK   0xFF00F2FFu   /* edited, not saved */
#define C_OK     0xFF6EAE5Fu
#define C_ERR    0xFF5A60D0u
#define C_WHITE  0xFFF0F0F0u   /* blue screen only */

/* layout: header, tabs, the framed panel with VIS_ROWS rows, three footer lines */
#define TAB_Y    44
#define PANEL_Y  90
#define PANEL_H  316
#define ROW_Y    95
#define ROW_H    34

static const kphb_api_t *api;
static uint32_t *fb;        /* the buffer being drawn: never the one on screen */
static uint32_t *bufs[2], *shown;
static uint32_t retakes;   /* times OSD1 was found on another buffer (a stock flip): logged at close */

typedef struct {
    char name[24];
    char bin[64];
    char desc[64];
    int bg;   /* bg=1: runs in the background beside the camera (overlays) */
} app_t;

static app_t apps[MAX_APPS];
static int n_apps;
static uint8_t neon;       /* KPHB\NEON.ON on the card: the neon look */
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

static const mod_def_t MODS[] = {
    {"bitrate_factor_pct",  "Bitrate %",        100,  200, 10,  150, 0, 0},
    {"no_25min_limit",      "No 25 min limit",    1,    1,  1,    1, 0, 0},
    {"zebra_high",          "Zebra high",       200,  255,  5,  235, 0, 0},
    {"zebra_low",           "Zebra low",          0,   64,  4,   16, 0, 0},
    {"movie_af_speed",      "Movie AF speed",   400, 2500, 50, 1250, 0, 0},
    {"movie_af_wobble_pct", "Movie AF wobble %", 25,  150,  5,   75, 0, 0},
    {"lv_af_speed",         "LV AF speed",     5000,12000,500, 9000, 0, 0},               /* still LV screw-drive */
    {"focus_limit_pulses",  "Focus Limit pls",  500,16000,500, 3000, 0, 0},               /* universal AF limiter */
    {"eye_af_side",         "Eye AF (LV face)",   1,    2,  1,    1, EYE_CHOICES, 0},     /* off = stock auto */
    {"afc_sensitivity",     "AF.C Sensitivity",   1,    5,  1,    5, AFC_CHOICES, 0},     /* K-3 III 5-level AF.C */
    {"astrotracer_speed_pct","AstroTracer %",    25,  100, 25,   50, 0, 0},               /* 50 = Type 2 half-speed */
    {"custom_image_radiant","Radiant -> KF",      0,    5,  1,    0, CIM_CHOICES, 1},     /* 6 KF v1.33 looks */
    {"custom_image_mono",   "Muted -> Mono",      0,    5,  1,    1, MONO_CHOICES, 1},    /* K-3 III Mono / filters */
    {"crop_43_mode",        "Crop 4:3 ->",        0,    1,  1,    1, CROP_CHOICES, 1},    /* K-3 III 1.3x / 1.7x */
    {"usb_normal",          "USB as stock",       1,    1,  1,    1, 0, 0},               /* MSC/PTP instead of "PC DEBUG" */
    {"debug_banner",        "DebugMode label",    0,    1,  1,    0, BANNER_CHOICES, 1},  /* text value */
};
#define N_MODS ((int)(sizeof(MODS) / sizeof(MODS[0])))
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

/* text at scale s (2: 16x32 cells, 45 per line); returns the x after it. lower: show ASCII in lower case (drawing only:
 * the strings keep their case, MODS.INI stores some of them) */
static int glyphs(int x, int y, const char *s, uint32_t c, int sc, int lower) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        if (lower && ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc, y + r * sc, sc, sc, c);
    }
    return x;
}

static int text(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 0); }
static int label(int x, int y, const char *s, uint32_t c, int sc) { return glyphs(x, y, s, c, sc, 1); }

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
    if (starts(status, "started") || starts(status, "saved") || starts(status, "3D LUTs")) return C_OK;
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
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len >= 4 && line[0] == 'b' && line[1] == 'g' && line[2] == '=') {
            cur->bg = line[3] == '1';
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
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

/* --- 3D LUT master switch (Mods tab, first row; works at once, not through MODS.INI) ---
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

/* --- runtime mods master switch (Mods tab, second row; kept on the card at once, read by patcher.kphb at boot) */
#define MODS_OFF_PATH "C:\\KPHB\\MODS.OFF"
static uint8_t mods_master;

static int set_mods(int on) {
    int ok = on ? (api->file_delete(MODS_OFF_PATH), !file_exists(MODS_OFF_PATH))
                : write_file(MODS_OFF_PATH, "runtime mods off (launcher menu)\r\n");
    if (ok) mods_master = (uint8_t)on;
    api->printf("[MENU] mods %s (%d)\n", on ? "on" : "off", ok);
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
    text(40, 24, ":(", C_TEXT, 4);
    text(40, 100, "KPHB caught an error", C_TEXT, 2);
    char row[92];
    const char *l = crash_line(crash, row, sizeof(row));
    int fw = 0;
    for (const char *q = row; *q; q++) if (q[0] == '(' && q[1] == 'f') fw = 1;
    text(40, 140, fw ? "in firmware code (a mod may have caused it)." : "in a KPHB module (one of our mods).", C_TEXT, 1);
    text(40, 158, "That task is stopped; the camera runs on. Power-cycle it soon.", C_TEXT, 1);
    int y = 196;
    for (int first = 1; l && y < (int)H - 64; first = 0) {
        if (!first) l = crash_line(l, row, sizeof(row));
        if (!l || !row[0]) break;
        if (row[0] == 't' && row[1] == 'a') continue;   /* "task N parked ...": said above */
        text(40, y, row, first ? C_TEXT : 0xFFE0C0C0u, 1);
        y += 18;
    }
    text(40, H - 56, "Saved to C:\\KPHB\\CRASH.TXT (and the Studio camera log).", C_TEXT, 1);
    text(40, H - 34, "MENU: back to the camera    INFO: KPHB menu", C_TEXT, 1);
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

static void draw_mods(int sel) {
    int total = N_MODS + 5;   /* look set, strength, 3D LUTs, mods at boot, then the mods, then Save */
    int top = list_top(sel, total);
    for (int r = 0; r < VIS_ROWS && top + r < total; r++) {
        int i = top + r, y = ROW_Y + r * ROW_H, on_sel = i == sel;
        if (i == N_MODS + 4) {
            uint32_t c = row_start(y, on_sel, i + 1);
            box(68, y + 2, 88, 28, c, 2);
            label(80, y, "Save", c, 2);
            continue;
        }
        uint32_t c = row_start(y, on_sel, i + 1);
        uint32_t off = on_sel ? C_DARK : C_DIM;
        if (i < 2) {
            char v[8];
            if (i == 1) put_s(put_u(v, style_pct), "%");
            label(100, y, i == 0 ? "Looks" : "Strength", c, 2);
            label(544, y, i == 0 ? STYLE_LABEL[style_set] : v, i == 1 && !style_set ? off : c, 2);
            continue;
        }
        if (i == 2) {
            check_box(y, lut_on, lut_on ? c : off);
            label(100, y, "3D LUTs", lut_on ? c : off, 2);
            label(544, y, lut_on ? "on" : "off", lut_on ? c : off, 2);
            continue;
        }
        if (i == 3) {
            check_box(y, mods_master, mods_master ? c : off);
            label(100, y, "Mods at boot", mods_master ? c : off, 2);
            label(544, y, mods_master ? "on" : "off", mods_master ? c : off, 2);
            continue;
        }
        int m = i - 4;
        check_box(y, mod_on[m], mod_on[m] ? c : off);
        label(100, y, MODS[m].label, mod_on[m] ? c : off, 2);
        char v[16];
        if (MODS[m].choices) put_s(v, MODS[m].choices[mod_val[m] - MODS[m].min]);
        else if (MODS[m].min == MODS[m].max) put_s(v, "");
        else put_u(v, (uint32_t)mod_val[m]);
        label(544, y, v, mod_on[m] ? c : off, 2);
        if (mod_changed(m)) fill(678, y + 12, 8, 8, on_sel ? C_DARK : C_MARK);
    }
    scroll_gauge(top, total);
    if (sel == 0) label(16, 412, "left/right: camera looks or a set of your own. then re-select the Custom Image", C_DIM, 1);
    if (sel == 1) label(16, 412, "left/right: how strong the set is. then re-select the Custom Image", C_DIM, 1);
    if (sel == 2) label(16, 412, "3D LUT film grading of stills (~4 s per shot), switched at once and kept", C_DIM, 1);
    if (sel == 3) label(16, 412, "apply the mods below at power-on; kept at once, restart the camera", C_DIM, 1);
}

static void draw_apps(int sel) {
    if (!n_apps) label(32, ROW_Y + 8, "no apps: C:\\KPHB\\APPS.INI is missing", C_DIM, 1);
    int top = list_top(sel, n_apps);
    for (int r = 0; r < VIS_ROWS && top + r < n_apps; r++) {
        int i = top + r, y = ROW_Y + r * ROW_H;
        uint32_t c = row_start(y, i == sel, i + 1);
        if (apps[i].bg) check_box(y, i == running, c);   /* only an overlay can be active while the menu is open */
        label(100, y, apps[i].name, c, 2);
        if (apps[i].bg) label(628, y + 8, "overlay", i == sel ? C_DARK : C_DIM, 1);
    }
    scroll_gauge(top, n_apps);
    if (sel < n_apps) label(16, 412, apps[sel].desc, C_DIM, 1);
}

static void draw_info(void) {
    char line[48], *p;
    p = put_s(line, "board ver 0x");
    uint32_t bv = *(const volatile uint8_t *)api->board_ver_addr;
    *p++ = "0123456789ABCDEF"[bv >> 4];
    *p++ = "0123456789ABCDEF"[bv & 15u];
    p = put_s(p, "    uptime ");
    p = put_u(p, api->ticks_ms() / 1000u);
    put_s(p, " s");
    text(32, 100, line, C_TEXT, 1);
    fill(16, 120, W - 32, 1, C_LINE);
    label(32, 126, "custom image", C_DIM, 1);
    label(184, 126, "film", C_DIM, 1);
    p = put_s(line, "looks ");
    p = put_s(p, STYLE_LABEL[style_set]);
    if (style_set) put_s(put_u(put_s(p, " "), style_pct), "%");
    label(400, 100, line, C_TEXT, 1);
    if (n_films < 0) label(400, 126, "no film list on the card", C_DIM, 1);
    for (int i = 0; i < N_STYLES; i++) {
        int y = 146 + i * 18;
        int off = film_lut_only[i] && !lut_on;
        int set = films[i][0] && !off;
        label(32, y, STYLES[i], set ? C_TEXT : C_DIM, 1);
        label(184, y, set ? films[i] : (off ? "stock (3d luts off)" : (n_films < 0 ? "?" : "stock")),
              set ? C_TEXT : C_DIM, 1);
        if (set && film_lut_only[i]) label(624, y, "lut only", C_DIM, 1);
    }
    fill(16, 366, W - 32, 1, C_LINE);
    label(32, 378, "keys held", C_DIM, 1);
    int x = 120, y = 376, none = 1;
    for (uint32_t i = 0; i < N_KEYS; i++) {
        if (!api->key_is_down(KEYS[i].id)) continue;
        int w = 8;
        for (const char *q = KEYS[i].name; *q; q++) w += 8;
        if (x + w > (int)W - 32) break;
        fill(x, y, w, 20, C_HI);
        label(x + 4, y + 2, KEYS[i].name, C_DARK, 1);
        x += w + 6;
        none = 0;
    }
    if (none) label(120, 378, "none. hold a key to test it", C_DIM, 1);
}

static void draw_crash(void) {
    if (!crash[0]) label(32, ROW_Y + 8, "no crash caught", C_DIM, 1);
    int y = ROW_Y + 8;
    char row[86];
    for (const char *l = crash; (l = crash_line(l, row, sizeof(row))) && y < PANEL_Y + PANEL_H - 20; y += 20)
        text(20, y, row, y == ROW_Y + 8 ? C_MARK : C_TEXT, 1);
}

static void draw_neon(int tab, int sel) {
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, C_BG);

    /* header: name, a rule, and the unsaved mark or the firmware */
    int unsaved = 0;
    for (int i = 0; i < N_MODS; i++) unsaved |= mod_changed(i);
    text(16, 6, "kphb", C_TRIM, 2);
    text(88, 14, "// pentax kp", C_DIM, 1);
    fill(200, 22, unsaved ? 360 : 416, 1, C_LINE);
    if (unsaved) label(576, 6, "unsaved", C_MARK, 2);
    else text(632, 14, "fw 1.31", C_DIM, 1);

    static const char *const TABS[4] = {"apps", "mods", "info", "crash"};
    for (int i = 0; i < 4; i++) {
        int x = 8 + i * 177;
        if (i == tab) fill(x, TAB_Y, 172, 38, C_HI);
        else box(x, TAB_Y, 172, 38, C_LINE, 1);
        char num[3] = {'0', (char)('1' + i), 0};
        text(x + 12, TAB_Y + 11, num, i == tab ? C_DARK : C_MUTED, 1);
        text(x + 40, TAB_Y + 3, TABS[i], i == tab ? C_DARK : C_DIM, 2);
    }

    fill(8, PANEL_Y, W - 16, PANEL_H, C_PANEL);
    box(8, PANEL_Y, W - 16, PANEL_H, C_LINE, 1);
    corners(8, PANEL_Y, W - 16, PANEL_H, C_TRIM);

    const char *keys;
    if (tab == 0) {
        draw_apps(sel);
        keys = "up/down choose   ok run   info next tab   menu close";
    } else if (tab == 1) {
        draw_mods(sel);
        keys = "ok on/off   left/right value   save: applied at next start   info next tab";
    } else if (tab == 2) {
        draw_info();
        keys = "info next tab   menu close";
    } else {
        draw_crash();
        keys = "ok delete CRASH.TXT   info next tab   menu close";
    }
    if (status[0]) label(16, 432, status, status_color(), 1);
    else if (tab == 1 && unsaved) label(16, 432, "not saved: closing the menu drops these changes", C_MARK, 1);
    fill(8, 453, W - 16, 1, C_LINE);
    text(16, 459, keys, C_DIM, 1);
    show();
}

/* --- the classic look (default) --- */
#define K_BG   0xFF2A1E16u
#define K_BAR  0xFF6B3F1Cu
#define K_SEL  0xFF2C9BE8u
#define K_TEXT 0xFFF0F0F0u
#define K_DIM  0xFFA09080u
#define K_DARK 0xFF101010u
#define K_ROWS 9
#define K_ROW  36

static void classic_arrows(int top, int total, int y) {
    if (top > 0) text(W - 28, y, "^", K_DIM, 2);
    if (top + K_ROWS < total) text(W - 28, y + (K_ROWS - 1) * K_ROW, "v", K_DIM, 2);
}

static void draw_classic(int tab, int sel) {
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, K_BG);
    fill(0, 0, W, 48, K_BAR);
    text(16, 8, "KPHB", K_TEXT, 2);
    static const char *const TABS[4] = {"Apps", "Mods", "Info", "Crash"};
    for (int i = 0; i < 4; i++) {
        if (i == tab) fill(120 + i * 128, 4, 120, 40, K_SEL);
        text(136 + i * 128, 8, TABS[i], i == tab ? K_DARK : K_TEXT, 2);
    }
    const char *keys;
    if (tab == 1) {
        int total = N_MODS + 5, unsaved = 0;   /* look set, strength, 3D LUTs, mods at boot, then the mods, then Save */
        int top = list_top(sel, total);
        for (int i = 0; i < N_MODS; i++) unsaved |= mod_changed(i);
        for (int r = 0; r < K_ROWS && top + r < total; r++) {
            int i = top + r, y = 60 + r * K_ROW;
            uint32_t c = i == sel ? K_DARK : K_TEXT, off = i == sel ? K_DARK : K_DIM;
            if (i == sel) fill(8, y, W - 16, K_ROW, K_SEL);
            if (i == N_MODS + 4) {
                text(24, y + 2, "Save", c, 2);
                continue;
            }
            if (i < 2) {
                char v[8];
                if (i == 1) put_s(put_u(v, style_pct), "%");
                text(88, y + 2, i == 0 ? "Looks" : "Strength", c, 2);
                text(544, y + 2, i == 0 ? STYLE_LABEL[style_set] : v, i == 1 && !style_set ? off : c, 2);
                continue;
            }
            if (i == 2) {
                text(24, y + 2, lut_on ? "[x]" : "[ ]", c, 2);
                text(88, y + 2, "3D LUTs", lut_on ? c : off, 2);
                continue;
            }
            if (i == 3) {
                text(24, y + 2, mods_master ? "[x]" : "[ ]", c, 2);
                text(88, y + 2, "Mods at boot", mods_master ? c : off, 2);
                continue;
            }
            int m = i - 4;
            text(24, y + 2, mod_on[m] ? "[x]" : "[ ]", c, 2);
            text(88, y + 2, MODS[m].label, mod_on[m] ? c : off, 2);
            char v[16];
            if (MODS[m].choices) put_s(v, MODS[m].choices[mod_val[m] - MODS[m].min]);
            else if (MODS[m].min == MODS[m].max) put_s(v, "");
            else put_u(v, (uint32_t)mod_val[m]);
            text(544, y + 2, v, c, 2);
            if (mod_changed(m)) text(660, y + 2, "*", c, 2);
        }
        classic_arrows(top, total, 60);
        if (!status[0] && sel == 0) text(24, H - 56, "LEFT/RIGHT: camera looks or a set. Then re-select the Custom Image", K_DIM, 1);
        else if (!status[0] && sel == 1) text(24, H - 56, "LEFT/RIGHT: strength of the set. Then re-select the Custom Image", K_DIM, 1);
        else if (!status[0] && sel == 2) text(24, H - 56, "3D LUT film grading of stills, switched at once and kept", K_DIM, 1);
        else if (!status[0] && sel == 3) text(24, H - 56, "apply the mods below at power-on; restart the camera", K_DIM, 1);
        else if (!status[0] && unsaved) text(24, H - 56, "* not saved: closing the menu drops these changes", K_DIM, 1);
        keys = "OK on/off  LEFT/RIGHT value  Save: applied at next start  INFO tab";
    } else if (tab == 0) {
        if (!n_apps) text(24, 80, "no C:\\KPHB\\APPS.INI", K_DIM, 2);
        int top = list_top(sel, n_apps);
        for (int r = 0; r < K_ROWS && top + r < n_apps; r++) {
            int i = top + r, y = 60 + r * K_ROW;
            uint32_t c = i == sel ? K_DARK : K_TEXT;
            if (i == sel) fill(8, y, W - 16, K_ROW, K_SEL);
            if (apps[i].bg) text(24, y + 2, i == running ? "[x]" : "[ ]", c, 2);   /* only overlays stay active */
            text(88, y + 2, apps[i].name, c, 2);
        }
        classic_arrows(top, n_apps, 60);
        if (!status[0] && sel < n_apps) text(24, H - 56, apps[sel].desc, K_DIM, 1);
        keys = "UP/DOWN choose  OK run  INFO next tab  MENU close";
    } else if (tab == 3) {
        if (!crash[0]) text(24, 80, "no crash caught", K_DIM, 2);
        int y = 60;
        char row[86];
        for (const char *l = crash; (l = crash_line(l, row, sizeof(row))) && y < (int)H - 60; y += 20)
            text(8, y, row, y == 60 ? K_SEL : K_TEXT, 1);
        keys = "OK delete CRASH.TXT  INFO next tab  MENU close";
    } else {
        char line[48], *p;
        p = put_s(line, "board ver 0x");
        uint32_t bv = *(const volatile uint8_t *)api->board_ver_addr;
        *p++ = "0123456789ABCDEF"[bv >> 4];
        *p++ = "0123456789ABCDEF"[bv & 15u];
        p = put_s(p, "    uptime ");
        p = put_u(p, api->ticks_ms() / 1000u);
        put_s(p, " s");
        text(24, 58, line, K_TEXT, 1);
        text(24, 82, "Custom Image", K_DIM, 1);
        text(184, 82, "Film", K_DIM, 1);
        p = put_s(line, "looks ");
        p = put_s(p, STYLE_LABEL[style_set]);
        if (style_set) put_s(put_u(put_s(p, " "), style_pct), "%");
        text(400, 58, line, K_TEXT, 1);
        if (n_films < 0) text(400, 82, "no film list on the card", K_DIM, 1);
        for (int i = 0; i < N_STYLES; i++) {
            int y = 102 + i * 18;
            int off = film_lut_only[i] && !lut_on;
            int set = films[i][0] && !off;
            text(24, y, STYLES[i], set ? K_TEXT : K_DIM, 1);
            text(184, y, set ? films[i] : (off ? "stock (3D LUTs off)" : (n_films < 0 ? "?" : "stock")),
                 set ? K_TEXT : K_DIM, 1);
            if (set && film_lut_only[i]) text(624, y, "LUT only", K_DIM, 1);
        }
        text(24, 336, "keys held:", K_DIM, 1);
        int x = 120;
        for (uint32_t i = 0; i < N_KEYS; i++) {
            if (!api->key_is_down(KEYS[i].id)) continue;
            if (x > (int)W - 80) break;
            x = text(x, 336, KEYS[i].name, K_SEL, 1) + 12;
        }
        keys = "INFO next tab  MENU close (MENU, ERASE and INFO are not shown here)";
    }
    if (status[0]) text(24, H - 56, status, K_TEXT, 1);
    text(24, H - 32, keys, K_DIM, 1);
    show();
}

static void draw(int tab, int sel) {
    if (bsod) draw_bsod();
    else if (neon) draw_neon(tab, sel);
    else draw_classic(tab, sel);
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

static void menu_session(int tab) {
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    /* Read MODS.INI before pausing stock tasks to avoid contending on FileSystemService locks */
    load_mods();
    mark_saved();
    load_style();
    load_films();
    mods_master = !file_exists(MODS_OFF_PATH);
    lut_on = (uint8_t)!file_exists(LUT_OFF_PATH);
    neon = (uint8_t)file_exists("C:\\KPHB\\NEON.ON");
    bsod = tab == 3;   /* opened by a caught fault: crash_new() just copied the record from the agent */
    if (!bsod) load_crash();
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int sel = 0;
    uint32_t info = 0;
    retakes = 0;
    shown = 0;
    uint8_t prev[6] = {1, 1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[6] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO};
    draw(tab, sel);
    wait_release();
    for (;;) {
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;
        int dirty = 0;
        if (tab == 2 && info_state() != info) {
            info = info_state();
            dirty = 1;
        }
        for (int k = 0; k < 6; k++) {
            uint8_t down = (uint8_t)api->key_is_down(nav[k]);
            if (down && !prev[k] && bsod) {   /* a key on the blue screen: the menu, on the Crash tab */
                bsod = 0;
                dirty = 1;
                down = 1;
                prev[k] = 1;
                continue;
            }
            if (down && !prev[k]) {
                dirty = 1;
                int rows = tab == 0 ? n_apps : (tab == 1 ? N_MODS + 5 : 0);
                int mi = sel - 4;   /* Mods tab: the mod on this row, when 0 <= mi < N_MODS */
                if (k == 0 && sel > 0) sel--;
                if (k == 1 && sel + 1 < rows) sel++;
                if (k == 5) {
                    tab = (tab + 1) % 4;
                    sel = 0;
                    status[0] = 0;
                }
                if (tab == 1 && (k == 2 || k == 3) && mi >= 0 && mi < N_MODS) {
                    const mod_def_t *m = &MODS[mi];
                    int v = mod_val[mi] + (k == 3 ? m->step : -m->step);
                    mod_val[mi] = (int16_t)(v < m->min ? m->min : (v > m->max ? m->max : v));
                }
                if (tab == 1 && k == 4 && mi >= 0 && mi < N_MODS) mod_on[mi] ^= 1u;
                if (tab == 1 && (k == 2 || k == 3 || k == 4) && mi >= 0 && mi < N_MODS) status[0] = 0;
                if (tab == 1 && (k == 4 || k == 2 || k == 3) && sel < 2) {
                    int set = style_set, pct = style_pct, step = k == 2 ? -1 : 1;
                    if (sel == 0) {   /* the next set that is on the card; OK steps forward too */
                        do set = (set + step + STYLE_N) % STYLE_N; while (!style_have[set]);
                    } else if (k == 4) {
                        pct = pct >= 100 ? 0 : pct + 10;   /* OK: up in tens, round to 0 */
                    } else {
                        pct += 10 * step;
                    }
                    pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
                    put_s(status, set_style(set, pct) ? "looks changed: re-select the Custom Image"
                                                      : "could not write KPHB\\STYLE.CFG / AGENT.IN");
                }
                if (tab == 1 && (k == 4 || k == 2 || k == 3) && sel == 2) {
                    int want = k == 4 ? !lut_on : k == 3;
                    if (want != lut_on || k == 4)
                        put_s(status, set_lut(want) ? (want ? "3D LUTs on (now and after restart)"
                                                            : "3D LUTs off (now and after restart)")
                                                    : "could not write KPHB\\LUT.OFF / AGENT.IN");
                }
                if (tab == 1 && (k == 4 || k == 2 || k == 3) && sel == 3) {
                    int want = k == 4 ? !mods_master : k == 3;
                    if (want != mods_master || k == 4)
                        put_s(status, !set_mods(want) ? "could not write KPHB\\MODS.OFF"
                                      : !want ? "mods off after restart"
                                      : has_patcher() ? "mods on after restart"
                                                      : "on, but no KPHB\\PATCHER.KPH on the card");
                }
                if (tab == 3 && k == 4 && crash[0]) {
                    int ok = api->file_delete("C:\\KPHB\\CRASH.TXT");
                    crash[0] = 0;
                    put_s(status, ok ? "CRASH.TXT deleted" : "no CRASH.TXT on the card");
                }
                if (tab == 1 && k == 4 && sel == N_MODS + 4) {
                    int ok = save_mods();
                    if (ok) mark_saved();
                    put_s(status, !ok ? "could not write MODS.INI"
                                      : !mods_master ? "saved, but mods at boot is off (row 4)"
                                      : (has_patcher() ? "saved: restart the camera to apply"
                                                       : "saved, but no KPHB\\PATCHER.KPHB on the card"));
                }
                if (k == 4 && tab == 0 && sel < n_apps && apps[sel].bg) {
                    int rc = KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(apps[sel].bin) : -1;
                    api->printf("[MENU] background %s rc=%d\n", apps[sel].bin, rc);
                    if (rc == 1) running = sel;
                    else if (rc == 0) running = -1;
                    char *p = put_s(status, rc == 1 ? "started (shows in live view): " :
                                            rc == 0 ? "stopping: " : rc == -1 ? "another overlay runs: " : "failed: ");
                    copy_str(p, apps[sel].name, sizeof(apps[sel].name), sizeof(status) - (uint32_t)(p - status));
                } else if (k == 4 && tab == 0 && sel < n_apps) {
                    api->printf("[MENU] run %s\n", apps[sel].bin);
                    int rc = api->exec_kphb(apps[sel].bin);
                    api->printf("[MENU] back from %s rc=%d\n", apps[sel].name, rc);
                    char *p = put_s(status, rc == 0 ? "back from " : (rc == -3 ? "power cycle first: " : "failed: "));
                    copy_str(p, apps[sel].name, sizeof(apps[sel].name), sizeof(status) - (uint32_t)(p - status));
                    wait_release();
                    shown = 0;   /* the app had OSD1: put ours back */
                    down = 0;
                }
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
            menu_session(0);
        }
        if (crash_new()) {
            api->printf("[MENU] showing a caught crash\n");
            menu_session(3);
        }
    }
}
