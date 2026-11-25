/*
 * Pentax KP (Milbeaut M-7M, 2x Cortex-A9) board.
 *
 * Level-2 emulator, see docs/qemu-plan.md (decision #27) in the
 * pentax-kp-fw repo. Milestone Q0: empty machine, RAM only.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "system/address-spaces.h"
#include "target/arm/cpu-qom.h"

#define KP_RAM_BASE 0x40000000

static void kp_init(MachineState *machine)
{
    memory_region_add_subregion(get_system_memory(), KP_RAM_BASE,
                                machine->ram);
}

static void kp_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Pentax KP (Milbeaut M-7M, 2x Cortex-A9)";
    mc->init = kp_init;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a9");
    mc->max_cpus = 2;
    mc->default_cpus = 2;
    mc->default_ram_size = 1 * GiB;
    mc->default_ram_id = "kp.ram";
}

static const TypeInfo kp_machine_type = {
    .name = MACHINE_TYPE_NAME("kp"),
    .parent = TYPE_MACHINE,
    .class_init = kp_machine_class_init,
    .interfaces = arm_machine_interfaces,
};

static void kp_register_types(void)
{
    type_register_static(&kp_machine_type);
}

type_init(kp_register_types)
