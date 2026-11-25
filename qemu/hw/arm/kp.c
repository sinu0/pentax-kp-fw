/*
 * Pentax KP (Milbeaut M-7M, 2x Cortex-A9) board.
 *
 * Level-2 emulator, see docs/qemu-plan.md (decision #27) in the pentax-kp-fw
 * repo. The memory map and device addresses are those of emu/soc/machine.py.
 *
 * Run (main.bin = unpacked/main.bin, loaded at 0x40000000; both cores reset
 * to 0x40300000 and the firmware parks CPU1 itself on MPIDR):
 *
 *   qemu-system-arm -M kp -kernel unpacked/main.bin -display none -monitor none \
 *       -serial stdio [-global kp-gpio.board-ver=4] [-global kp-pmon.wake=9]
 *
 * -serial is the debug UART (USIO channel 5).
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/cpu/a9mpcore.h"
#include "hw/misc/unimp.h"
#include "hw/sd/sdhci.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/system.h"
#include "target/arm/cpu.h"

#define KP_LOW_RAM_BASE 0x01000000   /* page table, vectors, exception stacks */
#define KP_LOW_RAM_SIZE 0x00100000
#define KP_RAM_BASE 0x40000000       /* main.bin is loaded at its start */
#define KP_RAM_ALIAS_BASE 0xC0000000 /* (inferred) the first 256 MB again */
#define KP_RAM_ALIAS_SIZE 0x10000000
#define KP_PERIPHBASE 0xF8100000
#define KP_RESET_PC 0x40300000       /* both cores; they branch on MPIDR */
#define KP_GIC_INTERNAL 32

/* Ranges the Python emulator maps as MMIO that reads 0 (emu/core.py MMIO). */
static const struct { hwaddr base, size; } kp_mmio[] = {
    { 0x20000000, 0x08000000 }, { 0x2C000000, 0x04000000 },
    { 0x31000000, 0x00100000 }, { 0x32000000, 0x02000000 },
    { 0x36000000, 0x03000000 }, { 0x3A000000, 0x02000000 },
    { 0x3F000000, 0x01000000 }, { 0xD0000000, 0x00100000 },
    { 0xF8000000, 0x00200000 }, { 0xFFE00000, 0x00200000 },
};

static ARMCPU *kp_cpus[2];

/*
 * TEMPORARY, until the firmware hook mechanism has a tap on Log::Log_Prepare's
 * return (0x40742388, as emu/soc/devices/usio.py): the firmware's log state
 * (0x41026540) must be told to send printf and every log level to the UART.
 * Log_Prepare stores its mutex handles at +0x3c.. : poll until one is there.
 */
#define KP_LOG_STATE 0x41026540
static QEMUTimer *kp_logpoke_timer;

static void kp_logpoke(void *opaque)
{
    uint32_t mutex;
    uint8_t on = 1, off = 0;

    address_space_read(&address_space_memory, KP_LOG_STATE + 0x3c,
                       MEMTXATTRS_UNSPECIFIED, &mutex, 4);
    if (!mutex) {
        timer_mod(kp_logpoke_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 200 * SCALE_US);
        return;
    }
    address_space_write(&address_space_memory, KP_LOG_STATE + 0x2A,
                        MEMTXATTRS_UNSPECIFIED, &on, 1);
    address_space_write(&address_space_memory, KP_LOG_STATE + 0x25,
                        MEMTXATTRS_UNSPECIFIED, &off, 1);
}

/*
 * CPU1 starts KP_CPU1_DELAY_NS of virtual time after CPU0. The DC releases it
 * (its wfe loop at 0x403001d4 polls the flag at 0x413ffff0) before its own log
 * ring (0x413b0010) is set up, and the CC's first log line writes into that
 * ring: with both cores free-running the CC wins and takes a data abort at
 * 0x40029fe4. The Python emulator ran CPU0 first by construction.
 * shortcut: a fixed delay, not the boot ROM's real release; replace it if a
 * firmware version needs another order.
 */
#define KP_CPU1_DELAY_NS (100 * SCALE_MS)
static QEMUTimer *kp_cpu1_timer;

static void kp_cpu1_start(void *opaque)
{
    CPUState *cs = CPU(kp_cpus[1]);

    /* Not arm_set_cpu_on(): its reset would drop the event the DC's SEV has already left. */
    kp_cpus[1]->power_state = PSCI_ON;
    cs->halted = 0;
    qemu_cpu_kick(cs);
}

static void kp_cpu_reset(void *opaque)
{
    CPUState *cs = CPU(opaque);

    cpu_reset(cs);
    cpu_set_pc(cs, KP_RESET_PC);
    if (cs->cpu_index == 1) {  /* reset left it powered off */
        timer_mod(kp_cpu1_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + KP_CPU1_DELAY_NS);
    }
}

static DeviceState *kp_map(const char *type, hwaddr base)
{
    DeviceState *dev = qdev_new(type);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base);
    return dev;
}

static void kp_plain(hwaddr base, uint32_t size)
{
    DeviceState *dev = qdev_new("kp-plain");

    qdev_prop_set_uint32(dev, "size", size);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base);
}

/* Connect output line `out` of dev to GIC interrupt id `id`. */
static void kp_wire(DeviceState *dev, int out, DeviceState *gic, int id)
{
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), out,
                       qdev_get_gpio_in(gic, id - KP_GIC_INTERNAL));
}

static void kp_init(MachineState *machine)
{
    MemoryRegion *sysmem = get_system_memory();
    MemoryRegion *low = g_new(MemoryRegion, 1);
    MemoryRegion *alias = g_new(MemoryRegion, 1);
    DeviceState *gic, *dev;

    memory_region_init_ram(low, NULL, "kp.lowram", KP_LOW_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(sysmem, KP_LOW_RAM_BASE, low);
    memory_region_add_subregion(sysmem, KP_RAM_BASE, machine->ram);
    memory_region_init_alias(alias, NULL, "kp.ram-alias", machine->ram, 0,
                             KP_RAM_ALIAS_SIZE);
    memory_region_add_subregion(sysmem, KP_RAM_ALIAS_BASE, alias);

    for (int i = 0; i < machine->smp.cpus; i++) {
        Object *cpuobj = object_new(machine->cpu_type);

        object_property_set_int(cpuobj, "reset-cbar", KP_PERIPHBASE, &error_fatal);
        if (i == 1) {
            object_property_set_bool(cpuobj, "start-powered-off", true, &error_fatal);
        }
        qdev_realize(DEVICE(cpuobj), NULL, &error_fatal);
        kp_cpus[i] = ARM_CPU(cpuobj);
    }

    gic = qdev_new(TYPE_A9MPCORE_PRIV);
    qdev_prop_set_uint32(gic, "num-cpu", machine->smp.cpus);
    qdev_prop_set_uint32(gic, "num-irq", 256);  /* the firmware hardcodes 8 enable words */
    sysbus_realize_and_unref(SYS_BUS_DEVICE(gic), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 0, KP_PERIPHBASE);
    for (int i = 0; i < machine->smp.cpus; i++) {
        DeviceState *cpudev = DEVICE(kp_cpus[i]);

        sysbus_connect_irq(SYS_BUS_DEVICE(gic), i, qdev_get_gpio_in(cpudev, ARM_CPU_IRQ));
        sysbus_connect_irq(SYS_BUS_DEVICE(gic), machine->smp.cpus + i,
                           qdev_get_gpio_in(cpudev, ARM_CPU_FIQ));
    }
    sysbus_create_simple("l2x0", KP_PERIPHBASE + 0x2000, NULL);

    for (int i = 0; i < ARRAY_SIZE(kp_mmio); i++) {
        char *name = g_strdup_printf("kp.mmio.%08" HWADDR_PRIx, kp_mmio[i].base);

        create_unimplemented_device(name, kp_mmio[i].base, kp_mmio[i].size);
    }

    dev = kp_map("kp-timer32", 0x2C011000);
    for (int n = 0; n < 8; n++) {
        kp_wire(dev, n, gic, 128 + n);
    }
    kp_wire(dev, 8, gic, 200);
    kp_wire(dev, 9, gic, 201);

    dev = qdev_new("kp-usio");
    qdev_prop_set_chr(dev, "chardev", serial_hd(0));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0x2C090000);
    kp_wire(dev, 2 * 5, gic, 206);      /* debug UART: RX, TX */
    kp_wire(dev, 2 * 5 + 1, gic, 207);

    dev = kp_map("kp-ipcu", 0xFFF50000);
    for (int u = 0; u < 16; u++) {
        kp_wire(dev, u, gic, 48 + u);
    }

    kp_map("kp-gpio", 0xD0002000);
    kp_map("kp-rtc", 0xD0003000);
    kp_map("kp-pmon", 0xD0004000);
    kp_map("kp-exiu", 0xFFF6F000);
    kp_map("kp-mxic", 0x20010000);
    kp_map("kp-i2c", 0x2C013000);
    kp_map("kp-nandglue", 0x3F000000);
    kp_plain(0xD0000000, 0x100);
    kp_plain(0xD0001000, 0x100);
    kp_plain(0x31000000, 0x10);
    kp_plain(0x2C012000, 0x1000);
    kp_plain(0x24130000, 0x1000);

    /* SD host, no card: PRESENT_STATE bit 16 stays clear. SDMA, high speed, ADMA2, 50 MHz, 3.3/3.0/1.8 V. */
    dev = qdev_new(TYPE_SYSBUS_SDHCI);
    qdev_prop_set_uint64(dev, "capareg",
                         0x07ull << 24 | 1 << 22 | 1 << 21 | 1 << 19 | 50 << 8 | 0x20);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0x36000000);

    /* Firmware function hooks (milestone Q1, separate device file and patch): create the hook device here. */

    if (machine->kernel_filename) {
        if (load_image_targphys(machine->kernel_filename, KP_RAM_BASE,
                                machine->ram_size, &error_fatal) < 0) {
            exit(1);
        }
    }
    kp_cpu1_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, kp_cpu1_start, NULL);
    kp_logpoke_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, kp_logpoke, NULL);
    timer_mod(kp_logpoke_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCALE_MS);
    for (int i = 0; i < machine->smp.cpus; i++) {
        qemu_register_reset(kp_cpu_reset, kp_cpus[i]);
    }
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
