/*
 * KP blocks that are plain storage (ports of chip_top, clock, gpv, pwm,
 * mxic and mxic_tables in emu/soc/devices/top.py, pwm.py, mxic.py).
 *
 * kp-plain: `size` bytes of storage, read back as written, accessed in any size.
 * kp-mxic: bus arbiter at 0x20010000 (im_mxic.c). Plain storage; after a
 *   configuration write the driver polls +0x24 bit 0 until it is set.
 */
#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_PLAIN "kp-plain"
#define TYPE_KP_MXIC "kp-mxic"
OBJECT_DECLARE_SIMPLE_TYPE(KpPlainState, KP_PLAIN)

struct KpPlainState {
    SysBusDevice parent_obj;
    KpRegs regs;
    uint32_t size;  /* property: bytes, a multiple of 4 */
};

/* Storage per byte offset; a write of any size replaces the value at its offset. */
static const KpReg plain_table[] = {
    { 0x0, "R", .count = 0x4000, .step = 1 },
};

static const KpReg mxic_table[] = {
    { 0x00, "R", .count = 9 },
    { 0x24, "READY", .reset = 1, .write = kp_write_ignore },
    { 0x28, "R", .count = 0x3F6 },
};

static void plain_realize(DeviceState *dev, Error **errp)
{
    KpPlainState *s = KP_PLAIN(dev);
    bool mxic = object_dynamic_cast(OBJECT(dev), TYPE_KP_MXIC);

    kp_regs_init(&s->regs, OBJECT(dev), mxic ? "kp-mxic" : "kp-plain", s,
                 mxic ? mxic_table : plain_table,
                 mxic ? ARRAY_SIZE(mxic_table) : ARRAY_SIZE(plain_table),
                 mxic ? 0x1000 : s->size);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->regs.iomem);
}

static const Property plain_props[] = {
    DEFINE_PROP_UINT32("size", KpPlainState, size, 0x1000),
};

static void plain_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = plain_realize;
    device_class_set_props(dc, plain_props);
}

static const TypeInfo plain_types[] = {
    {
        .name = TYPE_KP_PLAIN,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(KpPlainState),
        .class_init = plain_class_init,
    },
    {
        .name = TYPE_KP_MXIC,
        .parent = TYPE_KP_PLAIN,
    },
};

DEFINE_TYPES(plain_types)
