/*
 * KP external interrupt unit at 0xFFF6F000 (emu/soc/devices/exiu.py is plain storage).
 * Offsets as the Socionext EXIU (Linux irq-sni-exiu.c). 32 input pins (GPIO in,
 * idle high: the firmware's unmasked level channels are all active low), 32
 * outputs to the GIC. A channel with its EDGE bit set latches the active edge
 * (LEVEL bit: 1 rising, 0 falling) until REQCLR; otherwise it follows the pin
 * (LEVEL: the active level). Output n = REQSTA bit n = request and not MASK.
 * The emulator needs the latch: the GIC drops a pulse on a level-sensitive SPI.
 */
#include "qemu/osdep.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_EXIU "kp-exiu"
OBJECT_DECLARE_SIMPLE_TYPE(KpExiuState, KP_EXIU)

struct KpExiuState {
    SysBusDevice parent_obj;
    KpRegs regs;
    uint32_t input;    /* pin levels */
    uint32_t latched;  /* edge requests */
    qemu_irq out[32];
};

#define MASK 0x00
#define REQSTA 0x08
#define RAWREQSTA 0x0C
#define LEVEL 0x14
#define EDGE 0x18

static void exiu_update(KpExiuState *s)
{
    uint32_t *v = s->regs.v, edge = v[EDGE];
    uint32_t raw = (s->latched & edge) | (~(s->input ^ v[LEVEL]) & ~edge);

    v[RAWREQSTA] = raw;
    v[REQSTA] = raw & ~v[MASK];
    for (int n = 0; n < 32; n++) {
        qemu_set_irq(s->out[n], v[REQSTA] >> n & 1);
    }
}

static void exiu_pin(void *opaque, int n, int level)
{
    KpExiuState *s = opaque;
    uint32_t bit = 1u << n, was = s->input & bit;

    s->input = level ? s->input | bit : s->input & ~bit;
    if (was != (s->input & bit) && !(s->input & bit) == !(s->regs.v[LEVEL] & bit)) {
        s->latched |= bit;  /* the active edge */
    }
    exiu_update(s);
}

static void exiu_write(void *opaque, hwaddr off, uint64_t val)
{
    KpExiuState *s = opaque;

    s->regs.v[off] = val;
    exiu_update(s);
}

static void exiu_clear(void *opaque, hwaddr off, uint64_t val)
{
    KpExiuState *s = opaque;

    s->latched &= ~val;
    exiu_update(s);
}

static const KpReg exiu_table[] = {
    { 0x00, "MASK", 0xFFFFFFFF, .write = exiu_write },  /* (inferred) all masked at reset, as Linux leaves it */
    { 0x04, "SRCSEL" },
    { 0x08, "REQSTA" },
    { 0x0C, "RAWREQSTA" },
    { 0x10, "REQCLR", .write = exiu_clear },
    { 0x14, "LEVEL", .write = exiu_write },
    { 0x18, "EDGE", .write = exiu_write },
    { 0x1C, "SIR" },
};

static void kp_exiu_realize(DeviceState *dev, Error **errp)
{
    KpExiuState *s = KP_EXIU(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-exiu", s, exiu_table,
                    ARRAY_SIZE(exiu_table), 0x1000);
    qdev_init_gpio_in(dev, exiu_pin, 32);
    for (int n = 0; n < 32; n++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->out[n]);
    }
    s->input = 0xFFFFFFFF;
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
