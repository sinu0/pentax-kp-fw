/*
 * Fine focus and focus bracketing (stacking) in still live view. Background KPHB app (bg=1), started and stopped from
 * the launcher. The box in the picture shows what the keys do. AF lever on AF (on MF the motor is not coupled).
 *
 * RAW/Fx1 opens the focus keys; the camera's own keys rest meanwhile (the launcher's pause), the picture runs on:
 *   LEFT/RIGHT  one step back / forward (which one is nearer depends on the lens); UP/DOWN step size
 *   OK          back to where the lens was when the keys were opened
 *   INFO        cover the way from there to here with the stack, and go back; at the start: no range again
 *   RAW         start the stack from here;  ERASE/MENU close (also the power switch, and 60 s without a key)
 *   "sharp" compares the contrast of the middle of the picture with the best one seen since the keys were opened.
 * The stack: shot, one focus step, shot, ... then the lens goes back. RAW again, the power switch or leaving live view
 * stops it; the box says why. Merge the frames on a computer.
 *
 * C:\KPHB\FOCSTACK.INI, all optional, read again each time RAW opens the keys:
 *   shots=5        2..99 (a range set with INFO replaces it)
 *   step=0         0 = from the aperture (about 28 x f-number: 30 % overlap of the depth of field for a 20 um blur),
 *                  else 10..3000 (1/1000 of the lens's K value, about 1 um of focus shift at the sensor)
 *   reverse=0      1 = the other direction
 *   delay_ms=500   wait after each lens move, 100..10000 (vibration, flash recycling)
 *   return_zero=1  0 = leave the lens at the last frame
 *
 * The half press before each shot would focus again, so for the stack the AF button setting (0xbd) is "AF2" (half
 * press does not focus); the user's value comes back at the end, whatever ended it.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_lens.h"
#include "kphb_lvosd.h"

#define FW_KEY_EMULATE     0x40A57538u  /* int KeyEmulate(uint32_t id, uint32_t val): 0 down, 1 up, 0xFF hardware */
#define FW_SETTING_FACTORY 0x4105C808u  /* *(+4) = SettingDataService* */
#define FW_SETTING_GET     0x40731F34u  /* (svc, id, 0xff) */
#define FW_SETTING_SET     0x407305ECu  /* (svc, id, val, 0xff) */
#define SET_DRIVE          0x00u        /* 0 = Single */
#define SET_AF_BUTTON      0xBDu        /* still "AF Button": 1 = AF2 (FUN_4070e564) */
#define AF_BUTTON_AF2      1u
#define FW_CAM_INFO_REG    0x41049D84u  /* +0x14 = AeInformationService* */
#define FW_VT_AE           0x40E167B4u

#define MAX_SHOTS  99u
#define SHOT_MS    180000u  /* longest wait for live view after a shot: 30 s exposure, its dark frame, review */

#define BOX_X 16u
#define BOX_Y 330u
#define BOX_W 440u
#define BOX_H 84u
#define IDLE_MS    60000u   /* the focus keys close by themselves: the camera's auto power off waits meanwhile */

typedef struct {
    uint32_t shots, delay_ms, ret_zero, reverse;
    int32_t step;
} cfg_t;

static const kphb_api_t *api;
static uint32_t *fb, *work;   /* work: the box is composed here, so the screen never shows half of it */
static int mine, was_on, raw_up, quit;
static char line[3][64];
static int32_t range;   /* set with INFO; kept until the app stops */

static void key_emu(uint32_t id, uint32_t val) {
    ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)(id, val);
}

static uint32_t setting_svc(void) { return *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u); }
static uint32_t setting_get(uint32_t id) {
    return ((uint32_t (*)(uint32_t, uint32_t, uint32_t))FW_SETTING_GET)(setting_svc(), id, 0xFFu) & 0xFFu;
}
static void setting_set(uint32_t id, uint32_t v) {
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(setting_svc(), id, v, 0xFFu);
}

/* --- configuration --- */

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

/* 28 x f-number from the metered Av code (68 = f/1.0, 16 codes per doubling); f/8 when unknown */
static int32_t auto_step(void) {
    static const uint8_t T[16] = {28, 29, 31, 32, 33, 35, 36, 38, 40, 41, 43, 45, 47, 49, 51, 54};
    uint32_t svc = LENS_U32(FW_CAM_INFO_REG + 0x14u), av = 116u;
    if (svc && LENS_U32(svc) == FW_VT_AE) {   /* double buffer: agent.c info_svc_buf */
        uint32_t idx = LENS_U32(svc + 0x14u), buf = LENS_U32(svc + 0xCu + ((((idx & 0x8000u) ? ~idx : idx) & 1u) << 2));
        if (buf) av = LENS_U8(buf + 4u + 0x11u);
    }
    if (av < 68u || av > 172u) av = 116u;
    return (int32_t)T[(av - 68u) & 15u] << ((av - 68u) >> 4);
}

static void load_config(cfg_t *c) {
    static char buf[1024];
    read_file("C:\\KPHB\\FOCSTACK.INI", buf, sizeof(buf));
    c->shots = (uint32_t)ini(buf, "shots", 2, (int32_t)MAX_SHOTS, 5);
    c->step = ini(buf, "step", 10, 3000, 0);
    c->delay_ms = (uint32_t)ini(buf, "delay_ms", 100, 10000, 500);
    c->reverse = (uint32_t)ini(buf, "reverse", 0, 1, 0);
    c->ret_zero = (uint32_t)ini(buf, "return_zero", 0, 1, 1);
    if (!c->step) c->step = auto_step();
    if (range) {
        uint32_t way = (uint32_t)(range < 0 ? -range : range), n = udiv(way + (uint32_t)c->step - 1u, (uint32_t)c->step) + 1u;
        c->shots = n > MAX_SHOTS ? MAX_SHOTS : n;
        if (range < 0) c->step = -c->step;
    } else if (c->reverse) {
        c->step = -c->step;
    }
}

/* --- the box --- */

static void hud(void) {
    static char seen[3][64];
    int was = mine, same = 1;
    if (!osd0_hold(fb, &mine)) return;
    for (uint32_t i = 0; i < sizeof(line); i++) {
        if (seen[0][i] != line[0][i]) same = 0;
        seen[0][i] = line[0][i];
    }
    if (same && was) return;
    box(work, 0, 0, BOX_W, BOX_H, 0xB8101420u);
    box(work, 0, 0, BOX_W, 2u, 0xFF40B8FFu);
    text1(work, 8u, 8u, line[0], 0xFF60E878u);
    text1(work, 8u, 34u, line[1], 0xFFF0F0F0u);
    text1(work, 8u, 58u, line[2], 0xFFC0C8D0u);
    for (uint32_t y = 0; y < BOX_H; y++)
        for (uint32_t x = 0; x < BOX_W; x++) fb[(BOX_Y + y) * W + BOX_X + x] = work[y * W + x];
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

static char *put_plan(char *p, const cfg_t *c) {
    p = put_u(p, c->shots);
    p = put_s(p, range ? c->shots < MAX_SHOTS ? " shots over the range, step " : " shots (range cut), step " : " shots, step ");
    return put_i(p, c->step);
}

static void say_idle(const char *head) {
    static cfg_t c;
    load_config(&c);
    put_s(put_s(line[0], "FOCUS STACK  "), head);
    put_plan(line[1], &c);
    put_s(line[2], "RAW: focus keys");
}

/* --- the stack --- */

/* RAW pressed again (after its release), power switch off, app stopped from the launcher; stays set for the stack */
static int aborted(void) {
    int raw = api->key_is_down(KPHB_KEY_RAW) != 0u;
    if (!raw) raw_up = 1;
    if (api->stop_requested() || (raw_up && raw) || (was_on && !api->key_is_down(KPHB_KEY_MAIN))) quit = 1;
    return quit;
}

static void nap(uint32_t ms) {   /* inside a key sequence: a short RAW press is remembered, the sequence ends first */
    for (uint32_t t = 0; t < ms; t += 10u) {
        aborted();
        api->sleep_ms(10);
    }
}

static int pause_ms(uint32_t ms) {   /* 0 when aborted */
    for (uint32_t t = 0; t < ms; t += 50u) {
        if (aborted()) return 0;
        hud();
        api->sleep_ms(50);
    }
    return 1;
}

/* Live view back and idle, or the reason why not (LENS_*). `may_quit`: give up on an abort. */
static int wait_lv(uint32_t ms, int may_quit) {
    int rc = LENS_BUSY;
    for (uint32_t t = 0; t < ms; t += 50u) {
        uint32_t mode = gui_mode_id();
        rc = mode == 3u ? lens_ready() : LENS_NO_LV;
        if (rc == LENS_OK || rc == LENS_MF || mode == 1u) return rc;   /* 1: the live view lever was moved */
        if (aborted() && may_quit) return rc;
        hud();
        api->sleep_ms(50);
    }
    return rc;
}

/* Half press, full press; 1 when the camera left live view for the capture. */
static int shoot(void) {
    int taken = 0;
    key_emu(KPHB_KEY_SWS, 0u);
    nap(350);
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
    for (uint32_t t = 0; t < 1500u && !taken; t += 10u) {
        nap(10);
        taken = gui_mode_id() != 3u;
    }
    return taken;
}

/* Returns the lens position left (0 = back at the start). */
static int32_t run_stack(const char **why_out) {
    static cfg_t c;
    const char *why = "done";
    uint32_t taken = 0u;
    int32_t pos = 0;
    int rc = LENS_OK;
    load_config(&c);
    raw_up = quit = 0;
    was_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    api->printf("[FOCSTACK] start shots=%u step=%d range=%d delay=%u\n", c.shots, c.step, range, c.delay_ms);
    if ((rc = wait_lv(1000u, 1)) != LENS_OK) {
        why = lens_text(rc);
    } else if (setting_get(SET_DRIVE) != 0u) {
        why = "set the drive mode to Single";
    } else {
        uint32_t af_button = setting_get(SET_AF_BUTTON);
        setting_set(SET_AF_BUTTON, AF_BUTTON_AF2);
        for (uint32_t i = 0; i < c.shots; i++) {
            if (i) {
                if ((rc = lens_drive(c.step)) != LENS_OK) { why = lens_text(rc); break; }
                pos += c.step;
            }
            char *p = put_s(line[0], "FOCUS STACK  shot ");
            p = put_u(p, i + 1u);
            p = put_s(p, " of ");
            put_u(p, c.shots);
            put_plan(line[1], &c);
            put_s(line[2], "RAW: stop");
            if (!pause_ms(c.delay_ms)) { why = "stopped"; break; }
            api->printf("[FOCSTACK] shot %u/%u pos=%d\n", i + 1u, c.shots, pos);
            if (!shoot()) { why = "no shot (card full?)"; break; }
            taken++;
            if ((rc = wait_lv(SHOT_MS, 1)) != LENS_OK) { why = quit ? "stopped" : lens_text(rc); break; }
        }
        setting_set(SET_AF_BUTTON, af_button);
        api->printf("[FOCSTACK] AF button setting back to %u\n", af_button);
    }
    if (c.ret_zero && pos) {   /* also after a stop: the last shot may still be on its way to the card */
        put_s(line[2], "lens going back");
        rc = wait_lv(SHOT_MS, 0);
        if (rc == LENS_OK) rc = lens_move(-pos, &pos);
    }
    api->printf("[FOCSTACK] %s: shots=%u pos=%d rc=%d\n", why, taken, pos, rc);
    *why_out = why;
    return pos;
}

/* --- the focus keys --- */

/* contrast of the middle 240 x 160: sum of |luma steps| over 8 (noise), every other row */
static uint32_t sharpness(void) {
    const volatile uint8_t *y = (const volatile uint8_t *)R(LCD_MAIN + M_YSA0);
    uint32_t sum = 0;
    if ((uint32_t)y < 0x40000000u) return 0;
    for (uint32_t r = 160; r < 320; r += 2) {
        int last = y[r * Y_PITCH + 240u];
        for (uint32_t x = 242; x < 480; x += 2) {
            int v = y[r * Y_PITCH + x], d = v > last ? v - last : last - v;
            if (d > 8) sum += (uint32_t)d;
            last = v;
        }
    }
    return sum;   /* at most 80 x 119 x 255: x 100 fits 32 bits */
}

static const uint8_t KEYS[] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_INFO,
                               KPHB_KEY_RAW, KPHB_KEY_ERASE, KPHB_KEY_MENU};
#define N_KEYS sizeof(KEYS)

/* the camera must not see the end of our key presses when it runs again */
static void wait_release(void) {
    for (int t = 0, any = 1; t < 150 && any; t++) {
        any = 0;
        for (uint32_t i = 0; i < N_KEYS; i++)
            if (api->key_is_down(KEYS[i])) any = 1;
        api->sleep_ms(20);
    }
}

/* 1: start the stack. The camera is paused while this runs, and runs again when it returns. */
static int focus_keys(void) {
    static const int32_t STEPS[] = {25, 50, 100, 250, 500, 1000};
    static uint32_t step = 2;
    uint8_t prev[N_KEYS];
    int32_t pos = 0;
    uint32_t best = 1, pct = 100, idle = 0, start = 0;
    const char *note = "";
    static cfg_t c;
    int on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    int state = lens_ready();
    if (state != LENS_OK && state != LENS_BUSY) {
        say_idle(lens_text(state));
        api->printf("[FOCSTACK] %s\n", lens_text(state));
        return 0;
    }
    api->camera_pause(1);
    load_config(&c);
    api->printf("[FOCSTACK] focus keys\n");
    for (uint32_t k = 0; k < N_KEYS; k++) prev[k] = 1;
    for (uint32_t t = 0; idle < IDLE_MS && !start && !api->stop_requested(); t++, idle += 20u) {
        if (!in_liveview() || (on && !api->key_is_down(KPHB_KEY_MAIN))) break;
        int key = -1, menu = api->key_is_down(KPHB_KEY_GREEN);   /* GREEN+INFO: the launcher */
        for (uint32_t k = 0; k < N_KEYS; k++) {
            uint8_t d = api->key_is_down(KEYS[k]) != 0u;
            if (d && !prev[k]) key = (int)k;
            prev[k] = d;
        }
        if (key >= 0 && !menu) {
            menu = api->camera_pause(1) > 2;   /* the launcher is open above us: its keys */
            api->camera_pause(0);
        }
        if (key >= 0 && !menu) {
            int32_t way = 0;
            idle = 0;
            note = "";
            if (key >= 7) break;
            if (key == 0 && step > 0u) step--;
            if (key == 1 && step + 1u < sizeof(STEPS) / sizeof(STEPS[0])) step++;
            if (key == 2) way = -STEPS[step];
            if (key == 3) way = STEPS[step];
            if (key == 4 || key == 5) way = -pos;
            if (key == 5) {
                range = pos;
                load_config(&c);
                api->printf("[FOCSTACK] range %d: shots=%u step=%d\n", range, c.shots, c.step);
            }
            if (key == 6) start = 1;
            if (way) {
                int rc = lens_move(way, &pos);
                if (rc != LENS_OK) note = lens_text(rc);
                api->printf("[FOCSTACK] move %d rc=%d pos=%d\n", way, rc, pos);
            }
        }
        if (t % 8u == 0u) {
            uint32_t s = sharpness();
            if (s > best) best = s;
            for (pct = 0; (pct + 1u) * best <= s * 100u; pct++) {}
        }
        char *p = put_s(line[0], "FOCUS ");
        if (pos > 0) *p++ = '+';
        p = put_i(p, pos);
        p = put_s(p, "  step ");
        p = put_i(p, STEPS[step]);
        p = put_s(p, "  sharp ");
        p = put_u(p, pct);
        put_s(p, "%");
        put_s(line[1], *note ? note : "< > move  UP/DN step  OK start point  INFO set range");
        put_s(put_plan(put_s(line[2], "RAW: "), &c), "  ERASE: close");
        hud();
        api->sleep_ms(20);
    }
    wait_release();
    api->camera_pause(0);
    api->printf("[FOCSTACK] focus keys closed pos=%d\n", pos);
    return (int)start;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    fb = (uint32_t *)api->alloc(W * H * 4u);
    work = (uint32_t *)api->alloc(W * BOX_H * 4u);
    if (!fb || !work) {
        if (fb) api->free(fb);
        if (work) api->free(work);
        return;
    }
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    say_idle("ready");
    api->printf("[FOCSTACK] running: %s\n", line[1]);
    int prev = 1;
    while (!api->stop_requested()) {
        int raw = api->key_is_down(KPHB_KEY_RAW) && !api->key_is_down(KPHB_KEY_GREEN);
        if (raw && !prev && !gui_paused(api)) {
            const char *why = "ready";
            int32_t left = 0;
            if (focus_keys()) {
                left = run_stack(&why);
                say_idle(why);
            } else if (lens_ready() == LENS_OK) {
                say_idle("ready");
            }
            if (left) put_s(put_i(put_s(line[1], "the lens is "), left), " from the start");
            raw = 1;
        }
        prev = raw;
        hud();
        api->sleep_ms(50);
    }
    osd0_release(fb);
    api->free(fb);
    api->free(work);
    api->printf("[FOCSTACK] stopped\n");
}
