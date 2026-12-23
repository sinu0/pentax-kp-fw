/*
 * KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + INFO held for 300 ms (not while the shutter is pressed) opens the menu: the stock
 * camera tasks are paused (api->camera_pause), the menu draws on its own OSD1 buffer, and closes with MENU or ERASE
 * (or the power switch) back to the camera. AF mode button + INFO does the same: unlike GREEN, which sets the exposure
 * in M, that button alone does nothing in the camera.
 *   Apps tab: the entries of C:\KPHB\APPS.INI ([Name] / bin= / desc= / bg=1); OK runs one (api->exec_kphb) and
 *   comes back; a bg=1 app (an overlay) starts in the background instead (api->spawn_kphb), OK again stops it, and
 *   either way the menu closes. AF mode button (or GREEN): the app's settings (kphb_prefs.h), written to its INI file.
 *   In live view the AF mode button alone opens the settings of the app that runs there.
 *   Mods tab: the runtime mods as PATCHER.KPHB holds them (kphb_mods.h): OK turns one on/off and LEFT/RIGHT change
 *   its value, both at once in RAM; "Save" keeps the choice for the next start (C:\KPHB\MODS.INI); "All off".
 *   Info tab: board version, uptime, mods on, running apps and the keys held now (a live key tester).
 *   Crash tab: the last record of the agent's exception catcher (C:\KPHB\CRASH.TXT); OK deletes it. When the agent
 *   catches a fault (it parks the faulting task, the camera runs on) the menu opens on this tab by itself.
 *   Scripts tab: C:\script\*.TTL; OK checks the whole file, closes the menu and runs it beside the camera (script_task).
 * INFO goes to the next tab.
 * Needs KPHB API v2 (loader_ram.bin).
 */
#include <stdint.h>
#include "kphb_mods.h"
#include "kphb_shell.h"
#include "kphb_prefs.h"
#include "font8x16.h"

#define W        KPHB_LCD_W
#define H        KPHB_LCD_H
#define MAX_APPS 32
#define VIS_ROWS 7
#define N_TABS   5
#define HOLD_MS  300u

/* 0xAABBGGRR */
#define C_BG     0xFF2A1E16u
#define C_BAR    0xFF6B3F1Cu
#define C_SEL    0xFF2C9BE8u
#define C_TEXT   0xFFF0F0F0u
#define C_DIM    0xFFA09080u
#define C_DARK   0xFF101010u

static const kphb_api_t *api;
static uint32_t *fb;        /* the buffer being drawn: never the one on screen */
static uint32_t *bufs[2], *shown;
static uint32_t retakes;   /* times OSD1 was found on another buffer (a stock flip): logged at close */

typedef struct {
    char name[24];
    char bin[64];
    char desc[168];   /* three lines on the screen */
    char group[12];   /* group=Video: LEFT/RIGHT go from group to group */
    int bg;   /* bg=1: runs in the background beside the camera (overlays) */
    int autorun;   /* auto=1: such a background app starts by itself after power-on */
    int uses;      /* uses=screen,raw: what a background app needs for itself; two that share one do not run together */
} app_t;

static app_t apps[MAX_APPS];
static int n_apps, last_app;   /* last_app: where the list was left */
static char status[80];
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

static const kphb_modrec_t *rec;   /* the patcher's mods; 0: no PATCHER.KPH of this card set */
static int n_mods;                 /* rows: without the last one (patch32= lines), which "All off" covers */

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

static char *put_x(char *p, uint32_t v) {
    for (int i = 28; i >= 0; i -= 4) *p++ = "0123456789abcdef"[(v >> i) & 15u];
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

static int parse_int(const char *s, uint32_t n) {
    int v = 0;
    for (uint32_t i = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    return v;
}

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h && j < (int)H; j++)
        for (int i = x; i < x + w && i < (int)W; i++) fb[j * (int)W + i] = c;
}

/* text at scale s (2: 16x32 cells, 45 per line); returns the x after it */
static int text(int x, int y, const char *s, uint32_t c, int sc) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc, y + r * sc, sc, sc, c);
    }
    return x;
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

static int is_running(const app_t *a) { return a->bg && KPHB_HAS(api, bg_running) && api->bg_running(a->bin); }

/* Start a background app, or stop it when it runs; *other: the running app that has the screen or the keys it needs */
static int spawn(const app_t *a, const app_t **other) {
    *other = 0;
    for (int i = 0; i < n_apps && !is_running(a); i++)
        if ((apps[i].uses & a->uses) && is_running(&apps[i])) { *other = &apps[i]; return -1; }
    return KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(a->bin) : -1;
}

static void load_apps(void) {
    static char buf[8192];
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
                cur->bin[0] = cur->desc[0] = cur->group[0] = 0;
                cur->bg = cur->autorun = 0;
                cur->uses = 3;   /* no uses= line: beside nothing that uses either */
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len >= 4 && line[0] == 'b' && line[1] == 'g' && line[2] == '=') {
            cur->bg = line[3] == '1';
        } else if (cur && len >= 6 && starts_with_ci(line, "auto=")) {
            cur->autorun = line[5] == '1';
        } else if (cur && len >= 6 && starts_with_ci(line, "group=")) {
            copy_str(cur->group, line + 6, len - 6, sizeof(cur->group));
        } else if (cur && len >= 5 && starts_with_ci(line, "uses=")) {
            cur->uses = 0;
            for (uint32_t i = 5; i < len; i++)
                cur->uses |= starts_with_ci(line + i, "screen") ? 1 : starts_with_ci(line + i, "raw") ? 2 : 0;
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
    api->printf("[MENU] %d apps in APPS.INI\n", n_apps);
}

/* The app begins a group: another name than the one before it */
static int group_start(int i) {
    if (!i) return 1;
    const char *a = apps[i].group, *b = apps[i - 1].group;
    while (*a && *a == *b) { a++; b++; }
    return *a != *b;
}

/* The first app of the next (dir > 0) or previous group, round the ends */
static int group_step(int sel, int dir) {
    if (!n_apps) return 0;
    if (dir > 0) {
        do sel++; while (sel < n_apps && !group_start(sel));
        return sel < n_apps ? sel : 0;
    }
    while (!group_start(sel)) sel--;
    sel = (sel ? sel : n_apps) - 1;
    while (!group_start(sel)) sel--;
    return sel;
}

/* A description or a message in three lines of 43 characters, cut at a space */
static void draw_desc(const char *s, uint32_t c) {
    for (int y = 322; *s && y < 400; y += 32) {
        char l[44];
        uint32_t n = 0, cut = 0;
        for (; s[n] && n < 43u; n++) if (s[n] == ' ') cut = n;
        if (!s[n] || s[n] == ' ' || !cut) cut = n;
        copy_str(l, s, cut, sizeof(l));
        text(16, y, l, c, 2);
        s += cut + (s[cut] == ' ');
    }
}

static void draw_keys(const char *s) { text(16, H - 40, s, C_SEL, 2); }

/* --- Settings of an app --- */

static const pref_file_t *prefs_of(const app_t *a) {
    for (uint32_t i = 0; i < PREF_N_FILES; i++)
        if (contains_ci(a->bin, PREF_FILES[i].app)) return &PREF_FILES[i];
    return 0;
}

static void draw_prefs(const app_t *a, const pref_file_t *f, char *ini, const int *at, uint32_t sel) {
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, a->name, C_TEXT, 2);
    for (uint32_t i = 0; i < PREFS_ROWS && f->rows[i].key; i++) {
        const pref_t *r = &f->rows[i];
        const int y = 72 + (int)i * 52;
        const uint32_t c = i == sel ? C_DARK : C_TEXT;
        char val[24];
        uint32_t n = 0;
        const char *v = at[i] < 0 ? pref_value(ini, r->key, &n) : pref_item(r->names ? r->names : r->values, at[i], &n);
        copy_str(val, v ? v : "", n, sizeof(val));
        if (i == sel) fill(8, y, W - 16, 44, C_SEL);
        text(24, y + 6, r->label, c, 2);
        text(376, y + 6, val, c, 2);
        if (i == sel) text(352, y + 6, "<", c, 2), text(W - 32, y + 6, ">", c, 2);
    }
    text(16, H - 88, status, C_TEXT, 2);
    draw_keys("LEFT/RIGHT change   OK save   MENU cancel");
    show();
}

/* Until OK, which writes what has changed, or MENU, ERASE or the power switch */
static void settings(const app_t *a) {
    static const uint8_t keys[5] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK};
    static char ini[PREFS_MAX];
    const pref_file_t *f = prefs_of(a);
    const int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    int at[PREFS_ROWS], was[PREFS_ROWS], dirty = 1;
    uint8_t prev[5] = {1, 1, 1, 1, 1};
    uint32_t h = 0, size = 0, rows = 0, sel = 0, n = 0;
    status[0] = 0;
    if (api->file_open(f->path, KPHB_O_RDONLY, &h)) {
        const int ok = api->file_size(h, &size) && size < sizeof(ini) && (!size || api->file_read(h, ini, size));
        api->file_close(h);
        if (!ok) {   /* not ours to rewrite */
            put_s(put_s(status, "cannot read "), f->path);
            return;
        }
    }
    ini[size] = 0;
    for (; rows < PREFS_ROWS && f->rows[rows].key; rows++) {
        const pref_t *r = &f->rows[rows];
        const char *v = pref_value(ini, r->key, &n);
        if (!v) for (v = r->def, n = 0; v[n];) n++;
        was[rows] = at[rows] = pref_index(r->values, v, n);   /* -1: a value of the user's own, shown as it is */
    }
    api->printf("[MENU] settings %s\n", f->path);
    for (;;) {
        if (dirty) draw_prefs(a, f, ini, at, sel);
        else keep_osd();
        dirty = 0;
        api->sleep_ms(10);
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE) || (main_on && !api->key_is_down(KPHB_KEY_MAIN))) return;
        for (int k = 0; k < 5; k++) {
            const uint8_t down = api->key_is_down(keys[k]) != 0u, hit = down && !prev[k];
            prev[k] = down;
            if (!hit) continue;
            const pref_t *r = &f->rows[sel];
            dirty = 1;
            if (k == 0 && sel) sel--;
            if (k == 1 && sel + 1u < rows) sel++;
            if (k == 2 || k == 3) {
                for (n = 0; r->def[n];) n++;
                if (at[sel] < 0) at[sel] = pref_index(r->values, r->def, n);
                else if (k == 2 && at[sel]) at[sel]--;
                else if (k == 3 && pref_item(r->values, at[sel] + 1, &n)) at[sel]++;
            }
            if (k != 4) continue;
            int ok = 1, changed = 0;
            for (uint32_t i = 0; i < rows; i++) {
                if (at[i] == was[i]) continue;
                const char *v = pref_item(f->rows[i].values, at[i], &n);
                ok &= pref_put(ini, f->rows[i].key, v, n);
                changed = 1;
            }
            if (changed) {
                for (n = 0; ini[n];) n++;
                ok = ok && api->file_open(f->path, KPHB_O_CREATE, &h);
                if (ok) {
                    ok = api->file_write(h, ini, n);
                    api->file_close(h);
                }
                api->printf("[MENU] %s saved (%d)\n", f->path, ok != 0);
            }
            put_s(status, !changed ? "nothing changed" : ok ? "saved" : "could not save: card full or locked?");
            return;
        }
    }
}

/* --- Mods tab --- */

/* What each mod does, in the order of patcher.c g_mods[] (found by key) */
static const struct { const char *key, *text; } MOD_HELP[] = {
    {"bitrate_factor_pct",
     "Movie bitrate in % of normal: more detail in movement, longer files. From the next clip"},
    {"no_25min_limit",
     "Movies may run on after 25 minutes. The 4 GB limit and the heat check stay"},
    {"zebra_high",
     "Highlight Alert blinks from this brightness (255 = white). Turn it on in the camera's menu"},
    {"zebra_low",
     "Highlight Alert also blinks below this brightness: shadows without detail"},
    {"movie_af_speed",
     "Movie autofocus: the fastest search, 800 is normal. The D FA 28-105 keeps its own"},
    {"movie_af_wobble_pct",
     "Movie AF.C: less focus breathing, but a less certain direction in low contrast"},
    {"lv_af_speed",
     "Live-view autofocus of screw-drive lenses: higher = faster and louder. 7000 is normal"},
    {"focus_limit_pulses",
     "Live-view autofocus searches only this far from where it is. For macro and through fences"},
    {"eye_af_side",
     "Live-view face AF takes this eye; off = the nearer one. Left and right are not checked on a KP"},
    {"afc_sensitivity",
     "AF.C in the viewfinder: 1 stays with the subject when something passes in front, 5 jumps to it"},
    {"astrotracer_speed_pct",
     "AstroTracer follows at this part of the speed: sky and ground share the blur"},
    {"custom_image_radiant",
     "The Custom Image Radiant gets the colours of a newer Pentax look. JPEG and preview only"},
    {"custom_image_mono",
     "The Custom Image Muted becomes black and white, with a colour filter if you like"},
    {"crop_43_mode",
     "Makes the 4:3 picture size a crop. The KP's menu has no 4:3, so it may do nothing"},
    {"usb_normal",
     "USB as on a camera without debug mode. Needs a restart, and may do nothing with this launcher"},
    {"debug_banner",
     "Hides the DebugMode label on the status screen, or makes it shorter. Needs a restart"},
};

static int mod_choice(const kphb_mod_t *m) {   /* the wanted value as a number (is_text: min + index of the choice) */
    uint32_t n = 0;
    while (m->val[n]) n++;
    if (!m->is_text) return parse_int(m->val, n);
    for (int c = m->min; c <= m->max; c++)
        if (str_eq_n(m->val, m->choices[c - m->min], n)) return c;
    return m->def;
}

/* Switch mod i (n_mods: all off) through the patcher and say in `status` what it did. */
static void mod_switch(int i, const char *val) {
    int rc = rec->set(api, i < n_mods ? (uint32_t)i : rec->n_mods, val);
    if (rc == KPHB_MOD_FAILED && rec->bad_va) {
        char *p = put_s(status, "refused, nothing changed: 0x");
        p = put_x(p, rec->bad_va);
        p = put_s(p, " holds 0x");
        put_x(p, rec->bad_val);
    } else if (rc == KPHB_MOD_FAILED) put_s(status, "refused, nothing changed: no memory");
    else if (rc == KPHB_MOD_RESTART) put_s(status, i < n_mods ? "needs a restart: Save, then switch the camera off and on"
                                                              : "off, but \"restart\" ones only after Save and a restart");
    else if (rc < 0) put_s(status, "no such value");
    else put_s(status, i == n_mods ? "all off now" : rec->mods[i].live == KPHB_MOD_UNKNOWN
                       ? "changed in RAM; not known if the camera follows before a restart" : val ? "on now" : "off now");
}

static void mod_step(int i, int dir) {
    kphb_mod_t *m = &rec->mods[i];
    char v[sizeof(m->val)];
    int n = mod_choice(m) + dir * m->step;
    n = n < m->min ? m->min : (n > m->max ? m->max : n);
    if (m->is_text) put_s(v, m->choices[n - m->min]);
    else put_u(v, (uint32_t)n);
    if (m->want) mod_switch(i, v);
    else put_s(m->val, v);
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

/* --- Scripts tab: C:\script\*.TTL --- */

#define FW_ACRE_TSK        0x40326ECCu
#define FW_KEY_EMULATE     0x40A57538u   /* (id, val): 0 down, 1 up, 0xFF the hardware owns the key again */
#define FW_GET_FILESVC     0x4073F0C0u   /* *(ret + 0x10) = FileSystemService* */
#define FW_FS_FIND_FIRST   0x40703598u   /* as agent.c fsls_scan */
#define FW_FS_FIND_NEXT    0x40703640u
#define FW_FS_FIND_CLOSE   0x407036B8u
#define FW_FIND_INFO_INIT  0x404F4E00u
#define FW_FIND_INFO_DTOR  0x404F4E64u
#define SCRIPT_DIR         "C:\\script"

/* What a script may send, after the shared filter. That one is a deny list for a person at a computer; a file needs an
 * allow list: SYS_reg, SYS_dmafill, SYS_rcf, SYS_script, MED_mkdir A:... pass the deny list and can reach the NAND.
 * rlsdrv_rls is out: in QEMU JigTestRelease does not return and leaves a mirror or charge drive on (decision #43). */
static const char *const SCRIPT_CMDS[] = {"camctl_drivefocus", "camctl_rlvaf", "camctl_rlvmag", "SW_sws", "SW_swr", "SW_menu"};
static const uint8_t SCRIPT_KEYS[] = {KPHB_KEY_SWR, KPHB_KEY_SWS, KPHB_KEY_MENU};   /* what the SW_ ones hold down */

static char scripts[MAX_APPS][13];
static int n_scripts;
static char script[4096], script_name[13], script_end[80];   /* the file being run; how the last one ended */
static volatile int script_run, script_stop, menu_up;
static volatile uint32_t script_line;

static void load_scripts(void) {
    static uint8_t ctx[0x48];
    uint32_t svc = ((uint32_t (*)(void))FW_GET_FILESVC)();
    void *fs = svc ? *(void **)(svc + 0x10u) : 0;
    n_scripts = 0;
    if (!fs) return;
    for (uint32_t i = 0; i < sizeof(ctx); i++) ctx[i] = 0;
    ((void (*)(void *))FW_FIND_INFO_INIT)(ctx + 0x18);
    int ok = ((int (*)(void *, const char *, const char *, uint32_t, void *))FW_FS_FIND_FIRST)(fs, SCRIPT_DIR, "*", 0, ctx);
    for (int guard = 0; ok && guard < 512 && n_scripts < MAX_APPS; guard++) {
        const char *name = (const char *)(ctx + 0x1C);   /* 8.3 */
        uint32_t n = 0;
        while (n < 12u && name[n]) n++;
        if (n > 4u && starts_with_ci(name + n - 4, ".TTL")) copy_str(scripts[n_scripts++], name, n, sizeof(scripts[0]));
        ok = ((int (*)(void *, void *))FW_FS_FIND_NEXT)(fs, ctx);
    }
    ((void (*)(void *, void *))FW_FS_FIND_CLOSE)(fs, ctx);
    ((void (*)(void *))FW_FIND_INFO_DTOR)(ctx + 0x18);
}

static int script_cmd_ok(const char *cmd) {
    if (!shell_cmd_safe(cmd)) return 0;
    uint32_t n = 0;
    while (cmd[n] && cmd[n] != ' ') n++;
    for (uint32_t i = 0; i < sizeof(SCRIPT_CMDS) / sizeof(SCRIPT_CMDS[0]); i++)
        if (str_eq_n(cmd, SCRIPT_CMDS[i], n)) return 1;
    return 0;
}

/* The next statement: 1 sendln "..." (its text in cmd), 2 mpause (ms), 0 end of file, -1 anything else (the line in cmd). */
static int ttl_next(const char **pp, uint32_t *line, char *cmd, uint32_t max, uint32_t *ms) {
    const char *p = *pp;
    int kind = -1;
    for (; *p; p++) {
        if (*p == ';') while (p[1] && p[1] != '\n') p++;
        else if (*p == '\n') ++*line;
        else if (*p != ' ' && *p != '\t' && *p != '\r') break;
    }
    if (!*p) return 0;
    uint32_t n = 0;
    while (p[n] && p[n] != '\r' && p[n] != '\n') n++;
    copy_str(cmd, p, n, max);
    const char *end = p + n;
    int send = starts_with_ci(p, "sendln");
    if (send || starts_with_ci(p, "mpause")) {
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
        const char *arg = p;
        if (send && (*p == '"' || *p == '\'')) {
            for (p++; p < end && *p != *arg; p++) {}
            if (p < end && (uint32_t)(p - arg) <= max) {
                copy_str(cmd, arg + 1, (uint32_t)(p++ - arg) - 1u, max);
                kind = 1;
            }
        } else if (!send) {
            while (*p >= '0' && *p <= '9') p++;
            if (p > arg && p - arg <= 5) {   /* at most 99999 ms */
                *ms = (uint32_t)parse_int(arg, (uint32_t)(p - arg));
                kind = 2;
            }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (p < end && *p != ';') kind = -1;
    }
    *pp = end;
    return kind;
}

/* Runs `script` while the menu is closed: camctl_* wait without a timeout for an answer from the tasks the open menu has
 * suspended. A task of its own, so that a command that never returns does not take the menu with it. */
static void script_task(void) {
    static char cmd[128];
    for (;;) {
        while (!script_run) api->sleep_ms(50);
        const char *p = script;
        uint32_t line = 1, ms = 0, sent = 0;
        int k, rc = 0, keys = 0, main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
        while ((k = ttl_next(&p, &line, cmd, sizeof(cmd), &ms)) > 0) {
            script_line = line;
            for (uint32_t t = 0; menu_up || (k == 2 && t < ms); t += 10u) {
                if (script_stop || (main_on && !api->key_is_down(KPHB_KEY_MAIN))) break;
                api->sleep_ms(10);
            }
            if (script_stop || (main_on && !api->key_is_down(KPHB_KEY_MAIN))) break;
            if (k == 2) continue;
            rc = ((int (*)(const char *))FW_SHELL_EXEC)(cmd);
            sent++;
            keys |= cmd[0] == 'S';   /* SW_... */
            api->printf("[MENU] script line %u: %s rc=%d\n", line, cmd, rc);
        }
        for (int i = 0; keys && i < 2; i++) {   /* up, then the hardware's again: never leave the shutter held */
            for (uint32_t j = 0; j < sizeof(SCRIPT_KEYS); j++)
                ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)(SCRIPT_KEYS[j], i ? 0xFFu : 1u);
            api->sleep_ms(30);
        }
        char *q = put_s(put_s(script_end, script_name), k > 0 ? ": stopped at line " : ": done, commands ");
        put_u(q, k > 0 ? line : sent);
        api->printf("[MENU] script %s\n", script_end);
        script_run = 0;
    }
}

/* Check every line first, then start; 0 with the reason in `status` when nothing was started. */
static int script_start(const char *name) {
    static int tid;
    char path[32], cmd[128];
    uint32_t h = 0, size = 0, line = 1, ms;
    int k, ok = 0;
    if (script_run) {
        script_stop = 1;
        put_s(status, "stopping");
        return 0;
    }
    put_s(put_s(path, SCRIPT_DIR "\\"), name);
    if (api->file_open(path, KPHB_O_RDONLY, &h)) {
        ok = api->file_size(h, &size) && size < sizeof(script) && api->file_read(h, script, size);
        api->file_close(h);
    }
    if (!ok) {
        put_s(status, "cannot read it, empty, or over 4 KB");
        return 0;
    }
    script[size] = 0;
    const char *p = script;
    while ((k = ttl_next(&p, &line, cmd, sizeof(cmd), &ms)) > 0 && (k == 2 || script_cmd_ok(cmd))) {}
    if (k) {
        char *q = put_u(put_s(status, "refused, line "), line);
        q = put_s(q, ": ");
        copy_str(q, cmd, sizeof(cmd), sizeof(status) - (uint32_t)(q - status));
        api->printf("[MENU] script %s %s\n", name, status);
        return 0;
    }
    if (tid <= 0) {
        static struct { uint32_t atr, exinf, task; int pri; uint32_t stksz, stk; } c = {2u /* TA_ACT */, 0, 0, 20, 0x8000u, 0};
        c.task = (uint32_t)script_task;
        c.stk = (uint32_t)api->alloc(c.stksz);
        tid = c.stk ? ((int (*)(const void *))FW_ACRE_TSK)(&c) : 0;
        if (tid <= 0) {
            if (c.stk) api->free((void *)c.stk);
            put_s(status, "no task or memory for the script");
            return 0;
        }
    }
    put_s(script_name, name);
    script_stop = 0;
    script_line = 0;
    script_run = 1;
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

static void draw(int tab, int sel) {
    if (bsod) {
        draw_bsod();
        return;
    }
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "KPHB", C_TEXT, 2);
    static const char *const TABS[N_TABS] = {"Apps", "Mods", "Info", "Crash", "Scripts"};
    for (int i = 0; i < N_TABS; i++) {
        if (i == tab) fill(96 + i * 124, 4, 120, 40, C_SEL);
        text(100 + i * 124, 8, TABS[i], i == tab ? C_DARK : C_TEXT, 2);
    }
    if (tab == 1) {
        int total = rec ? n_mods + 2 : 0;
        if (!rec) text(24, 80, "no KPHB\\PATCHER.KPH on the card", C_DIM, 2);
        int top = sel >= VIS_ROWS ? sel - VIS_ROWS + 1 : 0;
        if (top + VIS_ROWS > total) top = total > VIS_ROWS ? total - VIS_ROWS : 0;
        for (int r = 0; r < VIS_ROWS && top + r < total; r++) {
            int i = top + r;
            int y = 60 + r * 36;
            uint32_t c = i == sel ? C_DARK : C_TEXT;
            if (i == sel) fill(8, y, W - 16, 36, C_SEL);
            if (i >= n_mods) {
                text(24, y + 2, i == n_mods ? "Save for the next start" : "All off", c, 2);
                continue;
            }
            const kphb_mod_t *m = &rec->mods[i];
            int st = kphb_mod_state(m);
            uint32_t dim = i == sel ? C_DARK : C_DIM;
            text(24, y + 2, m->want ? "[x]" : "[ ]", c, 2);
            text(88, y + 2, m->label, m->want ? c : dim, 2);
            text(400, y + 2, st == KPHB_MOD_FAILED ? "failed" : st == KPHB_MOD_RESTART ? "restart" : st == KPHB_MOD_OFF ? "off"
                             : m->live == KPHB_MOD_UNKNOWN ? "on ?" : "on", st == KPHB_MOD_OFF ? dim : c, 2);
            if (m->choices) text(544, y + 2, m->is_text ? m->val : m->choices[mod_choice(m) - m->min], c, 2);
            else if (m->min != m->max) text(544, y + 2, m->val, c, 2);
        }
        if (top > 0) text(W - 28, 60, "^", C_DIM, 2);
        if (top + VIS_ROWS < total) text(W - 28, 60 + (VIS_ROWS - 1) * 36, "v", C_DIM, 2);
        for (uint32_t i = 0; sel < n_mods && i < sizeof(MOD_HELP) / sizeof(MOD_HELP[0]); i++) {
            uint32_t n = 0;
            while (MOD_HELP[i].key[n]) n++;
            if (!status[0] && str_eq_n(MOD_HELP[i].key, rec->mods[sel].key, n)) draw_desc(MOD_HELP[i].text, C_DIM);
        }
        if (sel == n_mods && !status[0]) draw_desc("Without this the mods are gone when the camera is switched off", C_DIM);
        draw_desc(status, C_TEXT);
        draw_keys(sel < n_mods ? "OK on/off   LEFT/RIGHT value   INFO tab" : "OK do it   INFO tab   MENU close");
    } else if (tab == 0 || tab == 4) {
        int n = tab ? n_scripts : n_apps;
        if (!n) text(24, 80, tab ? "no C:\\script\\*.TTL" : "no C:\\KPHB\\APPS.INI", C_DIM, 2);
        int top = sel >= VIS_ROWS ? sel - VIS_ROWS + 1 : 0;
        if (top + VIS_ROWS > n) top = n > VIS_ROWS ? n - VIS_ROWS : 0;
        for (int r = 0; r < VIS_ROWS && top + r < n; r++) {
            int i = top + r;
            int y = 64 + r * 36;
            if (i == sel) fill(8, y, W - 16, 36, C_SEL);
            text(24, y + 2, tab ? scripts[i] : apps[i].name, i == sel ? C_DARK : C_TEXT, 2);
            if (!tab && group_start(i) && apps[i].group[0]) {
                int len = 0;
                while (apps[i].group[len]) len++;
                if (i && r) fill(16, y, W - 32, 1, C_BAR);
                text(W - 116 - len * 16, y + 2, apps[i].group, i == sel ? C_DARK : C_DIM, 2);
            }
            if (!tab && is_running(&apps[i])) text(W - 100, y + 2, "ON", i == sel ? C_DARK : C_SEL, 2);
        }
        if (top > 0) text(W - 28, 64, "^", C_DIM, 2);
        if (top + VIS_ROWS < n) text(W - 28, 64 + (VIS_ROWS - 1) * 36, "v", C_DIM, 2);
        char line[80];
        if (tab && script_run) put_u(put_s(put_s(line, script_name), " is running, OK stops it: line "), script_line);
        if (status[0]) draw_desc(status, C_TEXT);
        else if (tab) draw_desc(script_run ? line : script_end, C_TEXT);
        else if (sel < n) draw_desc(apps[sel].desc, C_DIM);
        if (tab) draw_keys("OK run it   INFO tab   MENU close");
        else if (sel < n) draw_keys(prefs_of(&apps[sel]) ? is_running(&apps[sel]) ? "OK stop   AF MODE settings   INFO tab" : "OK start   AF MODE settings   INFO tab"
                                    : is_running(&apps[sel]) ? "OK stop   INFO tab   MENU close" : "OK start   INFO tab   MENU close");
    } else if (tab == 3) {
        if (!crash[0]) text(24, 80, "no crash caught", C_DIM, 2);
        int y = 60;
        char row[92];
        for (const char *l = crash; (l = crash_line(l, row, sizeof(row))) && y < (int)H - 90; y += 20)
            text(8, y, row, y == 60 ? C_SEL : C_TEXT, 1);
        text(16, H - 76, status, C_TEXT, 2);
        draw_keys(crash[0] ? "OK delete it   INFO tab   MENU close" : "INFO tab   MENU close");
    } else {
        char line[64], *p;
        p = put_s(line, "board ver 0x");
        uint32_t bv = *(const volatile uint8_t *)api->board_ver_addr;
        *p++ = "0123456789ABCDEF"[bv >> 4];
        *p++ = "0123456789ABCDEF"[bv & 15u];
        *p = 0;
        text(24, 64, line, C_TEXT, 2);
        p = put_s(line, "uptime ");
        p = put_u(p, api->ticks_ms() / 1000u);
        p = put_s(p, " s");
        if (rec) {
            uint32_t on = 0;
            for (int i = 0; i < n_mods; i++) on += rec->mods[i].want != 0;
            p = put_s(p, ", mods on: ");
            p = put_u(p, on);
            if (rec->safe) put_s(p, ", SAFE MODE");
        }
        text(24, 104, line, C_TEXT, 2);
        text(24, 152, "running apps:", C_DIM, 2);
        int x = 24, y = 192;
        for (int i = 0; i < n_apps; i++)
            if (is_running(&apps[i])) { text(24, y, apps[i].name, C_SEL, 2); y += 36; }
        if (y == 192) y += 36;
        text(24, y, "keys held:", C_DIM, 2);
        y += 40;
        for (uint32_t i = 0; i < N_KEYS; i++) {
            if (!api->key_is_down(KEYS[i].id)) continue;
            if (x > (int)W - 150) { x = 24; y += 36; }
            x = text(x, y, KEYS[i].name, C_SEL, 2) + 16;
        }
        draw_keys("INFO tab   MENU close");
    }
    show();
}

static int any_menu_key(void) {
    static const uint8_t ids[] = {KPHB_KEY_OK, KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_MENU,
                                  KPHB_KEY_ERASE, KPHB_KEY_GREEN, KPHB_KEY_AFMODE, KPHB_KEY_INFO, KPHB_KEY_SWS, KPHB_KEY_SWR};
    for (uint32_t i = 0; i < sizeof(ids); i++)
        if (api->key_is_down(ids[i])) return 1;
    return 0;
}

static void wait_release(void) {
    for (int i = 0; i < 200 && any_menu_key(); i++) api->sleep_ms(25);
}

#define FW_GUI_FACTORY      0x4101FDE0u   /* *(+4) = GuiApp*, *(GuiApp+0xac) = GuiModeManager* */
#define FW_GUI_ACTIVE_MODE  0x406ED14Cu   /* uint GuiModeManager::GetActiveModeId(mgr) */

/* GuiModeManager* with the active mode in *mode, or 0 while there is no GUI mode yet */
static uint32_t gui_mode(uint32_t *mode) {
    uint32_t gui = *(const volatile uint32_t *)(FW_GUI_FACTORY + 4u);
    if (gui < 0x40000000u || gui >= 0x80000000u) return 0;   /* no GuiApp in DRAM yet */
    uint32_t mgr = *(const volatile uint32_t *)(gui + 0xACu);
    if (mgr < 0x40000000u || mgr >= 0x80000000u) return 0;
    *mode = ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr);
    return *mode && *mode != 0xFFFFFFFFu ? mgr : 0;
}

#define MODE_PANEL          28u
#define MODE_LV             3u
#define KEY_EMULATE(id, val) ((int (*)(uint32_t, uint32_t))0x40A57538u)(id, val)   /* 0 down, 1 up, 0xFF hardware */

static uint32_t mode_before;    /* the GUI mode when INFO was last up */

/* INFO of the hotkey also opens the camera's control panel, before the pause or right after it: MENU closes it */
static void close_panel(void) {
    uint32_t mode = 0;
    if (!mode_before || mode_before == MODE_PANEL) return;
    for (uint32_t t = 0; t < 400u && !(gui_mode(&mode) && mode == MODE_PANEL); t += 20u) api->sleep_ms(20);
    if (mode != MODE_PANEL) return;
    /* The GUI was paused until now and often closes the panel by itself (QEMU, M dial: 12 runs in 20): a MENU sent at once then
       opened the camera's menu. */
    api->sleep_ms(250);
    if (!gui_mode(&mode) || mode != MODE_PANEL || !api->key_is_down(KPHB_KEY_MAIN)) return;
    KEY_EMULATE(KPHB_KEY_MENU, 0u);
    api->sleep_ms(100);
    KEY_EMULATE(KPHB_KEY_MENU, 1u);
    api->sleep_ms(50);
    KEY_EMULATE(KPHB_KEY_MENU, 0xFFu);
}

/* only: just the settings of this app, then back to the camera */
static void menu_session(int tab, const app_t *only) {
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    /* May load the patcher: before pausing stock tasks, to avoid contending on FileSystemService locks */
    rec = kphb_modrec(api, 1);
    n_mods = rec ? (int)rec->n_mods - 1 : 0;
    load_scripts();
    bsod = tab == 3;   /* opened by a caught fault: crash_new() just copied the record from the agent */
    if (!bsod) load_crash();
    menu_up = 1;
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int sel = tab ? 0 : last_app, leave = 0;
    uint32_t info = 0;
    retakes = 0;
    shown = 0;
    uint8_t prev[6] = {1, 1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[6] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO};
    int done = only != 0;
    if (only) {
        settings(only);
    } else {
        draw(tab, sel);
        wait_release();
    }
    while (!leave && !done) {
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;
        int dirty = 0;
        if (tab == 0 && sel < n_apps && (api->key_is_down(KPHB_KEY_GREEN) || api->key_is_down(KPHB_KEY_AFMODE)) && !api->key_is_down(KPHB_KEY_INFO)) {
            if (prefs_of(&apps[sel])) settings(&apps[sel]);
            else put_s(status, "This app has no settings here");
            wait_release();
            for (int k = 0; k < 6; k++) prev[k] = 1;
            dirty = 1;
        }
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
                int rows = tab == 0 ? n_apps : (tab == 1 ? (rec ? n_mods + 2 : 0) : (tab == 4 ? n_scripts : 0));
                if (tab < 2) status[0] = 0;
                if (k == 0 && sel > 0) sel--;
                if (k == 1 && sel + 1 < rows) sel++;
                if (k == 5) {
                    tab = (tab + 1) % N_TABS;
                    sel = tab ? 0 : last_app;
                    status[0] = 0;
                }
                if (tab == 0 && (k == 2 || k == 3)) sel = group_step(sel, k == 3 ? 1 : -1);
                if (tab == 0) last_app = sel;
                if (tab == 1 && rec && (k == 2 || k == 3) && sel < n_mods) mod_step(sel, k == 3 ? 1 : -1);
                if (tab == 1 && rec && k == 4 && sel < n_mods) mod_switch(sel, rec->mods[sel].want ? 0 : rec->mods[sel].val);
                if (tab == 1 && rec && k == 4 && sel == n_mods + 1) mod_switch(n_mods, 0);
                if (tab == 1 && rec && k == 4 && sel == n_mods) {
                    int ok = rec->save(api);
                    api->printf("[MENU] MODS.INI saved (%d)\n", ok);
                    put_s(status, ok ? "saved for the next start" : "could not write MODS.INI");
                }
                if (tab == 4 && k == 4 && sel < n_scripts) leave = script_start(scripts[sel]);
                if (tab == 3 && k == 4 && crash[0]) {
                    int ok = api->file_delete("C:\\KPHB\\CRASH.TXT");
                    crash[0] = 0;
                    put_s(status, ok ? "CRASH.TXT deleted" : "no CRASH.TXT on the card");
                }
                if (k == 4 && tab == 0 && sel < n_apps && apps[sel].bg) {
                    const app_t *other;
                    int rc = spawn(&apps[sel], &other);
                    api->printf("[MENU] background %s rc=%d\n", apps[sel].bin, rc);
                    char *p = put_s(status, rc == 1 ? "Started: " : rc == 0 ? "Stopped: " :
                                            other ? "Stop this one first: " : rc == -1 ? "Too many run, stop one: " : "failed: ");
                    copy_str(p, other ? other->name : apps[sel].name, sizeof(apps[sel].name), sizeof(status) - (uint32_t)(p - status));
                    done = rc >= 0;   /* back to the camera; else the reason stays to be read */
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
        api->sleep_ms(done ? 600 : 10);   /* long enough to read it */
    }
    api->osd_set_fb(ofb, ow, oh, op);
    shown = 0;
    wait_release();
    api->camera_pause(0);
    menu_up = 0;
    api->printf("[MENU] close (OSD1 taken back %u times)\n", retakes);
    if (!leave) close_panel();   /* a script presses MENU itself (docs/launcher-menu-plan.md) */
}

/* The app that runs, shows its box in live view and has settings */
static const app_t *lv_app(void) {
    for (int i = 0; i < n_apps; i++)
        if ((apps[i].uses & 1) && prefs_of(&apps[i]) && is_running(&apps[i])) return &apps[i];
    return 0;
}

/* The `auto=1` apps, 1.5 s after the first GUI mode: early enough that a start it hangs keeps the BOOTING mark, so the
 * next one is in safe mode and leaves them out. GREEN held then, or a crash record of this start, leaves it out too. */
static void autostart_tick(void) {
    static uint32_t t0, done;
    uint32_t mode;
    if (done || !gui_mode(&mode)) return;
    uint32_t now = api->ticks_ms() | 1u;   /* odd, as in boot_mark_tick */
    if (!t0) t0 = now;
    if (now - t0 < 1500u) return;
    done = 1;
    const volatile uint32_t *sh = KPHB_HAS(api, shared) ? api->shared : 0;
    const kphb_modrec_t *rec = kphb_modrec(api, 0);
    int leave_out = (rec && rec->safe) || (sh && sh[KPHB_SH_CRASH_SEQ]) || api->key_is_down(KPHB_KEY_GREEN);
    for (int i = 0; i < n_apps; i++) {
        const app_t *other;
        if (!apps[i].bg || !apps[i].autorun) continue;
        if (leave_out) api->printf("[MENU] autostart left out: %s\n", apps[i].bin);
        else if (!is_running(&apps[i])) api->printf("[MENU] autostart %s rc=%d\n", apps[i].bin, spawn(&apps[i], &other));
    }
}

/* Safe mode (patcher.c): the same stable point as AGENT.KPHB's boot_mark_tick, for a card without the agent */
static void boot_mark_tick(void) {
    static uint32_t t0, done;
    uint32_t mode;
    if (done || !gui_mode(&mode)) return;
    uint32_t now = api->ticks_ms() | 1u;   /* odd, so t0 is never 0 and never ahead of now */
    if (!t0) t0 = now;
    if (now - t0 < 6000u) return;   /* 1 s after the agent's 5 s: not two deletes of one file at once */
    done = 1;
    if (KPHB_HAS(api, shared) && api->shared && api->shared[KPHB_SH_CRASH_SEQ]) return;
    if (api->file_delete("C:\\KPHB\\BOOTING")) api->printf("[MENU] stable start: C:\\KPHB\\BOOTING deleted\n");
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
    api->printf("[MENU] resident: hold GREEN+INFO to open\n");
    uint32_t held = 0;
    int tap = 0;   /* the AF mode button is held: 1 = alone so far */
    for (;;) {
        api->sleep_ms(50);
        const int info = api->key_is_down(KPHB_KEY_INFO) != 0u, af = api->key_is_down(KPHB_KEY_AFMODE) != 0u;
        const int first = af || api->key_is_down(KPHB_KEY_GREEN), shutter = api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR);
        uint32_t mode;
        if (!gui_mode(&mode)) mode = 0;
        if (!info) mode_before = mode;
        held = first && info && !shutter ? held + 50u : 0u;
        if (held >= HOLD_MS) {
            held = 0;
            tap = 0;
            menu_session(0, 0);
            continue;
        }
        if (af) {
            tap = tap >= 0 && !info && !shutter ? 1 : -1;
        } else {
            const app_t *set = tap > 0 && mode == MODE_LV ? lv_app() : 0;
            tap = 0;
            if (set) menu_session(0, set);
        }
        if (crash_new()) {
            api->printf("[MENU] showing a caught crash\n");
            menu_session(3, 0);
        }
        autostart_tick();
        boot_mark_tick();
    }
}
