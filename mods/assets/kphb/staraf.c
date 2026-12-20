/*
 * Star AF Auto-Focus Sweep (backported from Pentax K-3 Mark III v2.20 /
 * K-1 Mark II v2.51 Astrophoto Assist `SAF_*` / `AstroCalcFwhm`).
 *
 * Background Live View KPHB app (bg=1), started/stopped from the Launcher Apps tab.
 * While in Live View, displays live star FWHM on OSD0. Pressing the RAW/Fx1 button
 * executes a unidirectional 5-point V-curve focus sweep via KP's built-in
 * ContrastAfService::MicromotionFocus (FUN_405cf6f0, auto-backlash compensated),
 * measures 2D star FWHM at each offset (-100, -50, 0, +50, +100 mK), computes
 * parabolic sub-step optimal focus, and drives the lens directly to peak sharpness.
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

#define ROI_X0 240u
#define ROI_Y0 120u
#define ROI_W  240u
#define ROI_H  240u
#define STAR_RAD 12

#define FW_CAF_FACTORY     0x405728ACu
#define FW_CAF_MICROMOTION 0x405CF6F0u

/* HUD overlay box (top-left of OSD0) */
#define BOX_X 16u
#define BOX_Y 40u
#define BOX_W 276u
#define BOX_H 176u

#define SWEEP_HALF 100
#define SWEEP_STEP 50
#define SWEEP_N    5

typedef struct {
    int locked;
    uint32_t px, py;
    uint32_t peak, bg;
    uint32_t fwhm10;
} star_res_t;

typedef struct {
    int32_t off;
    uint32_t fwhm10;
    uint32_t peak;
    uint32_t bg;
    int locked;
} sample_t;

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

static void measure_star(star_res_t *res) {
    res->locked = 0; res->px = 0; res->py = 0; res->peak = 0; res->bg = 0; res->fwhm10 = 999u;
    const uint8_t *yplane = (const uint8_t *)R(LCD_MAIN + M_YSA0);
    if ((uint32_t)yplane < 0x40000000u) return;

    uint32_t bg_sum = 0, bg_cnt = 0;
    for (uint32_t x = ROI_X0; x < ROI_X0 + ROI_W; x += 4u) {
        bg_sum += yplane[ROI_Y0 * Y_PITCH + x] + yplane[(ROI_Y0 + ROI_H - 1u) * Y_PITCH + x];
        bg_cnt += 2u;
    }
    for (uint32_t y = ROI_Y0; y < ROI_Y0 + ROI_H; y += 4u) {
        bg_sum += yplane[y * Y_PITCH + ROI_X0] + yplane[y * Y_PITCH + ROI_X0 + ROI_W - 1u];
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
    res->px = px; res->py = py; res->peak = peak; res->bg = bg;
    if (peak < bg + 20u) return;

    uint32_t lsum = 0, lcnt = 0;
    for (int d = -STAR_RAD; d <= STAR_RAD; d++) {
        lsum += yplane[(uint32_t)((int)py - STAR_RAD) * Y_PITCH + (uint32_t)((int)px + d)];
        lsum += yplane[(uint32_t)((int)py + STAR_RAD) * Y_PITCH + (uint32_t)((int)px + d)];
        lsum += yplane[(uint32_t)((int)py + d) * Y_PITCH + (uint32_t)((int)px - STAR_RAD)];
        lsum += yplane[(uint32_t)((int)py + d) * Y_PITCH + (uint32_t)((int)px + STAR_RAD)];
        lcnt += 4u;
    }
    uint32_t lbg = udiv(lsum, lcnt);
    res->bg = lbg;
    if (peak < lbg + 20u) return;

    uint32_t thr = lbg + ((peak - lbg) >> 1);
    uint32_t area = 0u;
    for (int dy = -STAR_RAD + 1; dy < STAR_RAD; dy++) {
        const uint8_t *row = yplane + (uint32_t)((int)py + dy) * Y_PITCH;
        for (int dx = -STAR_RAD + 1; dx < STAR_RAD; dx++) {
            if (row[(uint32_t)((int)px + dx)] >= thr) area++;
        }
    }
    if (area == 0u) area = 1u;
    uint32_t fwhm10 = isqrt32(udiv(area * 12732u + 50u, 100u));
    if (fwhm10 < 10u) fwhm10 = 10u;
    res->fwhm10 = fwhm10;
    res->locked = 1;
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

static void draw_hud(uint32_t *fb, const star_res_t *live, const char *state,
                     const sample_t *pts, int n_done, int best_idx, int32_t best_off) {
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, 0xB8101420u);
    box(fb, BOX_X, BOX_Y, BOX_W, 2u, 0xFF40B8FFu);
    text1(fb, BOX_X + 8u, BOX_Y + 6u, "STAR AF (Press RAW to sweep)", 0xFF40B8FFu);

    char line[40], *p;
    if (live->locked) {
        uint32_t w = udiv(live->fwhm10, 10u), d = live->fwhm10 - w * 10u;
        p = put_s(line, "LIVE FWHM: "); p = put_u(p, w); *p++ = '.'; p = put_u(p, d);
        p = put_s(p, "px  PK:"); put_u(p, live->peak);
        text1(fb, BOX_X + 8u, BOX_Y + 26u, line, 0xFF60E878u);
    } else {
        text1(fb, BOX_X + 8u, BOX_Y + 26u, "No star lock in ROI", 0xFFA0A8B0u);
    }
    text1(fb, BOX_X + 8u, BOX_Y + 46u, state, 0xFFF0D060u);

    /* Mini V-curve bar plot */
    uint32_t gx = BOX_X + 10u, gy = BOX_Y + 70u, gw = BOX_W - 20u, gh = 74u;
    box(fb, gx, gy, gw, gh, 0xC0080A10u);
    for (int i = 0; i < n_done; i++) {
        uint32_t bw = 36u;
        uint32_t bx = gx + 10u + (uint32_t)i * 50u;
        uint32_t fv = pts[i].locked ? pts[i].fwhm10 : 120u;
        if (fv > 130u) fv = 130u;
        uint32_t bh = udiv(fv * (gh - 8u), 130u);
        if (bh < 4u) bh = 4u;
        uint32_t col = (i == best_idx) ? 0xFF60E878u : 0xFF40A8F0u;
        box(fb, bx, gy + gh - bh - 2u, bw, bh, col);
    }

    if (best_idx >= 0) {
        p = put_s(line, "LOCKED best=");
        if (best_off > 0) *p++ = '+';
        p = put_i(p, best_off);
        put_s(p, " mK");
        text1(fb, BOX_X + 8u, BOX_Y + 152u, line, 0xFF60E878u);
    } else {
        text1(fb, BOX_X + 8u, BOX_Y + 152u, "Sweep: 5pt +/-100mK step 50", 0xFF90A0B0u);
    }
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

static void run_sweep(uint32_t *fb, sample_t *pts, int *out_done, int *out_best_idx, int32_t *out_best_off) {
    *out_done = 0;
    *out_best_idx = -1;
    *out_best_off = 0;
    star_res_t live;
    measure_star(&live);
    draw_hud(fb, &live, "Sweeping to -100 mK...", pts, 0, -1, 0);

    int32_t cur_off = 0;
    int32_t target = -SWEEP_HALF;
    drive_focus_step(target - cur_off);
    cur_off = target;

    for (int i = 0; i < SWEEP_N && !api->stop_requested() && in_liveview(); i++) {
        target = -SWEEP_HALF + i * SWEEP_STEP;
        if (target != cur_off) {
            drive_focus_step(target - cur_off);
            cur_off = target;
        }
        api->sleep_ms(300);

        star_res_t s1, s2;
        measure_star(&s1);
        api->sleep_ms(120);
        measure_star(&s2);

        pts[i].off = cur_off;
        if (s1.locked && s2.locked) {
            pts[i].locked = 1;
            pts[i].fwhm10 = (s1.fwhm10 + s2.fwhm10) >> 1;
            pts[i].peak = (s1.peak + s2.peak) >> 1;
            pts[i].bg = (s1.bg + s2.bg) >> 1;
        } else if (s1.locked || s2.locked) {
            const star_res_t *s = s1.locked ? &s1 : &s2;
            pts[i].locked = 1;
            pts[i].fwhm10 = s->fwhm10;
            pts[i].peak = s->peak;
            pts[i].bg = s->bg;
        } else {
            pts[i].locked = 0;
            pts[i].fwhm10 = 999u;
            pts[i].peak = s1.peak;
            pts[i].bg = s1.bg;
        }
        *out_done = i + 1;
        api->printf("[STARAF] pt=%d off=%d fwhm10=%u peak=%u locked=%d\n",
                    i, pts[i].off, pts[i].fwhm10, pts[i].peak, pts[i].locked);
        draw_hud(fb, s2.locked ? &s2 : &s1, "Sweeping V-curve...", pts, i + 1, -1, 0);
    }

    int best_i = -1;
    uint32_t best_f = 999u, best_c = 0u;
    for (int i = 0; i < *out_done; i++) {
        if (!pts[i].locked) continue;
        uint32_t contrast = pts[i].peak > pts[i].bg ? pts[i].peak - pts[i].bg : 0u;
        if (best_i < 0 || pts[i].fwhm10 < best_f ||
            (pts[i].fwhm10 == best_f && contrast > best_c)) {
            best_i = i;
            best_f = pts[i].fwhm10;
            best_c = contrast;
        }
    }

    int32_t best_off = 0;
    if (best_i >= 0) {
        best_off = pts[best_i].off;
        if (best_i > 0 && best_i + 1 < *out_done && pts[best_i - 1].locked && pts[best_i + 1].locked) {
            int32_t y0 = (int32_t)pts[best_i - 1].fwhm10;
            int32_t y1 = (int32_t)pts[best_i].fwhm10;
            int32_t y2 = (int32_t)pts[best_i + 1].fwhm10;
            int32_t denom = 2 * (y0 - 2 * y1 + y2);
            if (denom > 0) {
                int32_t sub = sdiv((y0 - y2) * SWEEP_STEP, denom);
                int32_t lim = SWEEP_STEP / 2;
                if (sub > lim) sub = lim;
                if (sub < -lim) sub = -lim;
                best_off += sub;
            }
        }
    }

    int32_t ret_delta = best_off - cur_off;
    int rc = drive_focus_step(ret_delta);
    *out_best_idx = best_i;
    *out_best_off = best_off;

    api->printf("[STARAF] sweep done n=%d best_idx=%d best_off=%d best_fwhm10=%u ret=%d rc=%d\n",
                *out_done, best_i, best_off, best_f, ret_delta, rc);
    measure_star(&live);
    draw_hud(fb, &live, best_i >= 0 ? "Focus LOCKED!" : "No star lock", pts, *out_done, best_i, best_off);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    uint32_t *fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);

    int mine = 0, n_done = 0, best_idx = -1;
    int32_t best_off = 0;
    sample_t pts[SWEEP_N];
    uint8_t prev_raw = 0;
    api->printf("[STARAF] running\n");
    while (!api->stop_requested()) {
        api->sleep_ms(80);
        if (!in_liveview()) {
            if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
            mine = 0;
            prev_raw = 0;
            continue;
        }
        if (!mine) {
            osd0_show(fb);
            mine = 1;
            api->printf("[STARAF] on OSD0\n");
        } else if (R(LCD_OSD0 + O_SA0) != (uint32_t)fb) {
            mine = 0;
            continue;
        } else if (!(R(LCD_OSD0 + O_AREN) & 1u) || (R(LCD_OSD0 + TRG) & 3u) != 3u) {
            osd0_show(fb);
        }

        uint8_t raw_now = (uint8_t)(!api->key_is_down(KPHB_KEY_GREEN) && api->key_is_down(KPHB_KEY_RAW) != 0u);   /* GREEN + RAW: the launcher */
        if (raw_now && !prev_raw) {
            run_sweep(fb, pts, &n_done, &best_idx, &best_off);
        } else {
            star_res_t live;
            measure_star(&live);
            draw_hud(fb, &live, best_idx >= 0 ? "Locked (RAW=re-sweep)" : "Ready (press RAW)", pts, n_done, best_idx, best_off);
        }
        prev_raw = raw_now;
    }
    if (mine && R(LCD_OSD0 + O_SA0) == (uint32_t)fb) R(LCD_OSD0 + O_AREN) = 0u;
    api->free(fb);
    api->printf("[STARAF] stopped\n");
}
