/*
 * KPHB launcher menu (docs/launcher-menu-plan.md, phase 1): a resident task started by the zero-flash loader.
 *
 * Sleeps in 50 ms steps. GREEN + INFO held for 300 ms (not while the shutter is pressed) opens the menu: the stock
 * camera tasks are paused (api->camera_pause), the menu draws on its own OSD1 buffer, and closes with MENU or ERASE
 * (or the power switch) back to the camera.
 *   Apps tab: the entries of C:\KPHB\APPS.INI ([Name] / bin= / desc=); OK runs one (api->exec_kphb) and comes back.
 *   Info tab: board version, uptime and the keys held now (a live key tester).
 * Needs KPHB API v2 (loader_ram.bin).
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

#define W        KPHB_LCD_W
#define H        KPHB_LCD_H
#define MAX_APPS 10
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
} app_t;

static app_t apps[MAX_APPS];
static int n_apps;
static char status[48];

static const struct { uint8_t id; const char *name; } KEYS[] = {
    {KPHB_KEY_OK, "OK"}, {KPHB_KEY_LEFT, "LEFT"}, {KPHB_KEY_RIGHT, "RIGHT"}, {KPHB_KEY_UP, "UP"},
    {KPHB_KEY_DOWN, "DOWN"}, {KPHB_KEY_INFO, "INFO"}, {KPHB_KEY_LIVE, "LV"}, {KPHB_KEY_AFMODE, "AFMODE"},
    {KPHB_KEY_ERASE, "ERASE"}, {KPHB_KEY_RAW, "RAW"}, {KPHB_KEY_MOVIE, "MOVIE"}, {KPHB_KEY_GREEN, "GREEN"},
    {KPHB_KEY_AFSTART, "AF"}, {KPHB_KEY_SWS, "HALF"}, {KPHB_KEY_SWR, "SHUTTER"}, {KPHB_KEY_MENU, "MENU"},
    {KPHB_KEY_DISP, "PLAY"}, {KPHB_KEY_LIGHT, "LIGHT"}, {KPHB_KEY_GPS, "GPS"}, {KPHB_KEY_DOOR, "DOOR"},
};
#define N_KEYS (sizeof(KEYS) / sizeof(KEYS[0]))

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
            }
        } else if (cur && len > 4 && line[0] == 'b' && line[1] == 'i' && line[2] == 'n' && line[3] == '=') {
            copy_str(cur->bin, line + 4, len - 4, sizeof(cur->bin));
        } else if (cur && len > 5 && line[0] == 'd' && line[1] == 'e' && line[2] == 's' && line[3] == 'c' && line[4] == '=') {
            copy_str(cur->desc, line + 5, len - 5, sizeof(cur->desc));
        }
        line = *end ? end + 1 : end;
    }
    api->printf("[MENU] %d apps in APPS.INI\n", n_apps);
}

/* --- screens --- */

static void draw(int tab, int sel) {
    fb = shown == bufs[0] ? bufs[1] : bufs[0];
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "KPHB", C_TEXT, 2);
    fill(tab == 0 ? 120 : 248, 4, 120, 40, C_SEL);
    text(136, 8, "Apps", tab == 0 ? C_DARK : C_TEXT, 2);
    text(264, 8, "Info", tab == 1 ? C_DARK : C_TEXT, 2);
    if (tab == 0) {
        if (!n_apps) text(24, 80, "no C:\\KPHB\\APPS.INI", C_DIM, 2);
        for (int i = 0; i < n_apps; i++) {
            int y = 64 + i * 36;
            if (i == sel) fill(8, y, W - 16, 36, C_SEL);
            text(24, y + 2, apps[i].name, i == sel ? C_DARK : C_TEXT, 2);
        }
        if (sel < n_apps) text(24, H - 76, apps[sel].desc, C_DIM, 1);
        text(24, H - 56, status, C_TEXT, 1);
        text(24, H - 32, "UP/DOWN choose  OK run  LEFT/RIGHT tab  MENU close", C_DIM, 1);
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
        text(24, H - 32, "LEFT/RIGHT tab  MENU close (MENU and ERASE are not shown here)", C_DIM, 1);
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

static void menu_session(void) {
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0;
    api->camera_pause(1);
    api->printf("[MENU] open\n");
    status[0] = 0;
    int tab = 0, sel = 0;
    uint32_t info = 0;
    retakes = 0;
    shown = 0;
    uint8_t prev[5] = {1, 1, 1, 1, 1};   /* held at open: not a press */
    static const uint8_t nav[5] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK};
    draw(tab, sel);
    wait_release();
    for (;;) {
        if (api->key_is_down(KPHB_KEY_MENU) || api->key_is_down(KPHB_KEY_ERASE)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;
        int dirty = 0;
        if (tab == 1 && info_state() != info) {
            info = info_state();
            dirty = 1;
        }
        for (int k = 0; k < 5; k++) {
            uint8_t down = (uint8_t)api->key_is_down(nav[k]);
            if (down && !prev[k]) {
                dirty = 1;
                if (k == 0 && sel > 0) sel--;
                if (k == 1 && sel + 1 < n_apps) sel++;
                if (k == 2 || k == 3) tab ^= 1;
                if (k == 4 && tab == 0 && sel < n_apps) {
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
    api->printf("[MENU] resident: hold GREEN+INFO to open\n");
    uint32_t held = 0;
    for (;;) {
        api->sleep_ms(50);
        int combo = api->key_is_down(KPHB_KEY_GREEN) && api->key_is_down(KPHB_KEY_INFO) &&
                    !api->key_is_down(KPHB_KEY_SWS) && !api->key_is_down(KPHB_KEY_SWR);
        held = combo ? held + 50u : 0u;
        if (held >= HOLD_MS) {
            held = 0;
            menu_session();
        }
    }
}
