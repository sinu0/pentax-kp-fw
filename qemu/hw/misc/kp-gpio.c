/*
 * KP GPIO ports at 0xD0002000 (port of emu/soc/devices/gpio.py).
 *
 * Per port n (8 bits): PDR data +4n, DDR direction +0x100 (1 = output), EPCR,
 * PUDER and PUDCR plain storage. An output pin reads back what was written;
 * an input reads its level from `levels`: unconnected inputs idle high (the
 * buttons are active low), except the pins the boot decides on:
 * - board-ver: PB4 PB3 PA1 PA0 = version bits 3..0 (get_board_version 0x408f66dc);
 * - boot-pins: P0 bit 5, PD bit 1, P9 bit 1; 0 makes main jump to the SD Writer.
 * - held-pins (also settable at run time, as /machine property kp-gpio-held-pins): bit 0 P0 bit 5 (shutter full press),
 *   bit 1 PD bit 1 (AF/AE-L), bit 2 P9 bit 1 (card door): a set bit holds that pin low, for the SD Writer entry test.
 * P0 bit 6 (SRIC busy) reads 0; the mirror switches P3 bit 7 and P6 bit 2
 * read 0 (mirror and shutter at rest).
 */
#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "qapi/visitor.h"
#include "kp-regs.h"
#include "kp-ui.h"

#define TYPE_KP_GPIO "kp-gpio"
OBJECT_DECLARE_SIMPLE_TYPE(KpGpioState, KP_GPIO)

#define PORTS 32
#define P0 0x00
#define P3 0x0C
#define P6 0x18
#define P9 0x24
#define PA 0x28
#define PB 0x2C
#define PD 0x34

struct KpGpioState {
    SysBusDevice parent_obj;
    KpRegs regs;
    uint32_t board_ver;  /* property: strap pins, 0..15 */
    uint32_t boot_pins;  /* property: level of the boot-decision buttons */
    uint32_t held;       /* held-pins */
    uint8_t levels[PORTS];  /* input levels by port */
};

static uint64_t gpio_data(void *opaque, hwaddr off)
{
    KpGpioState *s = opaque;
    uint32_t ddr = s->regs.v[off + 0x100];

    return (s->regs.v[off] & ddr) | (s->levels[off / 4] & ~ddr & 0xFF);
}

static const KpReg gpio_table[] = {
    { 0x000, "PDR", .count = PORTS, .read = gpio_data },
    { 0x100, "DDR", .count = PORTS },
    { 0x200, "EPCR", .count = PORTS },
    { 0x300, "PUDER", .count = PORTS },
    { 0x400, "PUDCR", .count = PORTS },
};

/* For kp-keys: the key presses that are SoC pins (swr, afstart, flpop). */
void kp_gpio_set_level(unsigned port, uint8_t mask, bool high)
{
    Object *obj = object_resolve_path_type("", TYPE_KP_GPIO, NULL);

    if (obj) {
        uint8_t *level = &KP_GPIO(obj)->levels[port / 4];

        *level = high ? *level | mask : *level & ~mask;
    }
}

bool kp_gpio_get_level(unsigned port, uint8_t mask)
{
    Object *obj = object_resolve_path_type("", TYPE_KP_GPIO, NULL);

    return obj && (KP_GPIO(obj)->levels[port / 4] & mask);
}

/* Levels of the three boot pins from `held` (a set bit holds the pin low; a clear bit leaves the level to boot-pins). */
static void apply_held(KpGpioState *s, uint32_t released)
{
    static const struct { uint8_t port, mask; } pin[3] = { { P0, 0x20 }, { PD, 0x02 }, { P9, 0x02 } };

    for (int i = 0; i < 3; i++) {
        uint8_t *level = &s->levels[pin[i].port / 4];

        if (s->held >> i & 1) {
            *level &= ~pin[i].mask;
        } else if (released >> i & 1) {
            *level |= pin[i].mask;
        }
    }
}

static void gpio_held_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    KpGpioState *s = KP_GPIO(obj);

    uint32_t old = s->held;

    if (visit_type_uint32(v, name, &s->held, errp)) {
        apply_held(s, old & ~s->held);   /* a pin let go goes high again */
    }
}

static void gpio_held_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &KP_GPIO(obj)->held, errp);
}

static void kp_gpio_realize(DeviceState *dev, Error **errp)
{
    KpGpioState *s = KP_GPIO(dev);
    uint32_t ver = s->board_ver, boot = s->boot_pins & 1;

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-gpio", s, gpio_table,
                    ARRAY_SIZE(gpio_table), 0x1000);
    memset(s->levels, 0xFF, sizeof(s->levels));
    s->levels[PA / 4] = 0xFC | (ver & 3);
    s->levels[PB / 4] = 0xE7 | (ver >> 2 & 3) << 3;
    s->levels[P0 / 4] = 0x9F | boot << 5;
    s->levels[PD / 4] = 0xFD | boot << 1;
    s->levels[P9 / 4] = 0xFD | boot << 1;
    s->levels[P3 / 4] = 0x7F;
    s->levels[P6 / 4] = 0xFB;
    apply_held(s, 0);
    object_property_add_alias(qdev_get_machine(), "kp-gpio-held-pins", OBJECT(dev), "held-pins");
}

static const Property kp_gpio_props[] = {
    DEFINE_PROP_UINT32("board-ver", KpGpioState, board_ver, 4),
    DEFINE_PROP_UINT32("boot-pins", KpGpioState, boot_pins, 1),
};

static void kp_gpio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = kp_gpio_realize;
    device_class_set_props(dc, kp_gpio_props);
    object_class_property_add(oc, "held-pins", "uint32", gpio_held_get, gpio_held_set, NULL, NULL);
}

static const TypeInfo kp_gpio_info = {
    .name = TYPE_KP_GPIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpGpioState),
    .class_init = kp_gpio_class_init,
};

static void kp_gpio_register_types(void)
{
    type_register_static(&kp_gpio_info);
}

type_init(kp_gpio_register_types)
