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
#include "font8x16.h"

#define LCD_MAIN  0x200C4000u
#define LCD_OSD0  0x200C6000u
#define R(a)      (*(volatile uint32_t *)(a))
#define TRG       0x100u
#define IDT       0x200u
#define TISIZE    0x204u
#define M_ISIZE   0x204u
#define M_YSA0    0x210u
#define M_YHGA    0x240u
#define O_ISIZE0  0x400u
#define O_SA0     0x440u
#define O_HGA0    0x4C0u
#define O_AREN    0x540u

#define W 720u
#define H 480u
#define Y_PITCH 0x780u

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

/* OSD0 HUD box (top-left) */
#define BOX_X 16u
#define BOX_Y 40u
#define BOX_W 300u
#define BOX_H 164u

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

static int in_liveview(void) {
    return (R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u &&
           R(LCD_MAIN + M_ISIZE) == ((H << 16) | W) && R(LCD_MAIN + M_YHGA) == Y_PITCH;
}

static void osd0_show(uint32_t *fb) {
    R(LCD_OSD0 + IDT) = 0u;
    R(LCD_OSD0 + TISIZE) = (H << 16) | W;
    R(LCD_OSD0 + O_ISIZE0) = (H << 16) | W;
    R(LCD_OSD0 + O_HGA0) = W * 4u;
    R(LCD_OSD0 + O_SA0) = (uint32_t)fb;
    R(LCD_OSD0 + O_AREN) = 1u;
    R(LCD_OSD0 + TRG) = 1u;
}

static uint32_t udiv(uint32_t n, uint32_t d) {
    if (!d) return 0u;
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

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

static void box(uint32_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = y; j < y + h && j < H; j++)
        for (uint32_t i = x; i < x + w && i < W; i++) fb[j * W + i] = c;
}

static void text1(uint32_t *fb, uint32_t x, uint32_t y, const char *s, uint32_t c) {
    for (; *s && x + 8u <= W; s++, x += 8u) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (uint32_t r = 0; r < 16u; r++)
            for (uint32_t b = 0; b < 8u; b++)
                if (g[r] & (0x80u >> b)) fb[(y + r) * W + (x + b)] = c;
    }
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_u(char *p, uint32_t v) {
    char tmp[12]; int n = 0;
    do { uint32_t q = udiv(v, 10u); tmp[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
}
static char *put_i(char *p, int32_t v) {
    if (v < 0) { *p++ = '-'; v = -v; }
    return put_u(p, (uint32_t)v);
}
static char *put_fixed1(char *p, int32_t v10) {
    if (v10 < 0) { *p++ = '-'; v10 = -v10; }
    uint32_t w = udiv((uint32_t)v10, 10u), d = (uint32_t)v10 - w * 10u;
    p = put_u(p, w); *p++ = '.'; return put_u(p, d);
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

static void draw_hud(uint32_t *fb, const centroid_t *star, const astro3_cal_t *cal, const char *msg) {
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0xB8101420u);
    box(fb, BOX_X, BOX_Y, BOX_W, 2u, 0xFF60D8FFu);
    text1(fb, BOX_X + 8u, BOX_Y + 6u, "ASTROTRACER T3 (No-GPS Optical)", 0xFF60D8FFu);

    char line[44], *p;
    if (star->locked) {
        p = put_s(line, "STAR xy=(");
        p = put_fixed1(p, sdiv(star->cx100, 10)); *p++ = ',';
        p = put_fixed1(p, sdiv(star->cy100, 10));
        p = put_s(p, ") pk="); put_u(p, star->peak);
        text1(fb, BOX_X + 8u, BOX_Y + 28u, line, 0xFF60E878u);
    } else {
        text1(fb, BOX_X + 8u, BOX_Y + 28u, "No star locked in ROI", 0xFFA0A8B0u);
    }
    text1(fb, BOX_X + 8u, BOX_Y + 50u, msg, 0xFFF0D060u);

    if (cal->calibrated) {
        p = put_s(line, "DRIFT px/s: ");
        p = put_fixed1(p, sdiv(cal->vx_px100s, 10)); *p++ = ',';
        put_fixed1(p, sdiv(cal->vy_px100s, 10));
        text1(fb, BOX_X + 8u, BOX_Y + 76u, line, 0xFFE0E8F0u);

        p = put_s(line, "SR vel um/s: ");
        p = put_fixed1(p, cal->vx_um10s); *p++ = ',';
        put_fixed1(p, cal->vy_um10s);
        text1(fb, BOX_X + 8u, BOX_Y + 98u, line, 0xFF80E0FFu);

        p = put_s(line, "MAX SAFE EXP: ");
        p = put_u(p, cal->max_exp_s);
        put_s(p, " s (saved CSV)");
        text1(fb, BOX_X + 8u, BOX_Y + 122u, line, 0xFF60E878u);
    } else {
        text1(fb, BOX_X + 8u, BOX_Y + 86u, "Press RAW in LV to calibrate", 0xFFD0D8E0u);
        text1(fb, BOX_X + 8u, BOX_Y + 108u, "3s optical star drift tracking", 0xFF90A0B0u);
    }
    text1(fb, BOX_X + 8u, BOX_Y + 144u, "Out: C:\\KPHB\\ASTRO3.CSV", 0xFF8090A0u);
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

static void run_calibration(uint32_t *fb, astro3_cal_t *cal) {
    centroid_t s0, s1;
    find_star_centroid(&s0);
    if (!s0.locked) {
        draw_hud(fb, &s0, cal, "Cal failed: no star lock");
        api->printf("[ASTRO3] cal failed: no star lock\n");
        return;
    }
    uint32_t t0 = api->ticks_ms();
    centroid_t last = s0;
    uint32_t last_t = t0;
    draw_hud(fb, &s0, cal, "Calibrating star drift (3s)...");
    api->printf("[ASTRO3] cal start xy=(%d,%d) t=%u\n", s0.cx100, s0.cy100, t0);

    while (!api->stop_requested() && in_liveview()) {
        api->sleep_ms(200);
        uint32_t now = api->ticks_ms();
        find_star_centroid(&s1);
        if (s1.locked) {
            last = s1;
            last_t = now;
        }
        draw_hud(fb, &last, cal, "Calibrating star drift (3s)...");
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
    draw_hud(fb, &last, cal, "CALIBRATED! (RAW=re-cal)");
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    int mine = 0;
    astro3_cal_t cal;
    cal.calibrated = 0;
    uint8_t prev_raw = 0;
    api->printf("[ASTRO3] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            prev_raw = 0;
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[ASTRO3] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);
        }

        uint8_t raw_now = (uint8_t)(!api->key_is_down(KPHB_KEY_GREEN) && api->key_is_down(KPHB_KEY_RAW) != 0u);   /* GREEN + RAW: the launcher */
        if (raw_now && !prev_raw) {
            run_calibration(fb, &cal);
        } else {
            centroid_t star;
            find_star_centroid(&star);
            draw_hud(fb, &star, &cal, cal.calibrated ? "TRACK READY (RAW=re-cal)" : "Ready (press RAW to cal)");
        }
        prev_raw = raw_now;
    }
    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    api->free(fb);
    api->printf("[ASTRO3] stopped\n");
}
