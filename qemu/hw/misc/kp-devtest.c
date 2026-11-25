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
}

static void kp_devtest_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "KP display and key devices only (tests)";
    mc->init = kp_devtest_init;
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
