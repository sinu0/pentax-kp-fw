/*
 * KP real-time clock at 0xD0003000 (port of emu/soc/devices/rtc.py).
 * The clock does not run: it reads what was last written.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"

#define TYPE_KP_RTC "kp-rtc"
OBJECT_DECLARE_SIMPLE_TYPE(KpRtcState, KP_RTC)

struct KpRtcState {
    SysBusDevice parent_obj;
    KpRegs regs;
};

static uint64_t rtc_status(void *opaque, hwaddr off)
{
    KpRtcState *s = opaque;

    return (s->regs.v[off] & ~0x18) | 0xC0;  /* ready, time valid, not busy */
}

static const KpReg rtc_table[] = {
    { 0x00, "CTRL", .read = rtc_status },
    { 0x04, "R4" },
    { 0x10, "TIME" },
    { 0x14, "DATE", .reset = 26 << 24 | 4 },  /* 2026-01-01, a Thursday; kp-stub-files FAT_DATE is this day */
    { 0x24, "UNLOCK1" },
    { 0x28, "UNLOCK2" },
};

static void kp_rtc_realize(DeviceState *dev, Error **errp)
{
    KpRtcState *s = KP_RTC(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-rtc", s, rtc_table,
                    ARRAY_SIZE(rtc_table), 0x1000);
}

static void kp_rtc_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_rtc_realize;
}

static const TypeInfo kp_rtc_info = {
    .name = TYPE_KP_RTC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpRtcState),
    .class_init = kp_rtc_class_init,
};

static void kp_rtc_register_types(void)
{
    type_register_static(&kp_rtc_info);
}

type_init(kp_rtc_register_types)
