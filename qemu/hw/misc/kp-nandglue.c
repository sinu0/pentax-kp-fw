/*
 * KP NAND glue block at 0x3F000000 (port of NandGlue in emu/soc/devices/top.py).
 *
 * The block the NAND driver powers up first (0x40332184): bits 16 and 8 of +0
 * follow enable bit 0, in both directions. `main` sets +0x40 bit 7. A write to
 * +0x0c completes the controller's reset (kp-nandc.c), as in the Python model.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"
#include "kp-nand.h"

#define TYPE_KP_NANDGLUE "kp-nandglue"
OBJECT_DECLARE_SIMPLE_TYPE(KpNandGlueState, KP_NANDGLUE)

struct KpNandGlueState {
    SysBusDevice parent_obj;
    KpRegs regs;
};

static uint64_t glue_ctrl(void *opaque, hwaddr off)
{
    KpNandGlueState *s = opaque;
    uint32_t v = s->regs.v[off];

    return (v & 1) ? v | 0x10100 : v & ~0x10100;
}

/* The reset register completes the NAND controller's reset (nandc.py reset_done); no board wiring needed. */
static void glue_reset(void *opaque, hwaddr off, uint64_t val)
{
    KpNandGlueState *s = opaque;
    Object *nandc = object_resolve_path_type("", TYPE_KP_NANDC, NULL);

    s->regs.v[off] = val;
    if (nandc) {
        kp_nandc_reset_done(DEVICE(nandc));
    }
}

static const KpReg glue_table[] = {
    { 0x00, "CTRL", .read = glue_ctrl },
    { 0x08, "CTRL8" },
    { 0x0C, "RESET", .write = glue_reset },
    { 0x40, "CTRL40" },
};

static void kp_nandglue_realize(DeviceState *dev, Error **errp)
{
    KpNandGlueState *s = KP_NANDGLUE(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-nandglue", s,
                    glue_table, ARRAY_SIZE(glue_table), 0x100);
}

static void kp_nandglue_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_nandglue_realize;
}

static const TypeInfo kp_nandglue_info = {
    .name = TYPE_KP_NANDGLUE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpNandGlueState),
    .class_init = kp_nandglue_class_init,
};

static void kp_nandglue_register_types(void)
{
    type_register_static(&kp_nandglue_info);
}

type_init(kp_nandglue_register_types)
