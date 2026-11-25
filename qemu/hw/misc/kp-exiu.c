/*
 * KP external interrupt unit at 0xFFF6F000 (port of emu/soc/devices/exiu.py).
 * Plain storage; offsets match the Socionext EXIU. qemu-expeed's EXIU is the
 * base for a real model when the firmware needs interrupts through it.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_EXIU "kp-exiu"
OBJECT_DECLARE_SIMPLE_TYPE(KpExiuState, KP_EXIU)

struct KpExiuState {
    SysBusDevice parent_obj;
    KpRegs regs;
};

static const KpReg exiu_table[] = {
    { 0x00, "MASK" },
    { 0x04, "SRCSEL" },
    { 0x08, "REQSTA" },
    { 0x0C, "RAWREQSTA" },
    { 0x10, "REQCLR", .write = kp_write_ignore },
    { 0x14, "LEVEL" },
    { 0x18, "EDGE" },
    { 0x1C, "SIR" },
};

static void kp_exiu_realize(DeviceState *dev, Error **errp)
{
    KpExiuState *s = KP_EXIU(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-exiu", s, exiu_table,
                    ARRAY_SIZE(exiu_table), 0x1000);
}

static void kp_exiu_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_exiu_realize;
}

static const TypeInfo kp_exiu_info = {
    .name = TYPE_KP_EXIU,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpExiuState),
    .class_init = kp_exiu_class_init,
};

static void kp_exiu_register_types(void)
{
    type_register_static(&kp_exiu_info);
}

type_init(kp_exiu_register_types)
