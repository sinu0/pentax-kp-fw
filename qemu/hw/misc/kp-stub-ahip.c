/*
 * AHIP, the image analysis engine at 0x24140000 (GIC 80): frame motion for the movie shake reduction and face detection.
 * The model answers the driver at 0x403E4B90..0x403E6CA0 and finds nothing: no motion, no face. Without it the firmware's
 * MovieShakeReductionService never runs and live view waits for its stop for ever at the end of a recording.
 * Registers: +0x400 bit 8 reset, clears itself; +0x40C version 0x221; +0x410 interrupt enable, +0x414 clear, +0x418 status: bit 9 frame start, 17 detector
 * done (+0x10 bit 0 runs it; +0x58, +0x5C faces), 18 motion buffer and 19 motion result done (+0x100 bit 0; five regions
 * of 0x28 bytes, results from +0x11C), 20 picture scaled (+0x200 bit 0).
 * shortcut: a fixed 60 Hz frame tick, not the live-view VSYNC, and no real analysis; faces come from kp-stub-face.c, a motion
 * needs a result here.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "qemu/timer.h"
#include "system/reset.h"
#include "kp-hook.h"

#define TYPE_KP_AHIP "kp-ahip"
OBJECT_DECLARE_SIMPLE_TYPE(KpAhipState, KP_AHIP)

#define AHIP_GIC 80
#define FRAME_NS 16683333
#define DETECT 0x10
#define MOTION 0x100
#define SCALE 0x200
#define CONTROL 0x400
#define RESET 0x100
#define VERSION 0x40C
#define ENABLE 0x410
#define CLEAR 0x414
#define STATUS 0x418
#define MOTION_BUF 0x46C

struct KpAhipState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    qemu_irq irq;
    QEMUTimer *timer;
    uint32_t r[0x1000 / 4];
};

static bool running(KpAhipState *s)
{
    return s->r[ENABLE / 4] && ((s->r[MOTION / 4] | s->r[SCALE / 4] | s->r[DETECT / 4]) & 1);
}

static void update(KpAhipState *s)
{
    qemu_set_irq(s->irq, (s->r[STATUS / 4] & s->r[ENABLE / 4]) != 0);
    if (running(s) && !timer_pending(s->timer)) {
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + FRAME_NS);
    }
}

static void frame(void *opaque)
{
    KpAhipState *s = opaque;

    if (running(s)) {
        s->r[STATUS / 4] |= 0x200 | (s->r[MOTION / 4] & 1 ? 0x80000 | (s->r[MOTION_BUF / 4] ? 0x40000 : 0) : 0) |
                            (s->r[SCALE / 4] & 1 ? 0x100000 : 0) | (s->r[DETECT / 4] & 1 ? 0x20000 : 0);
    }
    update(s);
}

static uint64_t ahip_read(void *opaque, hwaddr off, unsigned size)
{
    return KP_AHIP(opaque)->r[off / 4];
}

static void ahip_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    KpAhipState *s = opaque;

    if (off == CLEAR) {
        s->r[STATUS / 4] &= ~v;
    } else if (off != STATUS && off != VERSION) {
        s->r[off / 4] = off == CONTROL ? v & ~RESET : v;
    }
    update(s);
}

static const MemoryRegionOps ahip_ops = {
    .read = ahip_read,
    .write = ahip_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void ahip_reset(void *opaque)   /* a power cycle: a running engine must not interrupt the next boot */
{
    KpAhipState *s = opaque;

    memset(s->r, 0, sizeof(s->r));
    s->r[VERSION / 4] = 0x221;
    timer_del(s->timer);
    update(s);
}

static void kp_ahip_realize(DeviceState *dev, Error **errp)
{
    KpAhipState *s = KP_AHIP(dev);

    memory_region_init_io(&s->mr, OBJECT(s), &ahip_ops, s, "kp-ahip", sizeof(s->r));
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mr);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, frame, s);
    qemu_register_reset(ahip_reset, s);
}

static void kp_ahip_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_ahip_realize;
}

static const TypeInfo kp_ahip_types[] = {
    {
        .name = TYPE_KP_AHIP,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(KpAhipState),
        .class_init = kp_ahip_class_init,
    },
};
DEFINE_TYPES(kp_ahip_types)

void kp_stub_ahip_init(void)
{
    DeviceState *dev = qdev_new(TYPE_KP_AHIP);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0x24140000);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, kp_irq(AHIP_GIC));
}
