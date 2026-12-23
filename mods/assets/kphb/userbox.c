/*
 * USER Mode BOX (backported from Pentax K-3 Mark III v2.00): save and restore complete
 * per-USER-mode camera setting banks (IDs 0x000..0x1AD, 430 bytes) to/from the SD card.
 *
 * Files: C:\KPHB\USERBOX\BOX1.UBX .. BOX8.UBX (16-byte header + 430 setting bytes = 446 B).
 * Never touches common/system/calibration settings (>= 0x1AE).
 * A box remembers the lens it was saved with (the two spare bytes at the end); with that lens on, the list opens on it.
 * Controls: UP/DOWN choose slot, RIGHT save current settings to slot, OK load slot (or save
 * if empty), ERASE/MENU return to launcher. The CC (drive, metering, AF mode) takes a loaded box when the control panel
 * closes, which the launcher's GREEN+INFO opened (docs/sysparam.md "Push"); pushing it from here would wait for ever
 * for the tasks the launcher suspended.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_setting.h"
#include "font8x16.h"

#define W KPHB_LCD_W
#define H KPHB_LCD_H

#define C_BG   0xFF1E222Au
#define C_BAR  0xFF2C4A6Bu
#define C_SEL  0xFF2C9BE8u
#define C_TEXT 0xFFF0F0F0u
#define C_DIM  0xFF98A0A8u
#define C_OK   0xFF60D870u
#define C_DARK 0xFF101010u

#define USER_SET_COUNT     0x1AEu       /* 430 per-USER-mode settings (0x000..0x1AD) */
#define N_SLOTS            8
#define UBX_MAGIC          0x5842504Bu  /* "KPBX" */
#define UBX_VER            1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t csum;
    uint8_t  data[USER_SET_COUNT];
    uint8_t  lens[2];   /* lens_now(); 0 = none or a file from before */
} ubx_file_t;

static const kphb_api_t *api;
static uint32_t *fb;
static uint8_t cur_set[USER_SET_COUNT];
static uint8_t slot_valid[N_SLOTS], slot_lens[N_SLOTS];
static uint32_t lens;
static uint16_t slot_diff[N_SLOTS];
static char status[64];

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h && j < (int)H; j++)
        for (int i = x; i < x + w && i < (int)W; i++) fb[j * (int)W + i] = c;
}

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

static char *put_s(char *p, const char *s) {
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}

static char *put_u(char *p, uint32_t v) {
    char tmp[11];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}

static uint32_t fnv_csum(const uint8_t *d, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ d[i]) * 16777619u;
    return h;
}

static void slot_path(int idx, char *out) {
    char *p = put_s(out, "C:\\KPHB\\USERBOX\\BOX");
    *p++ = (char)('1' + idx);
    put_s(p, ".UBX");
}

/* The lens on the camera: id << 8 | series, 0 = none that says what it is. The CC's lens object is static (docs/soc.md
 * "KAF lens ROM"): +0xd5 low nibble = series, +0xe4 = its ROM, id at 0x13. Only read. */
#define CC_LENS 0x41049B38u
static uint32_t lens_now(void) {
    const volatile uint8_t *l = (const volatile uint8_t *)CC_LENS;
    uint32_t id = l[0xE4u + 0x13u];
    return id ? id << 8 | (l[0xD5u] & 15u) : 0u;
}

static int read_current_settings(uint8_t out[USER_SET_COUNT]) {
    if (!*(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u)) return 0;
    for (uint32_t id = 0; id < USER_SET_COUNT; id++) out[id] = (uint8_t)setting_read(id);
    return 1;
}

static int apply_settings(const uint8_t in[USER_SET_COUNT], uint32_t *changed_out) {
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0;
    ((void (*)(uint32_t))FW_SETTING_SYNC)(svc);
    uint32_t chg = 0;
    for (uint32_t id = 0; id < USER_SET_COUNT; id++) {
        if (in[id] == cur_set[id]) continue;
        ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(svc, id, (uint32_t)in[id], 0xFFu);
        cur_set[id] = in[id];
        chg++;
    }
    if (changed_out) *changed_out = chg;
    return 1;
}

static int load_slot_file(int idx, ubx_file_t *out) {
    char path[40];
    slot_path(idx, path);
    uint32_t h = 0, sz = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    int ok = api->file_size(h, &sz) && sz == sizeof(*out) && api->file_read(h, out, sizeof(*out));
    api->file_close(h);
    if (!ok) return 0;
    if (out->magic != UBX_MAGIC || out->version != UBX_VER || out->count != USER_SET_COUNT) return 0;
    if (out->csum != fnv_csum(out->data, USER_SET_COUNT)) return 0;
    return 1;
}

static int save_slot_file(int idx) {
    static ubx_file_t f;
    f.magic = UBX_MAGIC;
    f.version = UBX_VER;
    f.count = USER_SET_COUNT;
    for (uint32_t i = 0; i < USER_SET_COUNT; i++) f.data[i] = cur_set[i];
    f.csum = fnv_csum(f.data, USER_SET_COUNT);
    lens = lens_now();
    f.lens[0] = (uint8_t)(lens >> 8);
    f.lens[1] = (uint8_t)lens;
    api->file_mkdir("C:\\KPHB\\USERBOX");
    char path[40];
    slot_path(idx, path);
    uint32_t h = 0;   /* over the old box, same size: on a full card a delete first would lose it */
    if (!api->file_open(path, KPHB_O_RDWR, &h) && !api->file_open(path, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, &f, sizeof(f));
    api->file_close(h);
    return ok;
}

static void refresh_slots(void) {
    static ubx_file_t tmp;
    for (int i = 0; i < N_SLOTS; i++) {
        if (load_slot_file(i, &tmp)) {
            slot_valid[i] = 1;
            uint16_t d = 0;
            for (uint32_t k = 0; k < USER_SET_COUNT; k++)
                if (tmp.data[k] != cur_set[k]) d++;
            slot_diff[i] = d;
            slot_lens[i] = lens && ((uint32_t)tmp.lens[0] << 8 | tmp.lens[1]) == lens;
        } else {
            slot_valid[i] = 0;
            slot_diff[i] = 0;
        }
    }
}

static void draw(int sel) {
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "USER Mode BOX (K-3 III)", C_TEXT, 2);
    for (int i = 0; i < N_SLOTS; i++) {
        int y = 60 + i * 40;
        uint32_t fg = i == sel ? C_DARK : C_TEXT;
        if (i == sel) fill(8, y, W - 16, 38, C_SEL);
        char line[32], *p = put_s(line, "BOX ");
        *p++ = (char)('1' + i);
        *p = 0;
        text(24, y + 3, line, fg, 2);
        if (slot_valid[i]) {
            if (slot_diff[i] == 0) {
                text(180, y + 3, "saved (matches current)", i == sel ? C_DARK : C_OK, 2);
            } else {
                p = put_s(line, "saved (");
                p = put_u(p, slot_diff[i]);
                put_s(p, " diffs)");
                text(180, y + 3, line, fg, 2);
            }
            if (slot_lens[i]) text(W - 88, y + 11, "this lens", i == sel ? C_DARK : C_OK, 1);
        } else {
            text(180, y + 3, "[empty]", i == sel ? C_DARK : C_DIM, 2);
        }
    }
    text(24, H - 56, status, C_OK, 1);
    text(24, H - 32, "UP/DOWN slot  RIGHT save  OK load (or save if empty)  ERASE back", C_DIM, 1);
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
}

static void wait_release(void) {
    static const uint8_t keys[] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT,
                                   KPHB_KEY_OK, KPHB_KEY_ERASE, KPHB_KEY_MENU};
    for (int t = 0; t < 150; t++) {
        int any = 0;
        for (uint32_t i = 0; i < sizeof(keys); i++)
            if (api->key_is_down(keys[i])) any = 1;
        if (!any) break;
        api->sleep_ms(20);
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) api->exit_task();
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);
    int main_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    status[0] = 0;
    if (!read_current_settings(cur_set)) {
        put_s(status, "SettingDataService unavailable");
    }
    lens = lens_now();
    refresh_slots();
    int sel = 0;
    while (sel < N_SLOTS && !(slot_valid[sel] && slot_lens[sel])) sel++;
    if (sel == N_SLOTS) sel = 0;
    else put_s(status, slot_diff[sel] ? "This box was saved with the lens on the camera: OK loads it" : "The box of this lens is loaded");
    api->printf("[USERBOX] open (430 user settings), lens %04x, BOX%d\n", lens, sel + 1);
    draw(sel);
    wait_release();
    static const uint8_t nav[4] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_RIGHT, KPHB_KEY_OK};
    uint8_t prev[4] = {1, 1, 1, 1};
    for (;;) {
        if (api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_MENU)) break;
        if (main_on && !api->key_is_down(KPHB_KEY_MAIN)) break;   /* power switch: the paused camera must run to turn off */
        int dirty = 0;
        for (int k = 0; k < 4; k++) {
            uint8_t d = (uint8_t)api->key_is_down(nav[k]);
            if (d && !prev[k]) {
                dirty = 1;
                if (k == 0 && sel > 0) sel--;
                else if (k == 1 && sel + 1 < N_SLOTS) sel++;
                else if (k == 2 || (k == 3 && !slot_valid[sel])) {
                    read_current_settings(cur_set);
                    int ok = save_slot_file(sel);
                    refresh_slots();
                    char *p = put_s(status, ok ? "Saved BOX " : "Save failed BOX ");
                    *p++ = (char)('1' + sel);
                    put_s(p, ok ? " (430 settings)" : "");
                    api->printf("[USERBOX] saved BOX%d ok=%d\n", sel + 1, ok);
                } else if (k == 3 && slot_valid[sel]) {
                    static ubx_file_t tmp;
                    uint32_t chg = 0;
                    int ok = load_slot_file(sel, &tmp) && apply_settings(tmp.data, &chg);
                    refresh_slots();
                    char *p = put_s(status, ok ? "Loaded BOX " : "Load failed BOX ");
                    *p++ = (char)('1' + sel);
                    if (ok) { p = put_s(p, " (changed "); p = put_u(p, chg); put_s(p, ")"); }
                    api->printf("[USERBOX] loaded BOX%d ok=%d changed=%u\n", sel + 1, ok, chg);
                }
            }
            prev[k] = d;
        }
        if (dirty) draw(sel);
        api->sleep_ms(15);
    }
    api->osd_set_fb(ofb, ow, oh, op);
    wait_release();
    api->free(fb);
    api->printf("[USERBOX] close\n");
    api->exit_task();
}
