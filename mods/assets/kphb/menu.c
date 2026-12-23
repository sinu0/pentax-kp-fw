/*
 * KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + INFO held for 300 ms (not while the shutter is pressed) opens the menu: the stock
 * camera tasks are paused (api->camera_pause), the menu draws on its own OSD1 buffer, and closes with MENU or ERASE
 * (or the power switch) back to the camera.
 *   Apps tab: the entries of C:\KPHB\APPS.INI ([Name] / bin= / desc= / bg=1); OK runs one (api->exec_kphb) and
 *   comes back; a bg=1 app (an overlay) starts in the background instead (api->spawn_kphb) and OK again stops it.
 *   Mods tab: the runtime mods of C:\KPHB\MODS.INI (patcher.kphb applies them at the next boot): OK turns one
 *   on/off, LEFT/RIGHT change its value, "Save" writes the file; lines it does not know (patch32=...) are kept.
 *   Info tab: board version, uptime and the keys held now (a live key tester).
 *   Crash tab: the last record of the agent's exception catcher (C:\KPHB\CRASH.TXT); OK deletes it. When the agent
 *   catches a fault (it parks the faulting task, the camera runs on) the menu opens on this tab by itself.
 *   Scripts tab: C:\script\*.TTL; OK checks the whole file, closes the menu and runs it beside the camera (script_task).
 * INFO goes to the next tab.
 * Needs KPHB API v2 (loader_ram.bin).
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_shell.h"
#include "font8x16.h"

#define W        KPHB_LCD_W
#define H        KPHB_LCD_H
#define MAX_APPS 32
#define VIS_ROWS 9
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
    char desc[64];
    int bg;   /* bg=1: runs in the background beside the camera (overlays) */
    int autorun;   /* auto=1: the first such background app starts by itself after power-on */
} app_t;

static app_t apps[MAX_APPS];
static int n_apps;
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
                cur->bg = cur->autorun = 0;
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len >= 4 && line[0] == 'b' && line[1] == 'g' && line[2] == '=') {
            cur->bg = line[3] == '1';
        } else if (cur && len >= 6 && starts_with_ci(line, "auto=")) {
            cur->autorun = line[5] == '1';
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
    api->printf("[MENU] %d apps in APPS.INI\n", n_apps);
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

static int has_patcher(void) {
    uint32_t h = 0;
    if (!api->file_open("C:\\KPHB\\PATCHER.KPH", KPHB_O_RDONLY, &h) &&   /* the 8.3 name, as the loader */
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
        int total = N_MODS + 1;
        int top = sel >= VIS_ROWS ? sel - VIS_ROWS + 1 : 0;
        if (top + VIS_ROWS > total) top = total > VIS_ROWS ? total - VIS_ROWS : 0;
        for (int r = 0; r < VIS_ROWS && top + r < total; r++) {
            int i = top + r;
            int y = 60 + r * 36;
            uint32_t c = i == sel ? C_DARK : C_TEXT;
            if (i == sel) fill(8, y, W - 16, 36, C_SEL);
            if (i == N_MODS) {
                text(24, y + 2, "Save", c, 2);
                continue;
            }
            text(24, y + 2, mod_on[i] ? "[x]" : "[ ]", c, 2);
            text(88, y + 2, MODS[i].label, mod_on[i] ? c : (i == sel ? C_DARK : C_DIM), 2);
            char v[16];
            if (MODS[i].choices) put_s(v, MODS[i].choices[mod_val[i] - MODS[i].min]);
            else if (MODS[i].min == MODS[i].max) put_s(v, "");
            else put_u(v, (uint32_t)mod_val[i]);
            text(544, y + 2, v, c, 2);
        }
        if (top > 0) text(W - 28, 60, "^", C_DIM, 2);
        if (top + VIS_ROWS < total) text(W - 28, 60 + (VIS_ROWS - 1) * 36, "v", C_DIM, 2);
        text(24, H - 56, status, C_TEXT, 1);
        text(24, H - 32, "OK on/off  LEFT/RIGHT value  Save: applied at next start  INFO tab", C_DIM, 1);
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
        }
        if (top > 0) text(W - 28, 64, "^", C_DIM, 2);
        if (top + VIS_ROWS < n) text(W - 28, 64 + (VIS_ROWS - 1) * 36, "v", C_DIM, 2);
        if (!tab && sel < n) text(24, H - 76, apps[sel].desc, C_DIM, 1);
        if (tab && script_run) {
            char line[64];
            put_u(put_s(put_s(line, script_name), " is running, OK stops it: line "), script_line);
            text(24, H - 76, line, C_SEL, 1);
        }
        text(24, H - 56, tab && !status[0] ? script_end : status, C_TEXT, 1);
        text(24, H - 32, tab ? "OK close the menu and run  INFO next tab  MENU close" : "UP/DOWN choose  OK run  INFO next tab  MENU close", C_DIM, 1);
    } else if (tab == 3) {
        if (!crash[0]) text(24, 80, "no crash caught", C_DIM, 2);
        int y = 60;
        char row[92];
        for (const char *l = crash; (l = crash_line(l, row, sizeof(row))) && y < (int)H - 60; y += 20)
            text(8, y, row, y == 60 ? C_SEL : C_TEXT, 1);
        text(24, H - 56, status, C_TEXT, 1);
        text(24, H - 32, "OK delete CRASH.TXT  INFO next tab  MENU close", C_DIM, 1);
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
        put_s(p, " s");
        text(24, 104, line, C_TEXT, 2);
        text(24, 160, "keys held:", C_DIM, 2);
        int x = 24, y = 200;
        for (uint32_t i = 0; i < N_KEYS; i++) {
            if (!api->key_is_down(KEYS[i].id)) continue;
            if (x > (int)W - 150) { x = 24; y += 36; }
            x = text(x, y, KEYS[i].name, C_SEL, 2) + 16;
        }
        text(24, H - 32, "INFO next tab  MENU close (MENU, ERASE and INFO are not shown here)", C_DIM, 1);
    }
    show();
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
    load_scripts();
    bsod = tab == 3;   /* opened by a caught fault: crash_new() just copied the record from the agent */
    if (!bsod) load_crash();
    menu_up = 1;
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int sel = 0, leave = 0;
    uint32_t info = 0;
    retakes = 0;
    shown = 0;
    uint8_t prev[6] = {1, 1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[6] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO};
    draw(tab, sel);
    wait_release();
    while (!leave) {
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
                int rows = tab == 0 ? n_apps : (tab == 1 ? N_MODS + 1 : (tab == 4 ? n_scripts : 0));
                if (k == 0 && sel > 0) sel--;
                if (k == 1 && sel + 1 < rows) sel++;
                if (k == 5) {
                    tab = (tab + 1) % N_TABS;
                    sel = 0;
                    status[0] = 0;
                }
                if (tab == 1 && (k == 2 || k == 3) && sel < N_MODS) {
                    const mod_def_t *m = &MODS[sel];
                    int v = mod_val[sel] + (k == 3 ? m->step : -m->step);
                    mod_val[sel] = (int16_t)(v < m->min ? m->min : (v > m->max ? m->max : v));
                }
                if (tab == 1 && k == 4 && sel < N_MODS) mod_on[sel] ^= 1u;
                if (tab == 4 && k == 4 && sel < n_scripts) leave = script_start(scripts[sel]);
                if (tab == 3 && k == 4 && crash[0]) {
                    int ok = api->file_delete("C:\\KPHB\\CRASH.TXT");
                    crash[0] = 0;
                    put_s(status, ok ? "CRASH.TXT deleted" : "no CRASH.TXT on the card");
                }
                if (tab == 1 && k == 4 && sel == N_MODS) {
                    int ok = save_mods();
                    put_s(status, !ok ? "could not write MODS.INI"
                                      : (has_patcher() ? "saved: restart the camera to apply"
                                                       : "saved, but no KPHB\\PATCHER.KPH on the card"));
                }
                if (k == 4 && tab == 0 && sel < n_apps && apps[sel].bg) {
                    int rc = KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(apps[sel].bin) : -1;
                    api->printf("[MENU] background %s rc=%d\n", apps[sel].bin, rc);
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
    menu_up = 0;
    api->printf("[MENU] close (OSD1 taken back %u times)\n", retakes);
}

/* Safe mode (patcher.c): the same stable point as AGENT.KPHB's boot_mark_tick, for a card without the agent */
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

/* The `auto=1` app, 1.5 s after the first GUI mode: early enough that a start it hangs keeps the BOOTING mark, so the
 * next one is in safe mode and leaves it out. GREEN held then, or a crash record of this start, leaves it out too. */
static void autostart_tick(void) {
    static uint32_t t0, done;
    uint32_t mode;
    if (done || !gui_mode(&mode)) return;
    uint32_t now = api->ticks_ms();
    if (!t0) t0 = now | 1u;
    if (now - t0 < 1500u) return;
    done = 1;
    const app_t *app = 0;
    for (int i = 0; i < n_apps && !app; i++)
        if (apps[i].bg && apps[i].autorun) app = &apps[i];
    if (!app || !KPHB_HAS(api, spawn_kphb)) return;
    const volatile uint32_t *sh = KPHB_HAS(api, shared) ? api->shared : 0;
    const volatile kphb_modrec_t *rec = kphb_modrec_find(sh);
    if ((rec && rec->safe) || (sh && sh[KPHB_SH_CRASH_SEQ]) || api->key_is_down(KPHB_KEY_GREEN)) {
        api->printf("[MENU] autostart left out: %s\n", app->bin);
        return;
    }
    api->printf("[MENU] autostart %s rc=%d\n", app->bin, api->spawn_kphb(app->bin));
}

static void boot_mark_tick(void) {
    static uint32_t t0, done;
    uint32_t mode;
    if (done || !gui_mode(&mode)) return;
    uint32_t now = api->ticks_ms();
    if (!t0) t0 = now | 1u;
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
    for (;;) {
        api->sleep_ms(50);
        int combo = api->key_is_down(KPHB_KEY_GREEN) && api->key_is_down(KPHB_KEY_INFO) &&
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
        autostart_tick();
        boot_mark_tick();
    }
}
