/*
 * Motion shot: a picture whenever something moves in still live view. Background KPHB app (bg=1), started and stopped
 * from the launcher. Tripod; focus first, or use MF: the half press does not focus while the app is armed.
 *
 * RAW/Fx1 arms it (3 s to step back) and disarms it. The box in the picture says what it sees and what it waits for.
 * The picture is a grid of 24 x 16 cells. A cell has moved when its brightness leaves its slowly following average by
 * more than a limit, after the change of the whole picture is taken out (exposure steps, clouds, a lamp).
 *
 * AF mode button: the settings (the launcher shows them, kphb_prefs.h). C:\KPHB\MOTION.INI, all optional, read each time RAW arms the app:
 *   sens=5        1..9, the limit for one cell: 9 sees the least change
 *   cells=4       1..200 cells must move at once: more ignores small things
 *   shots=20      1..999 pictures, then it disarms itself (shutter wear)
 *   gap_ms=1000   0..60000 between a picture and the next look
 *   dry=0         1 = count only, no pictures: for finding the values above
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_lvosd.h"

static const kphb_api_t *api;
#include "kphb_shoot.h"
#include "kphb_motion.h"

#define LOOK_MS 40u
#define HINT    "RAW: start  AF MODE: settings"
#define SHOT_MS 60000u     /* longest wait for live view after a picture */

typedef struct { uint32_t limit, cells, shots, gap_ms, dry; } cfg_t;

static uint32_t *fb;
static int mine, was_on, raw_prev = 1;
static uint32_t state = HUD_READY;
static char line[2][40];

static void hud(void) { hud_show(api, fb, &mine, state, line[0], line[1]); }

static void load_config(cfg_t *c) {
    static char buf[1024];
    read_file("C:\\KPHB\\MOTION.INI", buf, sizeof(buf));
    c->limit = MOTION_LIMIT[ini(buf, "sens", 1, 9, 5) - 1] * 16u;
    c->cells = (uint32_t)ini(buf, "cells", 1, 200, 4);
    c->shots = (uint32_t)ini(buf, "shots", 1, 999, 20);
    c->gap_ms = (uint32_t)ini(buf, "gap_ms", 0, 60000, 1000);
    c->dry = (uint32_t)ini(buf, "dry", 0, 1, 0);
}

static int raw_pressed(void) {
    int raw = api->key_is_down(KPHB_KEY_RAW) && !api->key_is_down(KPHB_KEY_GREEN), hit = raw && !raw_prev;
    raw_prev = raw;
    return hit;
}

static int quit;
static void nap(uint32_t ms) {   /* a press or the power switch is remembered, the key sequence ends first */
    for (uint32_t t = 0; t < ms; t += 10u) {
        if (raw_pressed() || api->stop_requested() || (was_on && !api->key_is_down(KPHB_KEY_MAIN))) quit = 1;
        api->sleep_ms(10);
    }
}

/* Still live view and nobody else's turn: not the launcher, a menu, a picture or a focus search. MF is fine. */
static int ready(void) {
    if (gui_mode_id() != 3u || !in_liveview() || gui_paused(api)) return 0;
    int rc = lens_ready();
    return rc == LENS_OK || rc == LENS_MF;
}

static int wait_ready(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !quit; t += 50u) {
        if (ready()) return 1;
        nap(50);
    }
    return 0;
}

/* n of `of` pictures; in the count-only mode the second line helps to find the size of the subject */
static void say(uint32_t st, const char *head, uint32_t n, uint32_t of, const char *second) {
    char *p = put_u(put_s(line[0], head), n);
    if (of) put_u(put_s(p, " of "), of);
    put_s(line[1], second);
    state = st;
}

static void say_idle(const char *why) {
    put_s(line[0], "Motion Shot");
    put_s(line[1], why);
    state = HUD_READY;
}

static const char *watch(void) {
    static cfg_t c;
    const char *why = "stopped";
    char cells[40];
    uint32_t taken = 0, settle = 0, peak = 0, t_hud = 0;
    load_config(&c);
    quit = 0;
    was_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    if (!ready()) return "needs still live view";
    if (setting_read(SET_DRIVE) != 0u) return "set the drive mode to Single";
    api->printf("[MOTION] armed limit=%u cells=%u shots=%u gap=%u dry=%u\n", c.limit / 16u, c.cells, c.shots, c.gap_ms, c.dry);
    for (uint32_t s = 3; s && !quit; s--) {
        say(HUD_ON, "Motion Shot starts in ", s, 0, "RAW: stop");
        hud();
        nap(1000);
    }
    while (!quit) {
        stay_on();
        if (!ready()) {   /* the menu, a hand-made picture: go on when live view is back */
            settle = 0;
            if (!wait_ready(SHOT_MS)) { if (!quit) why = "live view is gone"; break; }
        }
        uint32_t moved = look((const volatile uint8_t *)R(LCD_MAIN + M_YSA0), Y_PITCH, c.limit, settle < 5u);
        if (settle < 5u) { settle++; nap(LOOK_MS); continue; }
        if (moved > peak) peak = moved;
        if (moved >= c.cells) {
            uint32_t t0 = api->ticks_ms();
            api->printf("[MOTION] moved=%u picture %u/%u\n", moved, taken + 1u, c.shots);
            if (c.dry) put_s(put_u(put_s(cells, "fields that moved: "), moved), "");
            say(c.dry ? HUD_ON : HUD_REC, c.dry ? "Seen " : "Picture ", taken + 1u, c.shots, c.dry ? cells : "RAW: stop");
            hud();
            if (!c.dry && !shoot(60u, nap, 1)) { why = "no picture (card full?)"; break; }
            api->printf("[MOTION] key sequence %u ms\n", api->ticks_ms() - t0);
            if (++taken >= c.shots) { why = "done"; break; }
            if (!c.dry && !wait_ready(SHOT_MS)) { if (!quit) why = "live view is gone"; break; }
            nap(c.gap_ms);
            settle = 0;
            peak = 0;
            continue;
        }
        if (++t_hud % 8u == 0u) {
            if (c.dry) put_s(put_u(put_s(cells, "fields that move: "), peak), "");
            say(HUD_ON, c.dry ? "Counting  " : "Watching  ", taken, c.shots, c.dry ? cells : "RAW: stop");
            peak = 0;
        }
        hud();
        nap(LOOK_MS);
    }
    api->printf("[MOTION] %s: %u pictures\n", why, taken);
    return why;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);
    api->printf("[MOTION] running\n");
    say_idle(HINT);
    while (!api->stop_requested()) {
        if (raw_pressed() && !gui_paused(api)) {
            const char *why = watch();
            say_idle(why);
            api->printf("[MOTION] disarmed: %s\n", why);
        }
        hud();
        api->sleep_ms(50);
    }
    osd0_release(fb);
    api->free(fb);
    api->printf("[MOTION] stopped\n");
}
