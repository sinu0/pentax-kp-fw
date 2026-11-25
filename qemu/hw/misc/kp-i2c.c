/*
 * KP I2C master at 0x2C013000 (port of CcI2c in emu/soc/devices/cc_periph.py;
 * F_I2C layout: BCR +0, BSR +4), the CC's electronic level sensor, address 0x1c.
 *
 * ElectronicLevelService spins at 0x400b62ec until BCR.INT after every byte
 * and treats BSR bit 4 (no acknowledge) and bit 5 (arbitration lost) as
 * errors. No chip is modelled behind the bus: a transfer completes at once
 * and reads 0. Only the CC (CPU1) reads BCR as ready; the DC reads 0.
 */
#include "qemu/osdep.h"
#include "hw/core/cpu.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_I2C "kp-i2c"
OBJECT_DECLARE_SIMPLE_TYPE(KpI2cState, KP_I2C)

#define BCR_INT 1
#define BCR_BER 0x80

struct KpI2cState {
    SysBusDevice parent_obj;
    KpRegs regs;
};

static uint64_t i2c_control(void *opaque, hwaddr off)
{
    KpI2cState *s = opaque;

    if (!current_cpu || current_cpu->cpu_index == 0) {
        return 0;
    }
    return (s->regs.v[off] & ~BCR_BER) | BCR_INT;
}

static const KpReg i2c_table[] = {
    { 0x00, "BCR", .read = i2c_control },
    { 0x04, "BSR" },
};

static void kp_i2c_realize(DeviceState *dev, Error **errp)
{
    KpI2cState *s = KP_I2C(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-i2c", s, i2c_table,
                    ARRAY_SIZE(i2c_table), 0x100);
}

static void kp_i2c_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_i2c_realize;
}

static const TypeInfo kp_i2c_info = {
    .name = TYPE_KP_I2C,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpI2cState),
    .class_init = kp_i2c_class_init,
};

static void kp_i2c_register_types(void)
{
    type_register_static(&kp_i2c_info);
}

type_init(kp_i2c_register_types)
