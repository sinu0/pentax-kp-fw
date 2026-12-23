/*
 * Motion shot: a picture whenever something moves in still live view. Background KPHB app (bg=1), started and stopped
 * from the launcher. Tripod; focus first, or use MF: the half press does not focus while the app is armed.
 *
 * RAW/Fx1 arms it (3 s to step back) and disarms it. The box in the picture says what it sees and what it waits for.
 * The picture is a grid of 24 x 16 cells. A cell has moved when its brightness leaves its slowly following average by
 * more than a limit, after the change of the whole picture is taken out (exposure steps, clouds, a lamp).
 *
 * C:\KPHB\MOTION.INI, all optional, read each time RAW arms the app:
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

#define GX 24u
#define GY 16u
#define N_CELLS (GX * GY)
#define CELL    30u        /* 720 / 24 = 480 / 16 */
#define LOOK_MS 40u
#define SHOT_MS 60000u     /* longest wait for live view after a picture */

#define BOX_X 16u
#define BOX_Y 372u
#define BOX_W 400u
#define BOX_H 60u

typedef struct { uint32_t limit, cells, shots, gap_ms, dry; } cfg_t;

static uint32_t *fb, *work;
static int mine, was_on, raw_prev = 1;
static char line[2][56];
static int32_t avg[N_CELLS];   /* the background, brightness x 16 */

static void hud(void) {
    static char seen[2][56];
    int was = mine, same = 1;
    if (!osd0_hold(fb, &mine)) return;
    for (uint32_t i = 0; i < sizeof(line); i++) {
        if (seen[0][i] != line[0][i]) same = 0;
        seen[0][i] = line[0][i];
    }
    if (same && was) return;
    box(work, 0, 0, BOX_W, BOX_H, 0xB8101420u);
    box(work, 0, 0, BOX_W, 2u, 0xFFFF9040u);
    text1(work, 8u, 8u, line[0], 0xFF60E878u);
    text1(work, 8u, 34u, line[1], 0xFFF0F0F0u);
    for (uint32_t y = 0; y < BOX_H; y++)
        for (uint32_t x = 0; x < BOX_W; x++) fb[(BOX_Y + y) * W + BOX_X + x] = work[y * W + x];
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

/* Cells that moved since the last looks; `learn`: only take the picture over as the background. */
static uint32_t look(uint32_t limit, int learn) {
    static int32_t diff[N_CELLS];
    const volatile uint8_t *y = (const volatile uint8_t *)R(LCD_MAIN + M_YSA0);
    int32_t all = 0;
    uint32_t moved = 0;
    if ((uint32_t)y < 0x40000000u) return 0;
    for (uint32_t c = 0, cy = 0; cy < GY; cy++) {
        for (uint32_t cx = 0; cx < GX; cx++, c++) {
            const volatile uint8_t *p = y + (cy * CELL + 2u) * Y_PITCH + cx * CELL + 2u;
            uint32_t sum = 0;   /* 5 x 5 points, 6 apart */
            for (uint32_t r = 0; r < 5u; r++, p += 6u * Y_PITCH) sum += p[0] + p[6] + p[12] + p[18] + p[24];
            int32_t v = (int32_t)(sum * 16u / 25u);
            if (learn) avg[c] = v;
            diff[c] = v - avg[c];
            all += diff[c];
        }
    }
    all /= (int32_t)N_CELLS;
    for (uint32_t c = 0; c < N_CELLS; c++) {
        int32_t d = diff[c] - all;
        if (d > (int32_t)limit || d < -(int32_t)limit) moved++;
        avg[c] += diff[c] / 8;   /* follows slow light in about 0.4 s; what stays put stops counting */
    }
    return moved;
}

static void load_config(cfg_t *c) {
    static const uint8_t LIMIT[9] = {64, 48, 36, 28, 20, 15, 11, 8, 5};   /* grey levels */
    static char buf[512];
    read_file("C:\\KPHB\\MOTION.INI", buf, sizeof(buf));
    c->limit = LIMIT[ini(buf, "sens", 1, 9, 5) - 1] * 16u;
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

static void say(const char *head, uint32_t n, uint32_t of, uint32_t cells) {
    char *p = put_s(put_s(line[0], "MOTION SHOT  "), head);
    if (!of) return;
    p = put_s(p, "  ");
    p = put_u(p, n);
    p = put_s(p, " of ");
    put_u(p, of);
    p = put_s(line[1], "moving cells ");
    p = put_u(p, cells);
    put_s(p, "   RAW: stop");
}

static const char *watch(void) {
    static cfg_t c;
    const char *why = "stopped";
    uint32_t taken = 0, settle = 0, peak = 0, t_hud = 0;
    load_config(&c);
    quit = 0;
    was_on = api->key_is_down(KPHB_KEY_MAIN) != 0u;
    if (!ready()) return "needs still live view";
    if (setting_read(SET_DRIVE) != 0u) return "set the drive mode to Single";
    uint32_t um = *(const volatile uint32_t *)FW_USER_MODE, af_button = setting_read(SET_AF_BUTTON);
    setting_set(SET_AF_BUTTON, AF_BUTTON_AF2, um);   /* the half press must not search focus: slow, and it moves the picture */
    api->printf("[MOTION] armed limit=%u cells=%u shots=%u gap=%u dry=%u\n", c.limit / 16u, c.cells, c.shots, c.gap_ms, c.dry);
    for (uint32_t s = 3; s && !quit; s--) {
        say("starts in", s, 3, 0);
        hud();
        nap(1000);
    }
    while (!quit) {
        if (!ready()) {   /* the menu, a hand-made picture: go on when live view is back */
            settle = 0;
            if (!wait_ready(SHOT_MS)) { if (!quit) why = "live view is gone"; break; }
        }
        uint32_t moved = look(c.limit, settle < 5u);
        if (settle < 5u) { settle++; nap(LOOK_MS); continue; }
        if (moved > peak) peak = moved;
        if (moved >= c.cells) {
            uint32_t t0 = api->ticks_ms();
            api->printf("[MOTION] moved=%u picture %u/%u\n", moved, taken + 1u, c.shots);
            say(c.dry ? "seen" : "picture", taken + 1u, c.shots, moved);
            hud();
            if (!c.dry && !shoot(60u, nap)) { why = "no picture (card full?)"; break; }
            api->printf("[MOTION] key sequence %u ms\n", api->ticks_ms() - t0);
            if (++taken >= c.shots) { why = "done"; break; }
            if (!c.dry && !wait_ready(SHOT_MS)) { if (!quit) why = "live view is gone"; break; }
            nap(c.gap_ms);
            settle = 0;
            peak = 0;
            continue;
        }
        if (++t_hud % 8u == 0u) {
            say(c.dry ? "counting" : "armed", taken, c.shots, peak);
            peak = 0;
        }
        hud();
        nap(LOOK_MS);
    }
    setting_set(SET_AF_BUTTON, af_button, um);
    api->printf("[MOTION] %s: %u pictures, AF button setting back to %u\n", why, taken, af_button);
    return why;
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
    api->printf("[MOTION] running\n");
    say("ready", 0, 0, 0);
    put_s(line[1], "RAW: arm (3 s to step back)");
    while (!api->stop_requested()) {
        if (raw_pressed() && !gui_paused(api)) {
            const char *why = watch();
            say(why, 0, 0, 0);
            put_s(line[1], "RAW: arm (3 s to step back)");
            api->printf("[MOTION] disarmed: %s\n", why);
        }
        hud();
        api->sleep_ms(50);
    }
    osd0_release(fb);
    api->free(fb);
    api->free(work);
    api->printf("[MOTION] stopped\n");
}
