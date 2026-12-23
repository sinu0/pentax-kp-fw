/*
 * Astrotracer Type 3 — GPS-less Optical Star Drift Calibration & SR Trajectory Planner
 * (backported from Pentax K-3 Mark III v1.41 / K-1 Mark II v2.20 `AstroTracerType3`).
 *
 * Background Live View KPHB app (bg=1), started/stopped from the Launcher Apps tab.
 * Works with ZERO O-GPS1 hardware:
 *   1. In Live View, locks onto the brightest star in the central ROI using intensity-weighted
 *      sub-pixel centroiding (0.01 px resolution, pure integer math).
 *   2. Pressing RAW/Fx1 runs a 3-second optical drift calibration (sampling centroid vs time),
 *      measuring apparent star drift (dx/dt, dy/dt) in 0.01 LV-px/s.
 *   3. Converts LV-pixel drift to physical APS-C sensor-plane SR velocity (um/s, using
 *      23.5mm/720px = 32.64 um/px H, 15.6mm/480px = 32.50 um/px V), computes safe max exposure
 *      within KP's +/-1500 um SR stroke, writes the 1 Hz SR trajectory table to
 *      C:\KPHB\ASTRO3.CSV, and shows live SR tracking targets on OSD0.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_lvosd.h"

/* Wide search ROI so moving stars stay inside during calibration */
#define ROI_X0 160u
#define ROI_Y0  80u
#define ROI_W  400u
#define ROI_H  320u
#define STAR_RAD 12

/* Sensor pitch per LV pixel in 0.01 um units: 23500/720 = 32.64 um, 15600/480 = 32.50 um */
#define UM100_PER_LVPX_X 3264
#define UM100_PER_LVPX_Y 3250
#define SR_STROKE_UM     1500u  /* +/-1.5 mm KP SR mechanical travel */
#define CAL_DURATION_MS  3000u

typedef struct {
    int locked;
    int32_t cx100;   /* sub-pixel X * 100 */
    int32_t cy100;   /* sub-pixel Y * 100 */
    uint32_t peak;
    uint32_t bg;
} centroid_t;

typedef struct {
    int calibrated;
    uint32_t dt_ms;
    int32_t dx100, dy100;         /* total pixel drift * 100 */
    int32_t vx_px100s, vy_px100s; /* velocity in 0.01 LV-px/s */
    int32_t vx_um10s, vy_um10s;   /* sensor-plane velocity in 0.1 um/s */
    uint32_t max_exp_s;
} astro3_cal_t;

static const kphb_api_t *api;

static int32_t sdiv(int32_t n, int32_t d) {
    if (!d) return 0;
    int neg = 0;
    uint32_t un = n < 0 ? (neg ^= 1, (uint32_t)(-n)) : (uint32_t)n;
    uint32_t ud = d < 0 ? (neg ^= 1, (uint32_t)(-d)) : (uint32_t)d;
    int32_t q = (int32_t)udiv(un, ud);
    return neg ? -q : q;
}

static uint32_t isqrt32(uint32_t x) {
    uint32_t op = x, res = 0u, one = 1u << 30;
    while (one > op) one >>= 2;
    while (one != 0u) {
        if (op >= res + one) { op -= res + one; res += one << 1; }
        res >>= 1;
        one >>= 2;
    }
    return res;
}

static void find_star_centroid(centroid_t *out) {
    out->locked = 0; out->cx100 = 0; out->cy100 = 0; out->peak = 0; out->bg = 0;
    const uint8_t *yplane = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    if ((uint32_t)yplane < 0x40000000u) return;

    uint32_t bg_sum = 0, bg_cnt = 0;
    for (uint32_t x = ROI_X0; x < ROI_X0 + ROI_W; x += 8u) {
        bg_sum += yplane[ROI_Y0 * Y_PITCH + x] + yplane[(ROI_Y0 + ROI_H - 1u) * Y_PITCH + x];
        bg_cnt += 2u;
    }
    uint32_t bg = udiv(bg_sum, bg_cnt);

    uint32_t peak = 0, px = ROI_X0 + ROI_W / 2u, py = ROI_Y0 + ROI_H / 2u;
    for (uint32_t y = ROI_Y0 + 16u; y < ROI_Y0 + ROI_H - 16u; y += 2u) {
        const uint8_t *row = yplane + y * Y_PITCH;
        for (uint32_t x = ROI_X0 + 16u; x < ROI_X0 + ROI_W - 16u; x += 2u) {
            uint32_t v = row[x];
            if (v > peak) { peak = v; px = x; py = y; }
        }
    }
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            uint32_t v = yplane[(uint32_t)((int)py + dy) * Y_PITCH + (uint32_t)((int)px + dx)];
            if (v > peak) { peak = v; px = (uint32_t)((int)px + dx); py = (uint32_t)((int)py + dy); }
        }
    }
    out->peak = peak; out->bg = bg;
    if (peak < bg + 24u) return;

    /* Intensity-weighted centroid in +/-STAR_RAD box above (bg + 12) */
    uint32_t thr = bg + 12u;
    int32_t sum_dx = 0, sum_dy = 0;
    uint32_t sum_w = 0u;
    for (int dy = -STAR_RAD; dy <= STAR_RAD; dy++) {
        const uint8_t *row = yplane + (uint32_t)((int)py + dy) * Y_PITCH;
        for (int dx = -STAR_RAD; dx <= STAR_RAD; dx++) {
            uint32_t v = row[(uint32_t)((int)px + dx)];
            if (v > thr) {
                uint32_t w = v - thr;
                sum_w += w;
                sum_dx += dx * (int32_t)w;
                sum_dy += dy * (int32_t)w;
            }
        }
    }
    if (sum_w == 0u) return;
    out->cx100 = (int32_t)(px * 100u) + sdiv(sum_dx * 100, (int32_t)sum_w);
    out->cy100 = (int32_t)(py * 100u) + sdiv(sum_dy * 100, (int32_t)sum_w);
    out->locked = 1;
}

static void write_csv(const astro3_cal_t *c) {
    static char csv[2048];
    char *p = put_s(csv, "# Astrotracer Type 3 Optical Calibration (GPS-less)\r\n");
    p = put_s(p, "# vx_um10s="); p = put_i(p, c->vx_um10s);
    p = put_s(p, " vy_um10s="); p = put_i(p, c->vy_um10s);
    p = put_s(p, " max_exp_s="); p = put_u(p, c->max_exp_s);
    p = put_s(p, "\r\nt_sec,sr_x_um,sr_y_um\r\n");
    uint32_t rows = c->max_exp_s < 30u ? c->max_exp_s : 30u;
    for (uint32_t t = 0u; t <= rows && (uint32_t)(p - csv) < sizeof(csv) - 48u; t++) {
        int32_t sx = sdiv(c->vx_um10s * (int32_t)t, 10);
        int32_t sy = sdiv(c->vy_um10s * (int32_t)t, 10);
        p = put_u(p, t); *p++ = ',';
        p = put_i(p, sx); *p++ = ',';
        p = put_i(p, sy); p = put_s(p, "\r\n");
    }
    uint32_t h = 0;
    api->file_delete("C:\\KPHB\\ASTRO3.CSV");
    if (api->file_open("C:\\KPHB\\ASTRO3.CSV", KPHB_O_CREATE, &h)) {
        api->file_write(h, csv, (uint32_t)(p - csv));
        api->file_close(h);
    }
}

static void draw_hud(uint32_t *fb, int *mine, const centroid_t *star, const astro3_cal_t *cal) {
    char a[40];
    put_s(put_u(put_s(a, "Longest shutter "), cal->max_exp_s), " s");
    if (cal->calibrated) hud_show(api, fb, mine, HUD_ON, a, "RAW: measure again");
    else if (star->locked) hud_show(api, fb, mine, HUD_READY, "AstroTracer T3", "RAW: measure for 3 s");
    else hud_show(api, fb, mine, HUD_READY, "No bright star", "Put one in the middle");
}

static void run_calibration(uint32_t *fb, int *mine, astro3_cal_t *cal) {
    centroid_t s0, s1;
    find_star_centroid(&s0);
    if (!s0.locked) {
        hud_show(api, fb, mine, HUD_READY, "No bright star", "Nothing was measured");
        api->printf("[ASTRO3] cal failed: no star lock\n");
        api->sleep_ms(1500);
        return;
    }
    uint32_t t0 = api->ticks_ms();
    centroid_t last = s0;
    uint32_t last_t = t0;
    hud_show(api, fb, mine, HUD_ON, "Measuring", "Do not touch the camera");
    api->printf("[ASTRO3] cal start xy=(%d,%d) t=%u\n", s0.cx100, s0.cy100, t0);

    while (!api->stop_requested() && in_liveview()) {
        api->sleep_ms(200);
        uint32_t now = api->ticks_ms();
        find_star_centroid(&s1);
        if (s1.locked) {
            last = s1;
            last_t = now;
        }
        if (now - t0 >= CAL_DURATION_MS) break;
    }

    uint32_t dt_ms = last_t > t0 ? (last_t - t0) : 1u;
    int32_t dx100 = last.cx100 - s0.cx100;
    int32_t dy100 = last.cy100 - s0.cy100;
    int32_t vx_px100s = sdiv(dx100 * 1000, (int32_t)dt_ms);
    int32_t vy_px100s = sdiv(dy100 * 1000, (int32_t)dt_ms);
    /* um10/s = (px100/s * um100_per_px) / 1000 */
    int32_t vx_um10s = sdiv(vx_px100s * UM100_PER_LVPX_X, 1000);
    int32_t vy_um10s = sdiv(vy_px100s * UM100_PER_LVPX_Y, 1000);

    uint32_t ax = (uint32_t)(vx_um10s < 0 ? -vx_um10s : vx_um10s);
    uint32_t ay = (uint32_t)(vy_um10s < 0 ? -vy_um10s : vy_um10s);
    uint32_t spd_um10s = isqrt32(ax * ax + ay * ay);
    uint32_t max_exp_s = spd_um10s > 0u ? udiv(SR_STROKE_UM * 10u, spd_um10s) : 300u;
    if (max_exp_s > 300u) max_exp_s = 300u;
    if (max_exp_s < 1u) max_exp_s = 1u;

    cal->calibrated = 1;
    cal->dt_ms = dt_ms;
    cal->dx100 = dx100;
    cal->dy100 = dy100;
    cal->vx_px100s = vx_px100s;
    cal->vy_px100s = vy_px100s;
    cal->vx_um10s = vx_um10s;
    cal->vy_um10s = vy_um10s;
    cal->max_exp_s = max_exp_s;
    write_csv(cal);
    api->printf("[ASTRO3] cal done dt_ms=%u dx100=%d dy100=%d vx_px100s=%d vy_px100s=%d vx_um10s=%d vy_um10s=%d max_s=%u\n",
                dt_ms, dx100, dy100, vx_px100s, vy_px100s, vx_um10s, vy_um10s, max_exp_s);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    int mine = 0, was = 0;
    astro3_cal_t cal;
    cal.calibrated = 0;
    uint8_t prev_raw = 0;
    api->printf("[ASTRO3] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        if (!osd0_hold(fb, &mine)) {
            prev_raw = 0;
            was = 0;
            continue;
        }
        if (!was) api->printf("[ASTRO3] on OSD0\n");
        was = 1;

        uint8_t raw_now = (uint8_t)(api->key_is_down(KPHB_KEY_RAW) != 0u);
        if (raw_now && !prev_raw) {
            run_calibration(fb, &mine, &cal);
        } else {
            centroid_t star;
            find_star_centroid(&star);
            draw_hud(fb, &mine, &star, &cal);
        }
        prev_raw = raw_now;
    }
    osd0_release(fb);
    api->free(fb);
    api->printf("[ASTRO3] stopped\n");
}
