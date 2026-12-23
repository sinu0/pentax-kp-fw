#ifndef KPHB_SHOOT_H
#define KPHB_SHOOT_H
/* Pictures from live view and INI values, for background apps. Include it after `static const kphb_api_t *api;`. */
#include "kphb_lens.h"
#include "kphb_setting.h"
#include "kphb_info.h"

#define FW_KEY_EMULATE     0x40A57538u  /* int KeyEmulate(uint32_t id, uint32_t val): 0 down, 1 up, 0xFF hardware */
#define SET_DRIVE          0x00u        /* 0 = Single */
#define SET_AF_BUTTON      0xBDu        /* still "AF Button": 1 = AF2 (FUN_4070e564): the half press does not focus */
#define AF_BUTTON_AF2      1u

static void key_emu(uint32_t id, uint32_t val) {
    ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)(id, val);
}

static uint32_t setting_svc(void) { return *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u); }
static void setting_set(uint32_t id, uint32_t v, uint32_t um) {
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(setting_svc(), id, v, um);
}

static uint32_t read_file(const char *path, char *buf, uint32_t max) {
    uint32_t h = 0, sz = 0;
    buf[0] = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0u;
    if (!api->file_size(h, &sz) || sz >= max || !api->file_read(h, buf, sz)) sz = 0u;
    api->file_close(h);
    buf[sz] = 0;
    return sz;
}

static int32_t parse_num(const char *s) {
    int neg = *s == '-';
    uint32_t v = 0u;
    for (s += neg; *s >= '0' && *s <= '9' && v < 1000000u; s++) v = v * 10u + (uint32_t)(*s - '0');
    return neg ? -(int32_t)v : (int32_t)v;
}

/* the number after `key=` at a line start, `def` when it is absent or outside min..max */
static int32_t ini(const char *buf, const char *key, int32_t min, int32_t max, int32_t def) {
    for (const char *p = buf; *p;) {
        const char *q = p, *k = key;
        while (*k && *q == *k) q++, k++;
        if (!*k && *q == '=') {
            int32_t v = parse_num(q + 1);
            return v < min || v > max ? def : v;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return def;
}

#define FW_APO_SERVICE   0x4105B8B0u   /* AutoPowerOffTimerService * */
#define FW_VT_APO        0x40E2069Cu
#define FW_APO_RESTART   0x4045C11Cu   /* (svc): the scheduler calls it for every key and dial event */

/* Holds off the auto power-off; call it all the time */
static inline void stay_on(void) {
    static uint32_t last;
    uint32_t now = api->ticks_ms(), svc = *(const volatile uint32_t *)FW_APO_SERVICE;
    if (now - last < 5000u || !ram_ptr_ok(svc) || *(const volatile uint32_t *)svc != FW_VT_APO) return;
    last = now;
    ((void (*)(uint32_t))FW_APO_RESTART)(svc);
}

/* The key part of shoot() */
static int shutter_keys(uint32_t half_ms, void (*nap)(uint32_t ms)) {
    int taken = 0;
    key_emu(KPHB_KEY_SWS, 0u);
    nap(half_ms);
    key_emu(KPHB_KEY_SWR, 0u);
    for (uint32_t t = 0; t < 200u; t += 10u) {
        nap(10);
        taken |= gui_mode_id() != 3u;
    }
    key_emu(KPHB_KEY_SWR, 1u);
    nap(50);
    key_emu(KPHB_KEY_SWS, 1u);
    nap(50);
    key_emu(KPHB_KEY_SWR, 0xFFu);
    key_emu(KPHB_KEY_SWS, 0xFFu);
    return taken;
}

/* Half press for half_ms, full press; 1 when the camera left live view for the capture. `nap` waits and may look at the
 * keys meanwhile; the sequence always runs to its end, so the shutter is never left held.
 * no_af: the half press does not search focus. The setting changes for these 0.5 to 0.65 s only: the camera saves its settings
 * to flash about 0.75 s after it is switched off, or switches itself off, and a longer change could be kept for good. */
static inline int shoot(uint32_t half_ms, void (*nap)(uint32_t ms), int no_af) {
    const uint32_t um = *(const volatile uint32_t *)FW_USER_MODE, af_button = no_af ? setting_read(SET_AF_BUTTON) : 0u;
    if (no_af) {
        setting_set(SET_AF_BUTTON, AF_BUTTON_AF2, um);
        nap(120u);   /* the firmware takes a while to act on it: 20 ms still focused, 60 ms did not (QEMU) */
    }
    int taken = shutter_keys(half_ms, nap);
    if (no_af) setting_set(SET_AF_BUTTON, af_button, um);
    for (uint32_t t = 0; t < 1500u && !taken; t += 10u) {
        nap(10);
        taken = gui_mode_id() != 3u;
    }
    return taken;
}

#endif
