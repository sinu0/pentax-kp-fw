/*
 * Rectangle engine (0x200D0000) at function level: fills and copies of 8-bit planes (port of
 * emu/soc/stubs/dma.py; notes there). The rectangle moves in guest memory where TransRectService::
 * TransRectProcess would write the engine's trigger, and the interrupt rises at once. shortcut: the
 * column pattern is not applied, the X-DMAC driver is not covered (debug commands only).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define START 0x40433DAC          /* in TransRectService::TransRectProcess(this, channel, job): r4 = job, r6 = channel */
#define FILL_RECT_IIP 0x403B1B00  /* FrameOperationPipeService::FillRectIip(this, param) */
#define INT_ENABLE 0x405F0DA0     /* read 0x200d0004 */
#define INT_FLAGS 0x405F0DB0      /* read 0x200d0008 */
#define INT_CLEAR 0x405F0DC0      /* write 0x200d0008 */
#define IRQ 90
#define DONE0 0x01
#define DONE1 0x10
#define JOB_COPY_ALIGNED 6
#define JOB_COPY 1
#define JOB_FILL 7

static uint32_t flags;

static uint16_t r16(ARMCPU *cpu, uint32_t addr)
{
    uint16_t v = 0;

    kp_read(cpu, addr, &v, 2);
    return le16_to_cpu(v);
}

/* job: +0 type, +4 source, +8 destination, halfwords +0xc width, height, source pitch, destination pitch,
 * source x, y, destination x, y, +0x1c fill value; +0x20 row period, +0x28 row pattern (first row in bit 31, 1 = taken) */
static bool start(ARMCPU *cpu, void *opaque)
{
    uint32_t job = cpu->env.regs[4];
    uint8_t kind;
    uint32_t src = kp_r32(cpu, job + 4), dst = kp_r32(cpu, job + 8), pattern = kp_r32(cpu, job + 0x28);
    unsigned width = r16(cpu, job + 0xC), height = r16(cpu, job + 0xE), spitch = r16(cpu, job + 0x10),
             dpitch = r16(cpu, job + 0x12), sx = r16(cpu, job + 0x14), sy = r16(cpu, job + 0x16),
             dx = r16(cpu, job + 0x18), dy = r16(cpu, job + 0x1A), period = r16(cpu, job + 0x20);
    g_autofree uint8_t *row = g_malloc(width);

    kp_read(cpu, job, &kind, 1);
    if (kind != JOB_COPY && kind != JOB_COPY_ALIGNED && kind != JOB_FILL) {
        kp_log("dma: rectangle job type %u is not modelled, nothing moved\n", kind);
        height = 0;
    }
    for (unsigned r = 0, source = 0; r < height; r++, source++) {
        while (pattern && period && !(pattern >> (31 - source % period) & 1)) {
            source++;
        }
        if (kind == JOB_FILL) {
            memset(row, r16(cpu, job + 0x1C) & 0xFF, width);
        } else {
            kp_read(cpu, src + spitch * (sy + source) + sx, row, width);
        }
        kp_write(cpu, dst + dpitch * (dy + r) + dx, row, width);
    }
    flags |= cpu->env.regs[6] ? DONE1 : DONE0;
    qemu_set_irq(kp_irq(IRQ), 1);
    return false;
}

/* param: +0 descriptor, +4 Y, Cb, Cr (halfwords); descriptor: +0 sampling (2 = 4:2:0), +4 luma, +8 chroma,
 * halfwords +0x10 width, height, pitch, (rows), x, y */
static bool fill_rect_iip(ARMCPU *cpu, void *opaque)
{
    uint32_t param = kp_arg(cpu, 1), desc = kp_r32(cpu, param);
    uint8_t samp;
    uint32_t luma = kp_r32(cpu, desc + 4), chroma = kp_r32(cpu, desc + 8);
    unsigned width = r16(cpu, desc + 0x10), height = r16(cpu, desc + 0x12), pitch = r16(cpu, desc + 0x14),
             x = r16(cpu, desc + 0x18), y = r16(cpu, desc + 0x1A), rows;
    g_autofree uint8_t *yrow = g_malloc(width), *crow = g_malloc(width);

    kp_read(cpu, desc, &samp, 1);
    rows = samp == 2 ? 2 : 1;
    memset(yrow, r16(cpu, param + 4) & 0xFF, width);
    for (unsigned r = 0; r < height; r++) {
        kp_write(cpu, luma + (y + r) * pitch + x, yrow, width);
    }
    for (unsigned i = 0; i < width / 2; i++) {
        crow[2 * i] = r16(cpu, param + 6) & 0xFF;
        crow[2 * i + 1] = r16(cpu, param + 8) & 0xFF;
    }
    for (unsigned r = 0; r < height / rows; r++) {
        kp_write(cpu, chroma + (y / rows + r) * pitch + x, crow, width / 2 * 2);
    }
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool enable(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, DONE0 | DONE1);
}

static bool get_flags(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, flags);
}

static bool clear(ARMCPU *cpu, void *opaque)
{
    flags &= ~kp_arg(cpu, 1);
    if (!flags) {
        qemu_set_irq(kp_irq(IRQ), 0);
    }
    return kp_jump(cpu, cpu->env.regs[14]);
}

void kp_stub_dma_init(void)
{
    kp_hook(START, KP_DC, start, NULL);
    kp_hook(FILL_RECT_IIP, KP_DC, fill_rect_iip, NULL);
    kp_hook(INT_ENABLE, KP_DC, enable, NULL);
    kp_hook(INT_FLAGS, KP_DC, get_flags, NULL);
    kp_hook(INT_CLEAR, KP_DC, clear, NULL);
}
