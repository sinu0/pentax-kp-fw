/*
 * Live view (port of emu/soc/stubs/liveview.py): sensor VSYNC (0x2004002C enable / 0x20040030 status, GIC 65) every
 * 33.3 ms while live view runs, ColorProcess frame done (0x20061080 / 0x20061084, GIC 81) 5 ms later, the two
 * unmodelled hardware waits skipped, and the ring buffers of the live-view recipe filled from kp-framesrc.
 * The AF detect unit (CProAfDetectUnit, 0x20042000) gets per-area focus values from the same frames at every VSYNC,
 * so the DC's contrast-AF search (ContrastAfService) runs on them: see af_stats().
 * The file is named kp-stub-* so that tools/qemu/build.sh builds it with the hooks (ARM CPU state).
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "system/reset.h"
#include "kp-hook.h"
#include "kp-regs.h"
#include "kp-liveview.h"

#define TYPE_KP_LIVEVIEW "kp-liveview"
OBJECT_DECLARE_SIMPLE_TYPE(KpLiveView, KP_LIVEVIEW)

#define SETUP_DEV  0x409C7A68   /* LiveViewProcessRecipe::SetupImageDevelopmentProcessConfig(recipe, ...) */
#define LV_START   0x40673A04   /* enable ColorProcess IRQ 0x8000002b, start streaming */
#define LV_STOP    0x40957754   /* stop continuous live-view processing */
#define LV_DISPLAY 0x40671B58   /* display a frame (+0xaa4 = LiveViewServiceAeAfAwb, +0x6ac0 = AE ready) */
#define WAIT_BIT8  0x406773C8   /* WaitForProcess(bit 8) in the frame loop */
#define POLL_HW    0x40671D60   /* busy-poll of ColorProcess status 0x20060004 */
#define CAF_RESULT 0x405C7C60   /* ContrastAfService (this): search result, +0xbf90 set -> +0x154 = 1 in focus, else 2 */
#define AF_BASE 0x20042000      /* AF detect unit: control, windows; results at +0x400 + 0x80 i */
#define AF_SIZE 0x1600
#define AF_AREAS 35             /* ContrastAfService reads +0xac of them (FUN_405c787c) */
#define AF_HP_GAIN 32           /* [G] 4 (10 bit) x 8 (filter): the sharp test picture's H is ~9 x the noise floor */

#define IRQ_VSYNC 65
#define IRQ_CP 81
#define VSYNC_NS (1000000000 / 30)
#define CP_DELAY_NS 5000000
#define FIRST_TICK_NS 10000000
#define VSYNC_MASK 0x1111
#define CP_MASK 0xFEF1
#define CP_DONE 0x80
#define MAX_RECIPES 8

struct KpLiveView {
    SysBusDevice parent_obj;
    KpRegs vsync_regs, cp_regs;
    qemu_irq vsync_irq, cp_irq;
    uint32_t vsync_en, vsync_st, cp_en, cp_st;
    QEMUTimer *vsync_timer, *cp_timer;
    bool running;
    uint32_t recipes[MAX_RECIPES];   /* recipes whose ring buffers are fed */
    int nrecipes;
    GBytes *filled[MAX_RECIPES][2];  /* last frame written per recipe and channel */
    int fw[MAX_RECIPES][2], fh[MAX_RECIPES][2];
    KpRegs af_regs;
    double af_d;                     /* defocus at the previous VSYNC: the frame whose values come out now */
    char *reported;                  /* last frame source error logged */
};

static uint64_t r_vsync_en(void *o, hwaddr off) { return KP_LIVEVIEW(o)->vsync_en; }
static void w_vsync_en(void *o, hwaddr off, uint64_t v) { KP_LIVEVIEW(o)->vsync_en = v; }
static uint64_t r_vsync_st(void *o, hwaddr off) { return KP_LIVEVIEW(o)->vsync_st; }

static void w_vsync_st(void *o, hwaddr off, uint64_t v)
{
    KpLiveView *s = KP_LIVEVIEW(o);

    s->vsync_st &= ~v;
    if (!(s->vsync_st & s->vsync_en & VSYNC_MASK)) {
        qemu_set_irq(s->vsync_irq, 0);
    }
}

static uint64_t r_cp_en(void *o, hwaddr off) { return KP_LIVEVIEW(o)->cp_en; }
static void w_cp_en(void *o, hwaddr off, uint64_t v) { KP_LIVEVIEW(o)->cp_en = v; }
static uint64_t r_cp_st(void *o, hwaddr off) { return KP_LIVEVIEW(o)->cp_st; }

static void w_cp_st(void *o, hwaddr off, uint64_t v)
{
    KpLiveView *s = KP_LIVEVIEW(o);

    s->cp_st &= ~v;
    if (!(s->cp_st & s->cp_en & CP_MASK)) {
        qemu_set_irq(s->cp_irq, 0);
    }
}

static const KpReg vsync_table[] = {
    { 0x0, "VSYNC_EN", .read = r_vsync_en, .write = w_vsync_en },
    { 0x4, "VSYNC_ST", .read = r_vsync_st, .write = w_vsync_st },
};
static const KpReg cp_table[] = {
    { 0x0, "CP_IEN", .read = r_cp_en, .write = w_cp_en },
    { 0x4, "CP_IST", .read = r_cp_st, .write = w_cp_st },
};
static const KpReg af_table[] = {
    { 0x0, "AF", .count = AF_SIZE / 4 },   /* plain storage; af_stats() writes the results */
};

/*
 * The AF detect unit's results for one frame. Area i is the block at 0x20042400 + 0x80 i: the firmware sets its window
 * (+0x0c top, +0x10 left, +0x14 height, +0x18 width, inside the unit's gate AFGHW x AFGVW at +0x28 / +0x24: 2008 x 586
 * in still live view, 15 areas of 236 x 126), and reads Y (luma sum) at +0x1c, H and V (sums of the horizontal and
 * vertical luma steps) at +0x28 and +0x34 (FUN_405c787c; CAF_AfValueTest prints them). The sums are taken on the
 * smallest live-view frame over the same part of the picture and scaled to the window's pixel count ([G]: 10-bit
 * values, 4 x the 8-bit frame, and a high-pass gain AF_HP_GAIN). The firmware takes a noise floor off H (FUN_40917174, from Y, the gain and the
 * pixel count; measured: about 4 % of Y in still live view): below it an area has no contrast.
 * Defocus d = |kp_af.target - kp_af.pos| pulses scales H and V by 1 / (1 + (d / kp_af.depth)^2), so they peak where the
 * lens sees the subject; Y does not change. A flat frame has no H or V at any lens position. The values a VSYNC brings
 * are those of the frame before (d at the previous VSYNC): [G] exposure, then read-out and statistics. The firmware
 * expects that lag: without it the search stopped one frame of travel short (80..160 pulses, 15..20 with it).
 * shortcut: the blur is that factor on the sharp frame's sums, not an optical model, and the high-pass filter is a plain
 * difference (its coefficients were not found); upgrade if a contrast threshold or a scene's own blur matters.
 */
static void af_stats(KpLiveView *s)
{
    const uint32_t *r = s->af_regs.v;
    GBytes *frame = NULL;
    int w = 0, h = 0;
    double g, d = s->af_d;

    for (int i = 0; i < s->nrecipes; i++) {   /* the smallest frame filled */
        for (int ch = 0; ch < 2; ch++) {
            if (s->filled[i][ch] && (!frame || s->fw[i][ch] * s->fh[i][ch] < w * h)) {
                frame = s->filled[i][ch], w = s->fw[i][ch], h = s->fh[i][ch];
            }
        }
    }
    s->af_d = kp_af.target > kp_af.pos ? kp_af.target - kp_af.pos : kp_af.pos - kp_af.target;
    if (!frame || !r[0x28] || !r[0x24]) {
        return;
    }
    g = AF_HP_GAIN / (1 + (d / MAX(kp_af.depth, 1)) * (d / MAX(kp_af.depth, 1)));
    for (int a = 0; a < AF_AREAS; a++) {
        uint32_t *res = &s->af_regs.v[0x400 + 0x80 * a];
        int x0 = (uint64_t)res[0x10] * w / r[0x28], x1 = (uint64_t)(res[0x10] + res[0x18]) * w / r[0x28];
        int y0 = (uint64_t)res[0x0C] * h / r[0x24], y1 = (uint64_t)(res[0x0C] + res[0x14]) * h / r[0x24];
        const uint8_t *y = g_bytes_get_data(frame, NULL);
        double sh = 0, sv = 0, sy = 0, n;

        x1 = MIN(x1, w), y1 = MIN(y1, h);
        if (x1 - x0 < 2 || y1 - y0 < 2) {
            res[0x1C] = res[0x28] = res[0x34] = 0;
            continue;
        }
        for (int row = y0; row < y1; row++) {
            for (int c = x0; c < x1; c++) {
                const uint8_t *p = y + row * w + c;

                sy += *p;
                sh += c + 1 < x1 ? abs(p[1] - p[0]) : 0;
                sv += row + 1 < y1 ? abs(p[w] - p[0]) : 0;
            }
        }
        n = (double)res[0x14] * res[0x18] / ((x1 - x0) * (y1 - y0));
        res[0x1C] = MIN(sy * 4 * n, UINT32_MAX);
        res[0x28] = MIN(sh * g * n, UINT32_MAX);
        res[0x34] = MIN(sv * g * n, UINT32_MAX);
    }
}

static void fill_recipe(KpLiveView *s, ARMCPU *cpu, int idx)
{
    static const struct { uint32_t enable, base; } chan[2] = { { 0x114, 0x118 }, { 0x188, 0x18C } };
    DeviceState *fs = kp_framesrc_get();
    uint32_t recipe = s->recipes[idx], res = kp_r32(cpu, recipe + 0x46C);
    uint16_t dims[2][3];   /* width, height, pitch of channel 0 and 1 */
    uint8_t code;

    if (!res) {
        return;
    }
    kp_read(cpu, res + 6, dims[0], 6);
    kp_read(cpu, res + 0x14, dims[1], 6);
    kp_read(cpu, res + 0x12, &code, 1);
    for (int ch = 0; ch < 2; ch++) {
        int w = le16_to_cpu(dims[ch][0]), h = le16_to_cpu(dims[ch][1]), p = le16_to_cpu(dims[ch][2]);
        KpYuv fmt = code == 1 ? KP_YUV422 : KP_YUV420;
        int rows = fmt == KP_YUV420 ? 2 : 1;
        uint8_t enabled;
        GBytes *frame;

        kp_read(cpu, recipe + chan[ch].enable, &enabled, 1);
        if (!enabled || !w || !h || !p || p < w) {
            continue;
        }
        frame = kp_framesrc_frame(fs, w, h, fmt);
        if (*kp_framesrc_error(fs) && g_strcmp0(s->reported, kp_framesrc_error(fs))) {
            g_free(s->reported);
            s->reported = g_strdup(kp_framesrc_error(fs));
            kp_log("liveview: %s\n", s->reported);
        }
        if (frame && frame != s->filled[idx][ch]) {
            g_autofree uint8_t *luma = g_malloc0((size_t)p * h);
            g_autofree uint8_t *chroma = g_malloc0((size_t)p * (h / rows));

            kp_planes(g_bytes_get_data(frame, NULL), w, h, p, rows, luma, chroma);
            /* shortcut: which of the four ring buffers the firmware processes next is unknown; all get the frame */
            for (int i = 0; i < 4; i++) {
                uint32_t addr[2];

                kp_read(cpu, recipe + chan[ch].base + 12 * i, addr, 8);
                if (addr[0] && addr[1]) {
                    kp_write(cpu, le32_to_cpu(addr[0]), luma, (size_t)p * h);
                    kp_write(cpu, le32_to_cpu(addr[1]), chroma, (size_t)p * (h / rows));
                }
            }
            if (!s->filled[idx][ch]) {
                kp_log("liveview: filled %dx%d from %s\n", w, h, kp_framesrc_spec(fs));
            }
        }
        if (s->filled[idx][ch]) {
            g_bytes_unref(s->filled[idx][ch]);
        }
        s->filled[idx][ch] = frame;
        s->fw[idx][ch] = w, s->fh[idx][ch] = h;
    }
}

static void vsync_tick(void *opaque)
{
    KpLiveView *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->running) {
        return;
    }
    /* a camera or video gives a new frame; a picture only after a source switch. The copy into the ring buffers
     * takes host time that the guest must not see (a frame drop otherwise). */
    kp_time_stop();
    for (int i = 0; i < s->nrecipes; i++) {
        fill_recipe(s, ARM_CPU(first_cpu), i);
    }
    af_stats(s);
    kp_time_start();
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->vsync_st |= 1;
    if (s->vsync_en & 1) {
        qemu_set_irq(s->vsync_irq, 1);
    }
    timer_mod(s->cp_timer, now + CP_DELAY_NS);
    timer_mod(s->vsync_timer, now + VSYNC_NS);
}

static void cp_done(void *opaque)
{
    KpLiveView *s = opaque;

    if (!s->running) {
        return;
    }
    s->cp_st |= CP_DONE;
    if (s->cp_en & CP_DONE) {
        qemu_set_irq(s->cp_irq, 1);
    }
}

static bool on_setup_dev(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;
    uint32_t recipe = kp_arg(cpu, 0);
    int i;

    for (i = 0; i < s->nrecipes && s->recipes[i] != recipe; i++) {
    }
    if (i == s->nrecipes && i < MAX_RECIPES) {
        s->recipes[s->nrecipes++] = recipe;   /* its ring buffers are filled from the next tick on */
    }
    return false;
}

static bool on_start(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;

    if (!s->running) {
        s->running = true;
        timer_mod(s->vsync_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + FIRST_TICK_NS);
    }
    return false;
}

static bool on_stop(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;

    s->running = false;
    timer_del(s->vsync_timer);
    timer_del(s->cp_timer);
    return false;
}

/* Without PrePro AE statistics LiveViewServiceAeAfAwb+0x6ac0 never sets, so LiveViewService never sends 0x04010015
 * (LiveViewUiState+0x889f "LV running"), blocking LiveViewMode's highlight alarm. */
static bool on_display(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, kp_r32(cpu, kp_arg(cpu, 0) + 0xAA4) + 0x6AC0, 1);
    return false;
}

/* The end of a contrast-AF search, for the log and the tests: in focus (+0xbf90 set) or not, and where the lens is. */
static bool caf_result(ARMCPU *cpu, void *opaque)
{
    uint8_t found;

    kp_read(cpu, kp_arg(cpu, 0) + 0xBF90, &found, 1);
    kp_log("liveview: contrast AF %s at %u (subject %u)\n", found ? "in focus" : "out of focus", kp_af.pos, kp_af.target);
    return false;
}

static bool skip(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, 0);
}

GBytes *kp_liveview_latest(int *w, int *h, KpYuv *fmt)
{
    DeviceState *fs = kp_framesrc_get();

    return fs && kp_framesrc_live(fs) ? kp_framesrc_latest(fs, w, h, fmt) : NULL;
}

/* a power cycle: streaming stopped, no recipes, every ring buffer refilled when live view starts again */
static void liveview_reset(void *opaque)
{
    KpLiveView *s = opaque;

    timer_del(s->vsync_timer);
    timer_del(s->cp_timer);
    s->running = false;
    s->vsync_en = s->vsync_st = s->cp_en = s->cp_st = 0;
    s->nrecipes = 0;
    for (int i = 0; i < MAX_RECIPES; i++) {
        for (int ch = 0; ch < 2; ch++) {
            g_clear_pointer(&s->filled[i][ch], g_bytes_unref);
        }
    }
    qemu_set_irq(s->vsync_irq, 0);
    qemu_set_irq(s->cp_irq, 0);
}

static void liveview_realize(DeviceState *dev, Error **errp)
{
    KpLiveView *s = KP_LIVEVIEW(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    kp_regs_realize(sbd, &s->vsync_regs, "kp-lv-vsync", s, vsync_table, ARRAY_SIZE(vsync_table), 8);
    kp_regs_realize(sbd, &s->cp_regs, "kp-lv-cp", s, cp_table, ARRAY_SIZE(cp_table), 8);
    kp_regs_realize(sbd, &s->af_regs, "kp-lv-af", s, af_table, ARRAY_SIZE(af_table), AF_SIZE);
    sysbus_init_irq(sbd, &s->vsync_irq);
    sysbus_init_irq(sbd, &s->cp_irq);
    s->vsync_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, vsync_tick, s);
    s->cp_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cp_done, s);
    qemu_register_reset(liveview_reset, s);
}

static void liveview_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = liveview_realize;
}

static const TypeInfo liveview_info = {
    .name = TYPE_KP_LIVEVIEW,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpLiveView),
    .class_init = liveview_class_init,
};

static void liveview_register_types(void)
{
    type_register_static(&liveview_info);
}

type_init(liveview_register_types)

void kp_stub_liveview_init(void)
{
    DeviceState *dev = qdev_new(TYPE_KP_LIVEVIEW);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    kp_framesrc_create();
    object_property_add_child(qdev_get_machine(), "kp-liveview", OBJECT(dev));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map_overlap(sbd, 0, 0x2004002C, 1);
    sysbus_mmio_map_overlap(sbd, 1, 0x20061080, 1);
    sysbus_mmio_map_overlap(sbd, 2, AF_BASE, 1);
    sysbus_connect_irq(sbd, 0, kp_irq(IRQ_VSYNC));
    sysbus_connect_irq(sbd, 1, kp_irq(IRQ_CP));
    kp_hook(SETUP_DEV, KP_DC, on_setup_dev, KP_LIVEVIEW(dev));
    kp_hook(LV_START, KP_DC, on_start, KP_LIVEVIEW(dev));
    kp_hook(LV_STOP, KP_DC, on_stop, KP_LIVEVIEW(dev));
    kp_hook(LV_DISPLAY, KP_DC, on_display, NULL);
    kp_hook(WAIT_BIT8, KP_DC, skip, NULL);
    kp_hook(POLL_HW, KP_DC, skip, NULL);
    kp_hook(CAF_RESULT, KP_DC, caf_result, NULL);
}
