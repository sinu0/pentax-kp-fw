/*
 * `-M kp-devtest`: the KP display, key and GPIO devices and 64 MB of RAM at 0x40000000, without firmware.
 * For tests/test_qemu_ui.py (qtest accelerator: write registers and RAM, then QMP screendump / qom-set).
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "target/arm/cpu.h"
#include "kp-ui.h"
#include "kp-framesrc.h"

static char grabbed[16] = "0";
#define GRAB_ADDR 0x40100000

/* qom-set grab "WxH": the frame source's frame of that size goes to RAM at GRAB_ADDR; qom-get: bytes written, "0" for none */
static void kp_devtest_grab(Object *obj, const char *value, Error **errp)
{
    int w, h;
    GBytes *f;

    if (sscanf(value, "%dx%d", &w, &h) != 2 || !(f = kp_framesrc_frame(kp_framesrc_get(), w, h, KP_YUV420))) {
        strcpy(grabbed, "0");
        return;
    }
    address_space_write(&address_space_memory, GRAB_ADDR, MEMTXATTRS_UNSPECIFIED,
                        g_bytes_get_data(f, NULL), g_bytes_get_size(f));
    snprintf(grabbed, sizeof(grabbed), "%zu", g_bytes_get_size(f));
    g_bytes_unref(f);
}

static char *kp_devtest_grabbed(Object *obj, Error **errp)
{
    return g_strdup(grabbed);
}

static void kp_devtest_init(MachineState *machine)
{
    MemoryRegion *ram = g_new(MemoryRegion, 1);
    DeviceState *gpio = qdev_new("kp-gpio");

    cpu_create(ARM_CPU_TYPE_NAME("cortex-a9"));   /* qtest wants a first CPU; it never runs */
    memory_region_init_ram(ram, NULL, "kp-devtest.ram", 64 * 1024 * 1024, &error_fatal);
    memory_region_add_subregion(get_system_memory(), 0x40000000, ram);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(gpio), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(gpio), 0, 0xD0002000);
    kp_disp_create(0x200C0000, NULL, NULL);
    kp_keys_create(0xD0004008);
    kp_framesrc_create();
}

static void kp_devtest_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "KP display and key devices only (tests)";
    mc->init = kp_devtest_init;
    object_class_property_add_str(oc, "grab", kp_devtest_grabbed, kp_devtest_grab);
}

static const TypeInfo kp_devtest_type = {
    .name = MACHINE_TYPE_NAME("kp-devtest"),
    .parent = TYPE_MACHINE,
    .class_init = kp_devtest_class_init,
    .interfaces = arm_machine_interfaces,
};

static void kp_devtest_register_types(void)
{
    type_register_static(&kp_devtest_type);
}

type_init(kp_devtest_register_types)
