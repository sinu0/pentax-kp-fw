/*
 * Live view (port of emu/soc/stubs/liveview.py): sensor VSYNC (0x2004002C enable / 0x20040030 status, GIC 65) at the
 * rate the firmware programs into the sync generator (see sg_period: 59.98 Hz in still LV, 29.97 Hz in 30p movie
 * standby) while live view runs, ColorProcess frame done (0x20061080 / 0x20061084, GIC 81) 5 ms later, the two
 * unmodelled hardware waits skipped, and the ring buffers of the live-view recipe filled from kp-framesrc.
 * The ColorProcess write unit (0x20061200: YWCTL +4, YWBANK +0x10, Ch0 bank addresses +0x40..) is plain storage; the
 * Ch0 bank it names is the one ring slot a VSYNC fills (see fill_recipe).
 * The AF detect unit (CProAfDetectUnit, 0x20042000) gets per-area focus values from the same frames at every VSYNC,
 * so the DC's contrast-AF search (ContrastAfService) runs on them: see af_stats(). The PrePro AE/AWB unit's statistics
 * go to the AE buffer, so the live-view AE closes its loop: see ae_stats(). After writing its values the AF unit raises
 * its frame interrupt (GIC 64): see af_irq().
 * The file is named kp-stub-* so that tools/qemu/build.sh builds it with the hooks (ARM CPU state).
 */
#include "qemu/osdep.h"
#include <math.h>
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
#define AF_GATE 0x405CCA74      /* ContrastAfService (this): program the AF unit's gate; +0x3d6c the field's full height */
#define AE_CONVERT 0x4057E72C   /* raw AE/AWB statistics -> Y/R/G/B planes (messages 0x608001 and 0x608002) */
#define SG_SET_HD 0x409FC370    /* SG (PPU PWM register driver) setter: HD period - 1 at +0x64 */
#define SG_SET_VD 0x409FC3A0    /* SG setter: VD lines - 1 at +0x6A */
#define YW_BASE 0x20061200      /* ColorProcess write unit (ColorProcessWriteUnit, base 0x20061000 + 0x200) */
#define YW_SIZE 0x100
#define AF_BASE 0x20042000      /* AF detect unit: control, windows; results at +0x400 + 0x80 i */
#define AF_SIZE 0x1600
#define AF_AREAS 35             /* ContrastAfService reads +0xac of them (FUN_405c787c) */
#define AF_HP_GAIN 32           /* [G] 4 (10 bit) x 8 (filter): the sharp test picture's H was ~9 x the noise floor at 256x */

#define IRQ_VSYNC 65
#define IRQ_CP 81
#define IRQ_AF 64
#define PRE_SUM 0x20040018      /* PrePro interrupt summary (FUN_406fc0bc reads it; bit 16: AF unit) */
/* [code] SynchronousSignalDriver (FUN_409f92c4 table, FUN_409fa06c line time = entry[5] / 49.09 MHz) gives
 * 758 x 1586 = 16.67 ms for still LV (sync 0xA): an SG clock of 72.115 MHz. KP: 59.97 fps (MJPEG preset 5) there,
 * 99.5 fps at 540 x 1334 (docs/mjpeg-video.md). */
#define SG_HZ 72115000ULL
#define SG_HD 757               /* stock still LV (mode 6, sync 0xA) until the firmware programs the SG */
#define SG_VD 1585
#define CP_DELAY_NS 5000000
#define FIRST_TICK_NS 10000000
#define VSYNC_MASK 0x1111
#define CP_MASK 0xFEF1
#define CP_DONE 0x80
#define MAX_RECIPES 8
#define AE_K 26000              /* ae_stats: reference exposure (gain / 1x) x time at which linear white reads 4095 */

struct KpLiveView {
    SysBusDevice parent_obj;
    KpRegs vsync_regs, cp_regs;
    qemu_irq vsync_irq, cp_irq, af_irq;
    uint32_t vsync_en, vsync_st, cp_en, cp_st;
    uint16_t sg_hd, sg_vd;           /* last HD / VD the firmware wrote to the SG (minus 1) */
    uint64_t vsync_ns;               /* the VSYNC period they give */
    QEMUTimer *vsync_timer, *cp_timer;
    bool running;
    uint32_t recipes[MAX_RECIPES];   /* recipes whose ring buffers are fed */
    int nrecipes;
    GBytes *filled[MAX_RECIPES][2];  /* last frame written per recipe and channel */
    GBytes *in_bank[MAX_RECIPES][4]; /* last frame written per Ch0 bank of a 4-bank recipe */
    KpRegs yw_regs;
    int fw[MAX_RECIPES][2], fh[MAX_RECIPES][2];
    KpRegs af_regs, sum_regs;
    uint32_t af_rows;                /* the AF field's height, in the windows' unit */
    double af_d;                     /* defocus at the previous VSYNC: the frame whose values come out now */
    uint32_t lva;                    /* LiveViewServiceAeAfAwb, from the first frame displayed */
    uint32_t ae_gain, ae_k;          /* LV gain LVA+0x6870 (Q13) at the last conversion, calibration K */
    uint8_t ae_settled;              /* LVA+0x682b, the AE's settled flag */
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

/*
 * The AF unit's frame interrupt, factor 0x8000000f (docs/af-loop-model.md 4): GIC 64 -> ISR FUN_406fc0bc, which reads
 * the summary 0x20040018 (mask 0x50000), then AFINTFLG +0x14 bit 0 (FUN_405f16b0), writes 1 to it (FUN_405f16c0, the
 * only write to it in the firmware) and dispatches if AFINTENB +0x10 bit 0 (FUN_405f16a0; FUN_405f1694 writes it).
 * So the flag latches whatever the enable (the ISR tests both), a written 1 clears it, the line is flag & enable.
 * [G] the summary shows flag & enable at bit 16 (the ISR's other AF-path bit 18 is the AE/AWB unit's +0xa4 flag).
 */
static void af_irq(KpLiveView *s)
{
    qemu_set_irq(s->af_irq, s->af_regs.v[0x14] & s->af_regs.v[0x10] & 1);
}

static void w_af_enb(void *o, hwaddr off, uint64_t v)
{
    KpLiveView *s = KP_LIVEVIEW(o);

    s->af_regs.v[0x10] = v;
    af_irq(s);
}

static void w_af_flg(void *o, hwaddr off, uint64_t v)
{
    KpLiveView *s = KP_LIVEVIEW(o);

    s->af_regs.v[0x14] &= ~v;
    af_irq(s);
}

static uint64_t r_pre_sum(void *o, hwaddr off)
{
    KpLiveView *s = KP_LIVEVIEW(o);

    return (s->af_regs.v[0x14] & s->af_regs.v[0x10] & 1) << 16;
}

static const KpReg vsync_table[] = {
    { 0x0, "VSYNC_EN", .read = r_vsync_en, .write = w_vsync_en },
    { 0x4, "VSYNC_ST", .read = r_vsync_st, .write = w_vsync_st },
};
static const KpReg cp_table[] = {
    { 0x0, "CP_IEN", .read = r_cp_en, .write = w_cp_en },
    { 0x4, "CP_IST", .read = r_cp_st, .write = w_cp_st },
};
static const KpReg yw_table[] = {
    { 0x0, "YW", .count = YW_SIZE / 4 },   /* plain storage: the driver only read-modify-writes it (FUN_4037D558..) */
};
static const KpReg sum_table[] = {
    { 0x0, "PRE_SUM", .read = r_pre_sum, .write = kp_write_ignore },
};
static const KpReg af_table[] = {
    { 0x10, "AFINTENB", .write = w_af_enb },
    { 0x14, "AFINTFLG", .write = w_af_flg },
    { 0x0, "AF", .count = AF_SIZE / 4 },   /* plain storage; af_stats() writes the results */
};

/*
 * The AF detect unit's results for one frame. Area i is the block at 0x20042400 + 0x80 i: the firmware sets its window
 * (+0x0c top, +0x10 left, +0x14 height, +0x18 width, inside the unit's gate AFGHW x AFGVW at +0x28 / +0x24: 2008 x 586
 * in still live view, 15 areas of 236 x 126; the gate is cut 6 below the lowest area, so AFGVW is not the picture's
 * height: that is ContrastAfService+0x3d6c, taken at AF_GATE), and reads Y (luma sum) at +0x1c, H and V (sums of the
 * horizontal and vertical luma steps) at +0x28 and +0x34 (FUN_405c787c; CAF_AfValueTest prints them). The sums are
 * taken on the smallest live-view frame over the same part of the picture and scaled to the window's pixel count ([G]:
 * 10-bit values, 4 x the 8-bit frame, and a high-pass gain AF_HP_GAIN). The firmware takes a noise floor off H
 * (FUN_40917174, from Y, the gain and the pixel count; about 4 % of Y at the 256x gain cap, ~0.35 % at the ~2x ae_stats
 * gives): below it an area has no contrast.
 * Defocus d = |kp_af.target - kp_af.pos| pulses scales H and V by 1 / (1 + (d / kp_af.depth)^2), so they peak where the
 * lens sees the subject; Y does not change. A flat frame has no H or V at any lens position. The values a VSYNC brings
 * are those of the frame before (d at the previous VSYNC): [G] exposure, then read-out and statistics. The firmware
 * expects that lag: without it the search stopped one frame of travel short (80..160 pulses, 15..20 with it).
 * shortcut: the blur is that factor on the sharp frame's sums, not an optical model, and the high-pass filter is a plain
 * difference (its coefficients were not found); upgrade if a contrast threshold or a scene's own blur matters.
 */
static GBytes *smallest_frame(KpLiveView *s, int *w, int *h)
{
    GBytes *frame = NULL;

    for (int i = 0; i < s->nrecipes; i++) {
        for (int ch = 0; ch < 2; ch++) {
            if (s->filled[i][ch] && (!frame || s->fw[i][ch] * s->fh[i][ch] < *w * *h)) {
                frame = s->filled[i][ch], *w = s->fw[i][ch], *h = s->fh[i][ch];
            }
        }
    }
    return frame;
}

static void af_stats(KpLiveView *s)
{
    const uint32_t *r = s->af_regs.v;
    int w = 0, h = 0;
    GBytes *frame = smallest_frame(s, &w, &h);
    double g, d = s->af_d;

    s->af_d = kp_af.target > kp_af.pos ? kp_af.target - kp_af.pos : kp_af.pos - kp_af.target;
    if (!frame || !r[0x28] || !s->af_rows) {
        return;
    }
    g = AF_HP_GAIN / (1 + (d / MAX(kp_af.depth, 1)) * (d / MAX(kp_af.depth, 1)));
    for (int a = 0; a < AF_AREAS; a++) {
        uint32_t *res = &s->af_regs.v[0x400 + 0x80 * a];
        int x0 = (uint64_t)res[0x10] * w / r[0x28], x1 = (uint64_t)(res[0x10] + res[0x18]) * w / r[0x28];
        int y0 = (uint64_t)res[0x0C] * h / s->af_rows, y1 = (uint64_t)(res[0x0C] + res[0x14]) * h / s->af_rows;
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
    s->af_regs.v[0x14] |= 1;   /* frame done: raised with this VSYNC */
    af_irq(s);
}

/*
 * The PrePro AE/AWB unit (CProAeAwbUnit 0x20044000, PW6 DMA; docs/af-loop-model.md 4.4), written when the firmware
 * converts it (AE_CONVERT, message 0x608001): the buffer and grid of the source descriptor LVA+0x6ac8 (u16 w, h,
 * +0x24 buffer, +0x28 pixels per cell n); per grid row w u32 Y sums, then w cells of {N, R, G, B} u32 sums.
 * A cell's level is P = 4095 lin(mean 8-bit luma) x exposure / K, with the exposure the AE takes the statistics frame to
 * have had: LVA+0x69f8 gain / 0x2000 x LVA+0x6a70 time, which state 2 copies to engine+0x18/+0x1c (LVA+0x67f4/+0x67f8)
 * for FUN_408ec1d8 (new exposure = that one x 2^c). With the exposure just set (+0x6870/+0x6874), the stale +0x67f4,
 * or a buffer written at VSYNC (read one AE run later) the loop swings 2..3 EV each run instead of settling.
 * shortcut: grey cells (R = G = B, AWB stays neutral), the whole frame as the window (AEH/AEV/AEHW/AEVW not read),
 * gamma 2.2 for linear light, K (QOM ae-k) fixed so the test picture settles at LV gain ~2x (K 40000: ~3x, 80000:
 * ~6x); upgrade if colour, the metering window or a scene's absolute brightness matters.
 */
static bool ae_stats(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;
    int fw = 0, fh = 0, w, h;
    GBytes *frame = smallest_frame(s, &fw, &fh);
    uint16_t g[2];   /* grid w, h */
    uint32_t dst, n, buf[5 * 32];
    double e;

    if (!s->running || !s->lva) {
        return false;
    }
    s->ae_gain = kp_r32(cpu, s->lva + 0x6870);
    kp_read(cpu, s->lva + 0x682B, &s->ae_settled, 1);
    e = kp_r32(cpu, s->lva + 0x69F8) / 8192.0 * kp_r32(cpu, s->lva + 0x6A70) / MAX(s->ae_k, 1);
    kp_read(cpu, s->lva + 0x6AC8, g, 4);
    w = le16_to_cpu(g[0]), h = le16_to_cpu(g[1]);
    dst = kp_r32(cpu, s->lva + 0x6AC8 + 0x24), n = kp_r32(cpu, s->lva + 0x6AC8 + 0x28);
    if (!frame || !dst || !w || !h || w > 32 || h > 32 || w > fw || h > fh) {
        return false;
    }
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            const uint8_t *y = g_bytes_get_data(frame, NULL);   /* luma plane first, fw x fh */
            int x0 = col * fw / w, x1 = (col + 1) * fw / w, y0 = row * fh / h, y1 = (row + 1) * fh / h;
            double sum = 0, p;

            for (int yy = y0; yy < y1; yy++) {
                for (int xx = x0; xx < x1; xx++) {
                    sum += y[yy * fw + xx];
                }
            }
            p = MIN(4095, 4095 * pow(sum / ((x1 - x0) * (y1 - y0)) / 255, 2.2) * e);
            buf[col] = cpu_to_le32(p * n);
            buf[w + 4 * col] = cpu_to_le32(n);
            buf[w + 4 * col + 1] = buf[w + 4 * col + 2] = buf[w + 4 * col + 3] = buf[col];
        }
        kp_write(cpu, dst + 20 * w * row, buf, 20 * w);
    }
    return false;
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
        /* Ch0 of a 4-bank recipe (+0x441: bank mode 3, SetupDevelopmentDestinationCh0 0x409C7708) goes to the one bank
         * YWBANK bits 4-5 name. The LV task rewrites them after each VSYNC for the next frame (FUN_409575D4 ->
         * FUN_4037DAA0, bank = recipe+0x74): 0 in still and magnified LV (+0x440), 0..3 in turn in movie LV and drive
         * modes 0x10..0x17. The other banks keep older frames or stay unwritten, as on the KP.
         * shortcut: Ch1 and single-buffer recipes get the frame in every bank (their bank is not modelled) */
        uint8_t ring = 0;
        kp_read(cpu, recipe + 0x441, &ring, 1);
        int one = ch == 0 && ring ? (s->yw_regs.v[0x10] >> 4) & 3 : -1;
        if (frame && frame != (one < 0 ? s->filled[idx][ch] : s->in_bank[idx][one])) {
            g_autofree uint8_t *luma = g_malloc0((size_t)p * h);
            g_autofree uint8_t *chroma = g_malloc0((size_t)p * (h / rows));

            kp_planes(g_bytes_get_data(frame, NULL), w, h, p, rows, luma, chroma);
            for (int i = 0; i < 4; i++) {
                uint32_t addr[2];

                if (one >= 0 && i != one) {
                    continue;
                }
                kp_read(cpu, recipe + chan[ch].base + 12 * i, addr, 8);
                if (addr[0] && addr[1]) {
                    kp_write(cpu, le32_to_cpu(addr[0]), luma, (size_t)p * h);
                    kp_write(cpu, le32_to_cpu(addr[1]), chroma, (size_t)p * (h / rows));
                }
            }
            if (!s->filled[idx][ch]) {
                kp_log("liveview: filled %dx%d from %s\n", w, h, kp_framesrc_spec(fs));
            }
            if (one >= 0) {
                if (s->in_bank[idx][one]) {
                    g_bytes_unref(s->in_bank[idx][one]);
                }
                s->in_bank[idx][one] = g_bytes_ref(frame);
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
    timer_mod(s->cp_timer, now + MIN(CP_DELAY_NS, s->vsync_ns / 2));   /* done before the next VSYNC at 200 Hz too */
    timer_mod(s->vsync_timer, now + s->vsync_ns);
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

/* The sensor frame rate follows the SG's HD x VD, whatever sets them: SelectSensorDriveMode's sync id (FUN_409f9b30,
 * FUN_409f9d28), a longer VD for the LV AE (FUN_409fa27c) or the display phase lock's 2-line toggle (FUN_409fa2b4).
 * shortcut: no SVR (an LV exposure over several VDs makes the KP's sensor skip VDs); QEMU's LV AE keeps svr=0. */
static void sg_period(KpLiveView *s)
{
    /* 2 ms .. 1 s: a transient 0 written while HD or VD is reprogrammed would re-arm the tick every ~13 ns */
    s->vsync_ns = MIN(MAX((uint64_t)(s->sg_hd + 1) * (s->sg_vd + 1) * 1000000000ULL / SG_HZ, 2000000), 1000000000);
}

static bool on_sg_hd(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;

    s->sg_hd = kp_arg(cpu, 1);
    sg_period(s);
    return false;
}

static bool on_sg_vd(ARMCPU *cpu, void *opaque)
{
    KpLiveView *s = opaque;

    s->sg_vd = kp_arg(cpu, 1);
    sg_period(s);
    return false;
}

static void forget_frames(KpLiveView *s)
{
    for (int i = 0; i < MAX_RECIPES; i++) {
        for (int ch = 0; ch < 2; ch++) {
            g_clear_pointer(&s->filled[i][ch], g_bytes_unref);
        }
        for (int b = 0; b < 4; b++) {
            g_clear_pointer(&s->in_bank[i][b], g_bytes_unref);
        }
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
    /* the session's buffers go back to the pool: feeding them later overwrote whatever got them next (an app's
     * ring, a pool block header: rel_mpl data abort in test_qemu_mjpeg); the next session's recipes are set up anew */
    s->nrecipes = 0;
    forget_frames(s);
    return false;
}

/* LiveViewServiceAeAfAwb for ae_stats. Its +0x6ac0 (AE settled, gates 0x04010015 "LV running" for the highlight alarm)
 * now sets by itself once the AE settles on the statistics. */
static bool on_display(ARMCPU *cpu, void *opaque)
{
    KP_LIVEVIEW(opaque)->lva = kp_r32(cpu, kp_arg(cpu, 0) + 0xAA4);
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

static bool on_af_gate(ARMCPU *cpu, void *opaque)
{
    KP_LIVEVIEW(opaque)->af_rows = kp_r32(cpu, kp_arg(cpu, 0) + 0x3D6C);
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
    s->sg_hd = SG_HD, s->sg_vd = SG_VD;
    sg_period(s);
    s->nrecipes = 0;
    s->lva = s->ae_gain = s->ae_settled = 0;
    forget_frames(s);
    qemu_set_irq(s->vsync_irq, 0);
    qemu_set_irq(s->cp_irq, 0);
    qemu_set_irq(s->af_irq, 0);
}

static void liveview_realize(DeviceState *dev, Error **errp)
{
    KpLiveView *s = KP_LIVEVIEW(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    kp_regs_realize(sbd, &s->vsync_regs, "kp-lv-vsync", s, vsync_table, ARRAY_SIZE(vsync_table), 8);
    kp_regs_realize(sbd, &s->cp_regs, "kp-lv-cp", s, cp_table, ARRAY_SIZE(cp_table), 8);
    kp_regs_realize(sbd, &s->af_regs, "kp-lv-af", s, af_table, ARRAY_SIZE(af_table), AF_SIZE);
    kp_regs_realize(sbd, &s->yw_regs, "kp-lv-yw", s, yw_table, ARRAY_SIZE(yw_table), YW_SIZE);
    kp_regs_realize(sbd, &s->sum_regs, "kp-lv-presum", s, sum_table, ARRAY_SIZE(sum_table), 4);
    sysbus_init_irq(sbd, &s->vsync_irq);
    sysbus_init_irq(sbd, &s->cp_irq);
    sysbus_init_irq(sbd, &s->af_irq);
    s->vsync_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, vsync_tick, s);
    s->cp_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cp_done, s);
    qemu_register_reset(liveview_reset, s);
    s->ae_k = AE_K;
    object_property_add_uint32_ptr(OBJECT(dev), "ae-gain", &s->ae_gain, OBJ_PROP_FLAG_READ);
    object_property_add_uint8_ptr(OBJECT(dev), "ae-settled", &s->ae_settled, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(OBJECT(dev), "ae-k", &s->ae_k, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(OBJECT(dev), "vsync-ns", &s->vsync_ns, OBJ_PROP_FLAG_READ);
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
    sysbus_mmio_map_overlap(sbd, 3, YW_BASE, 1);
    sysbus_mmio_map_overlap(sbd, 4, PRE_SUM, 1);
    sysbus_connect_irq(sbd, 0, kp_irq(IRQ_VSYNC));
    sysbus_connect_irq(sbd, 1, kp_irq(IRQ_CP));
    sysbus_connect_irq(sbd, 2, kp_irq(IRQ_AF));
    kp_hook(SETUP_DEV, KP_DC, on_setup_dev, KP_LIVEVIEW(dev));
    kp_hook(LV_START, KP_DC, on_start, KP_LIVEVIEW(dev));
    kp_hook(LV_STOP, KP_DC, on_stop, KP_LIVEVIEW(dev));
    kp_hook(LV_DISPLAY, KP_DC, on_display, KP_LIVEVIEW(dev));
    kp_hook(WAIT_BIT8, KP_DC, skip, NULL);
    kp_hook(POLL_HW, KP_DC, skip, NULL);
    kp_hook(CAF_RESULT, KP_DC, caf_result, NULL);
    kp_hook(AF_GATE, KP_DC, on_af_gate, KP_LIVEVIEW(dev));
    kp_hook(AE_CONVERT, KP_DC, ae_stats, KP_LIVEVIEW(dev));
    kp_hook(SG_SET_HD, KP_DC, on_sg_hd, KP_LIVEVIEW(dev));
    kp_hook(SG_SET_VD, KP_DC, on_sg_vd, KP_LIVEVIEW(dev));
}
