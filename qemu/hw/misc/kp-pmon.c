/*
 * KP power monitor at 0xD0004000 (port of emu/soc/devices/pmon.py).
 * +0x04 bits 8..12 are the wake cause (default bit 9 = sw1, "PowerOnSwitch 2");
 * +0x0C low 16 bits 0x3215 mean the backup supply kept its contents.
 */
#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_PMON "kp-pmon"
OBJECT_DECLARE_SIMPLE_TYPE(KpPmonState, KP_PMON)

struct KpPmonState {
    SysBusDevice parent_obj;
    KpRegs regs;
    uint32_t wake;  /* property: wake cause bit */
};

static uint64_t pmon_wake(void *opaque, hwaddr off)
{
    KpPmonState *s = opaque;

    return s->regs.v[off] | 1u << s->wake;
}

static const KpReg pmon_table[] = {
    { 0x04, "WAKE", .read = pmon_wake },
    { 0x0C, "BACKUP", .reset = 0x3215 },
};

static void kp_pmon_realize(DeviceState *dev, Error **errp)
{
    KpPmonState *s = KP_PMON(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-pmon", s, pmon_table,
                    ARRAY_SIZE(pmon_table), 0x1000);
}

static const Property kp_pmon_props[] = {
    DEFINE_PROP_UINT32("wake", KpPmonState, wake, 9),
};

static void kp_pmon_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = kp_pmon_realize;
    device_class_set_props(dc, kp_pmon_props);
}

static const TypeInfo kp_pmon_info = {
    .name = TYPE_KP_PMON,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpPmonState),
    .class_init = kp_pmon_class_init,
};

static void kp_pmon_register_types(void)
{
    type_register_static(&kp_pmon_info);
}

type_init(kp_pmon_register_types)
