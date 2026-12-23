/*
 * Fx Button "While Pressed" momentary setting override (backported from Pentax K-3 Mark III v2.10).
 *
 * Background KPHB daemon (bg=1), started/stopped from the Launcher Apps tab.
 * Reads C:\KPHB\FXHOLD.INI (optional; defaults to key=raw, setting_id=0xDA [AE Metering], hold_val=2 [Spot]):
 *   key=raw|green|afmode|erase|light
 *   preset=spot_meter|raw_plus|hdr|zebra|mono   (or explicit setting_id=0x.. & hold_val=N)
 *
 * While the chosen button is held (without GREEN+INFO launcher combo), saves the current
 * SettingDataService value, writes hold_val, and restores the saved value cleanly on release
 * (or on stop_requested()). Bounds-checked (id < 0x1AE, val <= 0xFF): never touches common/cal data.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_setting.h"

#define USER_SET_MAX       0x1AEu

static const kphb_api_t *api;

static int str_eq(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

static uint32_t parse_u32(const char *s) {
    uint32_t base = 10u, v = 0u;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16u; s += 2; }
    while (*s) {
        uint32_t d;
        if (*s >= '0' && *s <= '9') d = (uint32_t)(*s - '0');
        else if (base == 16u && *s >= 'a' && *s <= 'f') d = (uint32_t)(*s - 'a' + 10);
        else if (base == 16u && *s >= 'A' && *s <= 'F') d = (uint32_t)(*s - 'A' + 10);
        else break;
        v = v * base + d;
        s++;
    }
    return v;
}

static int get_setting(uint32_t id, uint32_t *out) {
    if (id >= USER_SET_MAX) return 0;
    if (!*(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u)) return 0;
    *out = setting_read(id);
    return 1;
}

static int set_setting(uint32_t id, uint32_t val, uint32_t um) {
    if (id >= USER_SET_MAX || val > 0xFFu) return 0;
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0;
    /* FW_SETTING_SET updates both svc+0x18 and *(svc+0x10) for this single ID */
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(svc, id, val, um);
    return 1;
}

static void load_config(uint8_t *key_id, uint32_t *set_id, uint32_t *hold_val) {
    *key_id = KPHB_KEY_RAW;   /* Fx1 / RAW button */
    *set_id = 0xDAu;          /* AE Metering Mode (0=Multi, 1=Center, 2=Spot) */
    *hold_val = 2u;           /* Spot metering while pressed */

    static char buf[1024];
    uint32_t h = 0, sz = 0;
    if (!api->file_open("C:\\KPHB\\FXHOLD.INI", KPHB_O_RDONLY, &h)) return;
    if (!api->file_size(h, &sz) || sz == 0u || sz >= sizeof(buf)) { api->file_close(h); return; }
    if (!api->file_read(h, buf, sz)) sz = 0u;
    api->file_close(h);
    buf[sz] = 0;

    for (char *p = buf; *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') *p++ = 0;
        char *e = line;
        while (*e) e++;
        while (e > line && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!*line || *line == '#') continue;
        char *eq = line;
        while (*eq && *eq != '=') eq++;
        if (*eq != '=') continue;
        *eq++ = 0;
        if (str_eq(line, "key")) {
            if (str_eq(eq, "raw")) *key_id = KPHB_KEY_RAW;
            else if (str_eq(eq, "green")) *key_id = KPHB_KEY_GREEN;
            else if (str_eq(eq, "afmode")) *key_id = KPHB_KEY_AFMODE;
            else if (str_eq(eq, "erase")) *key_id = KPHB_KEY_ERASE;
            else if (str_eq(eq, "light")) *key_id = KPHB_KEY_LIGHT;
        } else if (str_eq(line, "preset")) {
            if (str_eq(eq, "spot_meter")) { *set_id = 0xDAu; *hold_val = 2u; }
            else if (str_eq(eq, "raw_plus")) { *set_id = 0xD2u; *hold_val = 2u; }
            else if (str_eq(eq, "hdr")) { *set_id = 0x23u; *hold_val = 1u; }
            else if (str_eq(eq, "zebra")) { *set_id = 0x8Eu; *hold_val = 1u; }
            else if (str_eq(eq, "mono")) { *set_id = 0xE6u; *hold_val = 11u; }   /* 11 = Monochrome (9 is Cross) */
        } else if (str_eq(line, "setting_id")) {
            uint32_t v = parse_u32(eq);
            if (v < USER_SET_MAX) *set_id = v;
        } else if (str_eq(line, "hold_val")) {
            uint32_t v = parse_u32(eq);
            if (v <= 0xFFu) *hold_val = v;
        }
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;

    uint8_t key_id = 0;
    uint32_t set_id = 0, hold_val = 0;
    load_config(&key_id, &set_id, &hold_val);
    api->printf("[FXHOLD] running key=0x%02x setting=0x%x hold=%u\n", key_id, set_id, hold_val);

    int active = 0, was_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    uint32_t saved_val = 0, um = 0;   /* um: the user mode it was saved from; the mode dial may turn while the button is held */
    while (!api->stop_requested()) {
        if (!active && kphb_menu_closed(api)) {
            load_config(&key_id, &set_id, &hold_val);
            api->printf("[FXHOLD] key=0x%02x setting=0x%x hold=%u\n", key_id, set_id, hold_val);
        }
        int combo = (api->key_is_down(KPHB_KEY_AFMODE) || api->key_is_down(KPHB_KEY_GREEN)) && api->key_is_down(KPHB_KEY_INFO);
        int down = !combo && (api->key_is_down(key_id) != 0u) && !(was_on && !api->key_is_down(KPHB_KEY_MAIN));   /* power off: restore first */
        if (down && !active) {
            um = *(const volatile uint32_t *)FW_USER_MODE;
            if (get_setting(set_id, &saved_val) && set_setting(set_id, hold_val, um)) {
                active = 1;
                api->printf("[FXHOLD] active: set 0x%x=%u (saved=%u)\n", set_id, hold_val, saved_val);
            }
        } else if (!down && active) {
            set_setting(set_id, saved_val, um);
            active = 0;
            api->printf("[FXHOLD] released: restored 0x%x=%u\n", set_id, saved_val);
        }
        api->sleep_ms(25);
    }
    if (active) {
        set_setting(set_id, saved_val, um);
        api->printf("[FXHOLD] restored on stop 0x%x=%u\n", set_id, saved_val);
    }
    api->printf("[FXHOLD] stopped\n");
}
