/*
 * Time-lapse from day to night without a computer: KP Studio's interval job with "Follow the light", in the camera.
 * Background KPHB app (bg=1), started and stopped from the launcher. Tripod, mode dial on M, lens on A, focus on MF,
 * drive mode Single, status screen (no live view).
 *
 * RAW/Fx1 starts and stops a series. During an exposure the switch block stands still: hold RAW until it ends.
 * The first picture sets how bright they all are; after each picture the app meters the light and changes the exposure by
 * at most one EV step: the shutter first when it gets dark, ISO first when it gets light. The rule is kphb_ramp.h. The
 * aperture stays, and the exposure is left where it is at the end.
 * Between pictures the app restarts the camera's auto power off timer, as a key press does; the setting is not changed.
 *
 * C:\KPHB\TIMELAPS.INI, all optional, read at each start:
 *   every_s=10          5..3600 seconds from picture to picture
 *   frames=300          1..9999
 *   shutter_max_ms=0    the longest shutter (17 = 1/60, 500 = 0.5 s, 30000 = 30 s), at least 4 s shorter than every_s;
 *                       0 = what every_s allows
 *   iso_max=3200        100..819200, the highest ISO; 100 = only the shutter changes
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_lvosd.h"
#include "kphb_info.h"
#include "kphb_ramp.h"

static const kphb_api_t *api;
#include "kphb_shoot.h"

#define FW_REL_SERVICE   0x410543B0u   /* ReleaseService *, vtable below: what blocks the shutter (docs/kp-shots.md) */
#define FW_VT_RELEASE    0x40E07D40u
#define FW_APO_SERVICE   0x4105B8B0u   /* AutoPowerOffTimerService * */
#define FW_VT_APO        0x40E2069Cu
#define FW_APO_RESTART   0x4045C11Cu   /* (svc): the scheduler calls it for every key and dial event */

#define SET_ISO          0x6Au         /* Sv code */
#define SET_EV_STEPS     0x173u        /* 0 = 1/2, 1 = 1/3 */
#define SET_ISO_STEPS    0x174u        /* Sensitivity Steps: 0 = 1 EV, 1 = as EV steps */
#define KEY_FRONT_DIAL   0x2Cu         /* clicks: 1, or 0xFF = -1 */
#define MODE_STATUS      1u
#define MODE_REVIEW      4u
#define MODE_EXPOSING    259u
#define PROGRAM_M        8u            /* M with the lens on A */

#define LCD_OSD1  0x200C7000u
#define BOX_X     4u
#define BOX_Y     298u
#define BOX_W     410u
#define BOX_H     76u

typedef struct { int32_t tv, av, sv, dev; int awake; } expo_t;

static const char NOT_M[] = "set the mode dial to M, the lens to A";
static const char *why;       /* the series is over, and the reason */
static int quit, exposing, was_on, raw_prev = 1, dial = 1;   /* dial: the turn that makes the shutter faster */
static uint32_t *fb, gui_fb, frames, taken;
static int taken_over;
static char line[3][52];

/* The launcher is open, or the owner's finger is on the shutter: gui_paused() stops the shutter's tasks for a moment and
 * waits for the key to come up, so asking then would swallow the owner's picture. */
static int others_turn(void) {
    return api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR) || gui_paused(api);
}

/* The text over the status screen: a copy of the GUI's picture with our box in it, shown in its place on OSD1. The GUI's
 * own memory is only read; when it shows its next picture ours is gone, and the next call copies that one. */
static void hud(int on) {
    static char seen[3][52];
    uint32_t w, h, pitch, sa = api->osd_get_fb(&w, &h, &pitch);
    int same = 1;
    if (gui_mode_id() != MODE_STATUS) return;
    if (sa != (uint32_t)fb) {
        if (!on || w != W || h != H || pitch != KPHB_LCD_PITCH || !ram_ptr_ok(sa) || !(R(LCD_OSD1 + O_AREN) & 1u) || others_turn()) return;
        for (uint32_t i = 0; i < W * H; i++) fb[i] = ((const volatile uint32_t *)sa)[i];
        same = 0;
    } else if (!on) {
        api->osd_set_fb(gui_fb, W, H, KPHB_LCD_PITCH);
        return;
    }
    for (uint32_t i = 0; i < sizeof(line); i++) {
        if (seen[0][i] != line[0][i]) same = 0;
        seen[0][i] = line[0][i];
    }
    if (same) return;
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0xFF101420u);
    box(fb, BOX_X, BOX_Y, BOX_W, 2u, 0xFFFF9040u);
    for (uint32_t i = 0; i < 3u; i++) text1(fb, BOX_X + 6u, BOX_Y + 8u + i * 22u, line[i], i ? 0xFFF0F0F0u : 0xFF60E878u);
    api->dcache_clean(fb, W * H * 4u);
    if (sa != (uint32_t)fb && api->osd_get_fb(0, 0, 0) == sa) {   /* not when the GUI went on meanwhile */
        gui_fb = sa;
        taken_over = 1;
        api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
    }
}

static void hud_end(void) {
    /* opened over our picture, the launcher puts it back when it closes: not before that may it go */
    while (taken_over && others_turn()) api->sleep_ms(50);
    if (api->osd_get_fb(0, 0, 0) == (uint32_t)fb) api->osd_set_fb(gui_fb, W, H, KPHB_LCD_PITCH);
    api->sleep_ms(100);
    api->free(fb);
}

static int raw_pressed(void) {
    int raw = api->key_is_down(KPHB_KEY_RAW) && !api->key_is_down(KPHB_KEY_GREEN), hit = raw && !raw_prev;
    raw_prev = raw;
    return hit;
}

static void stay_on(void) {
    static uint32_t last;
    uint32_t now = api->ticks_ms(), svc = *(const volatile uint32_t *)FW_APO_SERVICE;
    if (now - last < 5000u || !ram_ptr_ok(svc) || *(const volatile uint32_t *)svc != FW_VT_APO) return;
    last = now;
    ((void (*)(uint32_t))FW_APO_RESTART)(svc);
}

/* A press or the power switch is remembered: a key sequence or an exposure step ends first. */
static void nap(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10u) {
        if (raw_pressed() || api->stop_requested() || (was_on && !api->key_is_down(KPHB_KEY_MAIN))) quit = 1;
        if (gui_mode_id() == MODE_EXPOSING) exposing = 1;
        api->sleep_ms(10);
    }
    stay_on();
}

static const uint8_t *cam_info(uint32_t slot, uint32_t vt, uint32_t bufs_off) {
    return *(const volatile uint32_t *)FW_CAM_INFO_REG == FW_CAM_INFO_VT ? info_svc_buf(FW_CAM_INFO_REG, slot, vt, bufs_off) : 0;
}

static int read_expo(expo_t *e) {
    const uint8_t *md = cam_info(0x10u, FW_VT_MODE, 0xCu), *ae = cam_info(0x14u, FW_VT_AE, 0xCu);
    if (!md || !ae || md[0] != PROGRAM_M) { why = NOT_M; return 0; }
    e->tv = ae[0x10], e->av = ae[0x11], e->sv = ae[0x12];
    e->dev = ae[0x16];             /* the exposure against the meter: 64 = as metered, 8 per EV, higher = darker */
    e->awake = ae[0x23] & 0x10;    /* else dev is an old one */
    return 1;
}

static void half_press(uint32_t ms) {
    key_emu(KPHB_KEY_SWS, 0u);
    nap(ms);
    key_emu(KPHB_KEY_SWS, 1u);
    nap(50);
    key_emu(KPHB_KEY_SWS, 0xFFu);
}

/* The exposure and the light (EV at ISO 100, code << 16): the mean of 5 readings. */
static int meter(expo_t *e, int32_t *light) {
    int32_t sum = 0;
    for (int i = 0; ; i++) {
        if (!read_expo(e)) return 0;
        if (e->awake) break;
        if (i == 3) { why = "the meter does not wake up"; return 0; }
        half_press(300);
        nap(300);
    }
    for (int i = 0; i < 5; i++) {
        if (i) nap(60);
        if (!read_expo(e)) return 0;
        sum += e->tv + e->av - e->sv - 104 - (e->dev - 64);
    }
    *light = sum * 65536 / 5;
    return 1;
}

/* One click of the shutter by the front dial, read back; which way it turns is learnt here. 1 moved, 0 the camera has no
 * further step there, -1 failed. */
static int click(expo_t *e, int dir) {
    const int32_t from = e->tv;
    for (int i = 0, idle = 0; i < 6; i++) {
        const expo_t was = *e;
        const int turn = dir * dial;
        key_emu(KEY_FRONT_DIAL, (uint32_t)turn & 0xFFu);
        for (uint32_t t = 0; t < 1200u && e->tv == was.tv && e->av == was.av; t += 50u) {
            nap(50);
            if (!read_expo(e)) return -1;
        }
        if (e->av != was.av) {
            key_emu(KEY_FRONT_DIAL, (uint32_t)-turn & 0xFFu);
            why = "the front dial must turn the shutter in M";
            return -1;
        }
        if (e->tv == was.tv) {
            if (++idle == 2) return 0;   /* once may be a dropped click */
        } else if ((e->tv > was.tv) != (dir > 0)) {
            dial = -dial;
        } else if ((e->tv - from) * dir > 0) {
            return 1;
        }
    }
    why = "the front dial does not turn the shutter";
    return -1;
}

static int set_iso(expo_t *e, int32_t sv) {
    setting_set(SET_ISO, (uint32_t)sv, *(const volatile uint32_t *)FW_USER_MODE);
    for (uint32_t t = 0; t < 1500u; t += 50u) {
        nap(50);
        if (!read_expo(e)) return 0;
        if (e->sv == sv) return 1;
    }
    why = "the camera does not take the ISO";
    return 0;
}

/* The status screen, and nobody else's turn: not a menu, a picture on the LCD or the launcher. */
static int wait_status(uint32_t ms) {
    for (uint32_t t = 0, review = 0; t < ms && !quit; t += 50u) {
        uint32_t mode = gui_mode_id();
        if (mode == MODE_STATUS && !others_turn()) return 1;
        if (mode == MODE_REVIEW && ++review == 40u) half_press(150);   /* a long Instant Review */
        nap(50);
    }
    return 0;
}

/* ReleaseCheckService drops a full press while one of these is not ready (docs/kp-shots.md "Shutter readiness"). */
static int can_release(void) {
    const uint8_t *st = cam_info(8u, FW_VT_STATE, 4u);
    uint32_t rel = *(const volatile uint32_t *)FW_REL_SERVICE;
    if (!st || !ram_ptr_ok(rel) || *(const volatile uint32_t *)rel != FW_VT_RELEASE) return 0;
    const volatile uint8_t *r = (const volatile uint8_t *)(rel + 0x38u);
    return (st[0] & 0x80u) && !(st[2] & 0x40u) && !(st[4] & 0x80u) && r[1] && r[2] && r[3] && (!r[0] || r[4]);
}

/* One picture; 1 = the camera exposed. It may still be busy with it. */
static int take(void) {
    key_emu(KPHB_KEY_SWS, 0u);
    for (uint32_t t = 0; t < 3500u && !can_release() && !quit; t += 50u) nap(50);
    exposing = 0;
    if (quit || !can_release()) {
        half_press(50);   /* only to let the key go */
        return 0;
    }
    shoot(50u, nap);
    for (uint32_t t = 0; t < 1500u && !exposing; t += 50u) nap(50);
    return exposing;
}

/* What Studio's job refuses too, and MF: with AF a frame would wait for focus, and be lost in the dark. */
static int check(uint32_t every_s, uint32_t shutter_ms, uint32_t iso_max, expo_t *e) {
    uint32_t app = LENS_U32(FW_GUI_APP), helper = app ? LENS_U32(app + 0xA0u) : 0u;
    if (gui_mode_id() != MODE_STATUS || !helper) why = "needs the status screen";
    else if (shutter_ms > (every_s - RAMP_GAP_S) * 1000u) why = "shutter_max_ms: at least 4 s shorter than every_s";
    else if (setting_read(SET_DRIVE)) why = "set the drive mode to Single";
    else if (((int (*)(uint32_t))FW_AF_MODE)(helper)) why = "set the focus to MF";
    else if (read_expo(e) && (iso_max > 100u || e->sv > RAMP_ISO_100) && !setting_read(SET_ISO_STEPS))
        why = "set Sensitivity Steps to As EV Steps";   /* else the pictures are taken at whole EV: jumps of 1 EV */
    return !why;
}

static void say_count(void) {
    char *p = put_s(line[0], "TIME-LAPSE  ");
    p = put_u(p, taken);
    p = put_s(p, " of ");
    put_u(p, frames);
}

static void say_light(const ramp_t *r, int limit) {
    int32_t ev10 = (r->light - r->first) / 52429;   /* 8 codes << 16 per EV */
    char *p = put_s(line[1], ev10 < 0 ? "light -" : "light +");
    uint32_t v = (uint32_t)(ev10 < 0 ? -ev10 : ev10), whole = v / 10u;
    p = put_u(p, whole);
    p = put_s(p, ".");
    p = put_u(p, v - whole * 10u);
    int way = ramp_trend(r);
    p = put_s(p, way > 0 ? " EV, rising" : way < 0 ? " EV, falling" : " EV, steady");
    if (limit) put_s(p, ", at the limit");
}

/* After a picture: meters the light, changes the exposure by at most one step. */
static void follow(ramp_t *r, expo_t *e) {
    int32_t light, sv = 0;
    if (!wait_status(20000u)) {
        if (!quit) why = "the status screen is gone";
        return;
    }
    if (!meter(e, &light)) return;
    int step = ramp_next(r, e->tv, e->sv, light, &sv);
    if (step == RAMP_ISO) set_iso(e, sv);
    else if (step == RAMP_SLOWER || step == RAMP_FASTER) {
        if (click(e, step == RAMP_FASTER ? 1 : -1) == 0) step = RAMP_LIMIT;
    }
    say_light(r, step == RAMP_LIMIT);
    api->printf("[TIMELAPS] %s: next tv=%u sv=%u\n", line[1], (uint32_t)e->tv, (uint32_t)e->sv);
}

static void series(void) {
    static char buf[512];
    static ramp_t r;
    expo_t e;
    int32_t light;
    read_file("C:\\KPHB\\TIMELAPS.INI", buf, sizeof(buf));
    const uint32_t every_s = (uint32_t)ini(buf, "every_s", 5, 3600, 10), iso_max = (uint32_t)ini(buf, "iso_max", 100, 819200, 3200);
    uint32_t shutter_ms = (uint32_t)ini(buf, "shutter_max_ms", 0, 30000, 0), missed = 0;
    if (!shutter_ms) shutter_ms = every_s >= 30u + RAMP_GAP_S ? 30000u : (every_s - RAMP_GAP_S) * 1000u;
    frames = (uint32_t)ini(buf, "frames", 1, 9999, 300);
    taken = 0;
    why = 0;
    quit = 0;
    was_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    if (!check(every_s, shutter_ms, iso_max, &e)) return;
    api->printf("[TIMELAPS] start every=%u frames=%u shutter_max=%u ms iso_max=%u\n", every_s, frames, shutter_ms, iso_max);
    say_count();
    put_s(line[1], "checking the meter and the front dial");
    line[2][0] = 0;
    hud(1);
    /* one click there and back, away from the end of the range: a wrong setup must fail now, not at dusk */
    if (!meter(&e, &light)) return;
    const int32_t tv = e.tv, dir = tv > RAMP_TV_1S ? -1 : 1;
    int moved = click(&e, dir);
    if (moved > 0 && click(&e, -dir) >= 0 && e.tv != tv) why = "the front dial does not turn the shutter";
    ramp_init(&r, every_s, shutter_ms * 1000u, iso_max, setting_read(SET_EV_STEPS) == 1u ? 3 : 2);
    line[1][0] = 0;
    uint32_t due = api->ticks_ms();
    while (!why) {
        int32_t left = (int32_t)(due - api->ticks_ms());
        if (left > 0 && !quit) {
            put_s(put_u(put_s(line[2], "next picture in "), ((uint32_t)left + 999u) / 1000u), " s   RAW: stop");
            hud(1);
            nap(left < 100 ? (uint32_t)left : 100u);
            continue;
        }
        if (!wait_status(60000u)) { if (!quit) why = "the status screen is gone"; }   /* a menu may be open for a minute */
        if (quit) why = "stopped";
        if (why) break;
        put_s(line[2], "picture   RAW: stop");
        hud(1);
        uint32_t now = api->ticks_ms();
        if ((int32_t)(now - due) > 1000) due = now;   /* late: the rest moves too, no burst to catch up */
        if (!take()) {
            if (!quit && ++missed == 3u) why = "no picture (card full?)";
            continue;
        }
        missed = 0;
        due += every_s * 1000u;
        taken++;
        say_count();
        api->printf("[TIMELAPS] picture %u/%u\n", taken, frames);
        if (taken == frames) why = "done";
        /* the exposure, then as long again for the dark frame, then the file */
        uint32_t busy = (uint32_t)ramp_pow(RAMP_TV_1S - e.tv) / 1000u * 2u + 20000u;
        if (!wait_status(busy) && !quit && !why) why = "the camera does not come back";
        if (!why && !quit) follow(&r, &e);
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    api->printf("[TIMELAPS] running\n");
    put_s(line[0], "TIME-LAPSE  ready");
    put_s(line[1], "M, MF, status screen; KPHB/TIMELAPS.INI");
    put_s(line[2], "RAW: start");
    uint32_t said = api->ticks_ms();
    while (!api->stop_requested()) {
        if (raw_pressed() && !others_turn()) {
            series();
            api->printf("[TIMELAPS] over: %s, %u of %u\n", why, taken, frames);
            put_s(line[1], why);
            put_s(line[2], "RAW: start");
            said = api->ticks_ms();
        }
        hud(api->ticks_ms() - said < 15000u);
        api->sleep_ms(50);
    }
    hud_end();
    api->printf("[TIMELAPS] stopped\n");
}
