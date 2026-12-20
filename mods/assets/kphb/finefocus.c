/*
 * Fine Focus / Astro Focus Stepper (backported from Pentax K-3 Mark III v2.20 /
 * K-1 Mark II v2.51 Astrophoto Assist `Remote Control Focus Fine Adjustment`).
 *
 * Interactive KPHB app launched from the Launcher Apps tab.
 * Uses KP's built-in micromotion focus engine (`FUN_405cf6f0`, called by
 * `LiveViewUiState::ExecuteMicromotionFocus` @ 0x406cd990) with automatic lens backlash
 * compensation to step focus in fine calibrated increments (10..250 milli-K units).
 *
 * Controls:
 *   UP/DOWN  choose step size (10 / 25 / 50 / 100 / 250)
 *   LEFT     nudge focus NEAR (-step)
 *   RIGHT    nudge focus FAR  (+step)
 *   OK       return to ZERO (undo net displacement)
 *   ERASE/MENU exit back to launcher
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kpx_theme.h"
#include "font8x16.h"

#define W KPHB_LCD_W
#define H KPHB_LCD_H

/* the launcher's theme (kpx_theme.h, KPHB\THEME.CFG), read at start */
#define C_BG   (kpx_pal->bg)
#define C_BAR  (kpx_pal->line)
#define C_SEL  (kpx_pal->hi)
#define C_TEXT (kpx_pal->text)
#define C_DIM  (kpx_pal->dim)
#define C_OK   (kpx_pal->ok)
#define C_WARN (kpx_accent)
#define C_DARK (kpx_pal->bg)
#define C_ROW  (kpx_pal->line)    /* an unselected box */
#define C_OFF  (kpx_pal->muted)   /* an empty bar */

/* Verified fw 1.31 ContrastAfService micromotion focus API (docs/af.md) */
#define FW_CAF_FACTORY     0x405728ACu  /* void *ContrastAfServiceFactory::Instance(void) -> *(+4)=caf */
#define FW_CAF_MICROMOTION 0x405CF6F0u  /* int ContrastAfService::MicromotionFocus(caf, int step) */

static const int32_t STEPS[] = {10, 25, 50, 100, 250};
#define N_STEPS ((int)(sizeof(STEPS) / sizeof(STEPS[0])))

static const kphb_api_t *api;
static uint32_t *fb;
static char status[64];

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h && j < (int)H; j++)
        for (int i = x; i < x + w && i < (int)W; i++) fb[j * (int)W + i] = c;
}

static int text(int x, int y, const char *s, uint32_t c, int sc) {
    for (; *s && x + 8 * sc <= (int)W; s++, x += 8 * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (int r = 0; r < 16; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80u >> b)) fill(x + b * sc, y + r * sc, sc, sc, c);
    }
    return x;
}

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_i(char *p, int32_t v) {
    if (v < 0) { *p++ = '-'; v = -v; }
    char tmp[12]; int n = 0;
    uint32_t u = (uint32_t)v;
    do { tmp[n++] = (char)('0' + u % 10u); u /= 10u; } while (u);
    while (n) *p++ = tmp[--n];
    *p = 0; return p;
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

static void draw(int step_idx, int32_t net_pos, uint32_t moves) {
    fill(0, 0, W, H, C_BG);
    fill(0, 0, W, 48, C_BAR);
    text(16, 8, "Fine Focus (Astro Assist)", C_TEXT, 2);

    char line[64], *p;
    p = put_s(line, "Net offset: ");
    if (net_pos > 0) *p++ = '+';
    p = put_i(p, net_pos);
    put_s(p, " mK");
    text(24, 72, line, C_OK, 2);

    p = put_s(line, "Moves: ");
    put_i(p, (int32_t)moves);
    text(460, 72, line, C_DIM, 2);

    text(24, 132, "Step size (milli-K, auto-backlash):", C_DIM, 2);
    for (int i = 0; i < N_STEPS; i++) {
        int x = 24 + i * 134;
        int y = 176;
        uint32_t bg = i == step_idx ? C_SEL : C_ROW;
        uint32_t fg = i == step_idx ? C_DARK : C_TEXT;
        fill(x, y, 122, 44, bg);
        put_i(line, STEPS[i]);
        text(x + 28, y + 6, line, fg, 2);
    }

    text(24, 260, "< LEFT: NEAR (-)      RIGHT: FAR (+) >", C_WARN, 2);
    text(24, 310, "OK: Return to 0       ERASE: Back", C_TEXT, 2);

    text(24, H - 56, status, C_OK, 1);
    text(24, H - 32, "UP/DOWN step size  LEFT/RIGHT micro-step focus  OK zero  ERASE back", C_DIM, 1);
    api->dcache_clean(fb, W * H * 4u);
    api->osd_set_fb((uint32_t)fb, W, H, KPHB_LCD_PITCH);
}

static void wait_release(void) {
    static const uint8_t keys[] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT,
                                   KPHB_KEY_OK, KPHB_KEY_ERASE, KPHB_KEY_MENU};
    for (int t = 0; t < 150; t++) {
        int any = 0;
        for (uint32_t i = 0; i < sizeof(keys); i++)
            if (api->key_is_down(keys[i])) any = 1;
        if (!any) break;
        api->sleep_ms(20);
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    kpx_theme_load(api);
    fb = (uint32_t *)api->alloc(W * H * 4u);
    if (!fb) api->exit_task();
    uint32_t ow, oh, op, ofb = api->osd_get_fb(&ow, &oh, &op);

    int step_idx = 1; /* default 25 */
    int32_t net_pos = 0;
    uint32_t moves = 0;
    put_s(status, "Ready (K-3 III / K-1 II Micromotion Focus)");
    api->printf("[FINEFOCUS] open\n");
    draw(step_idx, net_pos, moves);
    wait_release();

    static const uint8_t nav[5] = {KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK};
    uint8_t prev[5] = {1, 1, 1, 1, 1};
    for (;;) {
        if (api->key_is_down(KPHB_KEY_ERASE) || api->key_is_down(KPHB_KEY_MENU)) break;
        int dirty = 0;
        for (int k = 0; k < 5; k++) {
            uint8_t d = (uint8_t)api->key_is_down(nav[k]);
            if (d && !prev[k]) {
                dirty = 1;
                if (k == 0 && step_idx > 0) step_idx--;
                else if (k == 1 && step_idx + 1 < N_STEPS) step_idx++;
                else if (k == 2 || k == 3 || (k == 4 && net_pos != 0)) {
                    int32_t delta = (k == 2) ? -STEPS[step_idx] : (k == 3 ? STEPS[step_idx] : -net_pos);
                    int rc = drive_focus_step(delta);
                    if (rc >= 0) {
                        net_pos += delta;
                        moves++;
                    }
                    char *p = put_s(status, "Drive ");
                    if (delta > 0) *p++ = '+';
                    p = put_i(p, delta);
                    p = put_s(p, " -> rc=");
                    put_i(p, rc);
                    api->printf("[FINEFOCUS] step=%d rc=%d net=%d\n", delta, rc, net_pos);
                }
            }
            prev[k] = d;
        }
        if (dirty) draw(step_idx, net_pos, moves);
        api->sleep_ms(15);
    }

    api->osd_set_fb(ofb, ow, oh, op);
    wait_release();
    api->free(fb);
    api->printf("[FINEFOCUS] close\n");
    api->exit_task();
}
