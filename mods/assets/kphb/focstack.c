/*
 * Auto Focus Stacking / Focus Bracketing (Tier 2.5 macro & landscape stacking controller).
 *
 * Background KPHB app (bg=1), started/stopped from the Launcher Apps tab.
 * Reads optional C:\KPHB\FOCSTACK.INI:
 *   shots=3          (2..30, default 3)
 *   step=50          (10..250 mK per shot, default 50)
 *   delay_ms=1400    (400..5000 ms between shutter & step, default 1400)
 *   return_zero=1    (1 = drive lens back to initial focus after stack, default 1)
 *
 * Focus on the nearest point of your subject, then press RAW/Fx1 (without GREEN):
 *   For each frame i = 0..shots-1:
 *     1. Fires a real camera shutter capture via KP's KeyEmulate (0x40A57538: SWS + SWR).
 *     2. Waits delay_ms for exposure + SD card write.
 *     3. Steps focus FAR by +step mK via ContrastAfService::MicromotionFocus (0x405CF6F0,
 *        with automatic lens backlash compensation).
 *   Finally returns focus cleanly to 0 (-(shots-1)*step mK).
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_KEY_EMULATE     0x40A57538u  /* int KeyEmulate(uint32_t id, uint32_t val) */
#define FW_CAF_FACTORY     0x405728ACu  /* void *ContrastAfServiceFactory::Instance(void) */
#define FW_CAF_MICROMOTION 0x405CF6F0u  /* int ContrastAfService::MicromotionFocus(caf, int step) */
#define FW_GUI_FACTORY     0x4101FDE0u  /* *(+4) = GuiApp*, *(GuiApp+0xac) = GuiModeManager* */
#define FW_GUI_ACTIVE_MODE 0x406ED14Cu  /* uint32_t GuiModeManager::GetActiveModeId(mgr) */

static const kphb_api_t *api;

static void key_emu(uint32_t id, uint32_t val) {
    ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)(id, val & 0xFFu);
}

static uint32_t get_gui_mode(void) {
    uint32_t app = *(const volatile uint32_t *)(FW_GUI_FACTORY + 4u);
    if (!app) return 0u;
    uint32_t mgr = *(const volatile uint32_t *)(app + 0xACu);
    if (!mgr) return 0u;
    return ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr);
}

static void wait_ready_to_shoot(uint32_t max_ms) {
    for (uint32_t ms = 0u; ms < max_ms && !api->stop_requested(); ms += 50u) {
        uint32_t m = get_gui_mode();
        if (m == 1u || m == 3u) return;
        api->sleep_ms(50);
    }
}

static void trigger_shutter(void) {
    /* CC KeyEmulate polarity (docs/usb-live.md): 0 = DOWN (active low), 1 = UP, 0xFF = return to HW scan */
    key_emu(KPHB_KEY_SWS, 0u);
    api->sleep_ms(350);
    key_emu(KPHB_KEY_SWR, 0u);
    api->sleep_ms(180);
    key_emu(KPHB_KEY_SWR, 1u);
    api->sleep_ms(50);
    key_emu(KPHB_KEY_SWS, 1u);
    api->sleep_ms(50);
    key_emu(KPHB_KEY_SWR, 0xFFu);
    key_emu(KPHB_KEY_SWS, 0xFFu);
}

static int str_eq(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

static uint32_t parse_u32(const char *s) {
    uint32_t v = 0u;
    while (*s >= '0' && *s <= '9') { v = v * 10u + (uint32_t)(*s - '0'); s++; }
    return v;
}

static int drive_focus_step(int32_t step) {
    if (step == 0) return 1;
    uint32_t fac = ((uint32_t (*)(void))FW_CAF_FACTORY)();
    if (!fac) return -1;
    uint32_t caf = *(const volatile uint32_t *)(fac + 4u);
    if (!caf) return -2;
    uint32_t focus_svc = *(const volatile uint32_t *)(caf + 0x68u);
    if (!focus_svc) return -3;
    return ((int (*)(uint32_t, int32_t))FW_CAF_MICROMOTION)(caf, step);
}

static void load_config(uint32_t *shots, int32_t *step, uint32_t *delay_ms, uint32_t *ret_zero) {
    *shots = 3u;
    *step = 50;
    *delay_ms = 1400u;
    *ret_zero = 1u;

    static char buf[512];
    uint32_t h = 0, sz = 0;
    if (!api->file_open("C:\\KPHB\\FOCSTACK.INI", KPHB_O_RDONLY, &h)) return;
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
        uint32_t v = parse_u32(eq);
        if (str_eq(line, "shots") && v >= 2u && v <= 30u) *shots = v;
        else if (str_eq(line, "step") && v >= 10u && v <= 250u) *step = (int32_t)v;
        else if (str_eq(line, "delay_ms") && v >= 400u && v <= 5000u) *delay_ms = v;
        else if (str_eq(line, "return_zero") && v <= 1u) *ret_zero = v;
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;

    uint32_t shots = 3u, delay_ms = 1400u, ret_zero = 1u;
    int32_t step = 50;
    load_config(&shots, &step, &delay_ms, &ret_zero);
    api->printf("[FOCSTACK] running shots=%u step=%d delay=%u ret0=%u\n",
                shots, step, delay_ms, ret_zero);

    uint8_t prev_raw = 0u;
    while (!api->stop_requested()) {
        int combo = api->key_is_down(KPHB_KEY_GREEN) != 0u;   /* GREEN + RAW is the launcher hotkey */
        uint8_t raw_now = (uint8_t)(!combo && api->key_is_down(KPHB_KEY_RAW) != 0u);
        if (raw_now && !prev_raw) {
            /* Wait for RAW release before firing stack */
            for (int t = 0; t < 60 && api->key_is_down(KPHB_KEY_RAW); t++) api->sleep_ms(20);
            api->printf("[FOCSTACK] start shots=%u step=%d\n", shots, step);
            int32_t net_off = 0;
            uint32_t taken = 0u;
            for (uint32_t i = 0u; i < shots && !api->stop_requested(); i++) {
                wait_ready_to_shoot(4000u);
                api->printf("[FOCSTACK] shot %u/%u off=%d mode=%u\n", i + 1u, shots, net_off, get_gui_mode());
                trigger_shutter();
                taken++;
                for (uint32_t ms = 0u; ms < delay_ms && !api->stop_requested(); ms += 50u) {
                    api->sleep_ms(50);
                }
                wait_ready_to_shoot(4000u);
                if (i + 1u < shots && !api->stop_requested()) {
                    int rc = drive_focus_step(step);
                    if (rc >= 0) net_off += step;
                    api->printf("[FOCSTACK] step +%d rc=%d off=%d\n", step, rc, net_off);
                    api->sleep_ms(300);
                }
            }
            int ret_rc = 0;
            if (ret_zero && net_off != 0) {
                ret_rc = drive_focus_step(-net_off);
                if (ret_rc >= 0) net_off = 0;
            }
            api->printf("[FOCSTACK] done shots=%u final_off=%d ret_rc=%d\n", taken, net_off, ret_rc);
            prev_raw = 0u;
        } else {
            prev_raw = raw_now;
        }
        api->sleep_ms(30);
    }

    api->printf("[FOCSTACK] stopped\n");
}
