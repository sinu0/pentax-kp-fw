/*
 * Pentax KP (Milbeaut M-7M, 2x Cortex-A9) board.
 *
 * Level-2 emulator, see docs/qemu-plan.md (decision #27) in the pentax-kp-fw
 * repo. The memory map and device addresses are those of emu/soc/machine.py.
 * The Python level-2 emulator (emu/soc) was retired by decision #38: the
 * "port of emu/soc/..." notes in qemu/hw point into git history before 9c9ca16
 * (`git show 9c9ca16^:emu/soc/<path>`); the shared pieces live in emu/kp/.
 *
 * Run (main.bin = unpacked/main.bin, loaded at 0x40000000; both cores reset
 * to 0x40300000 and the firmware parks CPU1 itself on MPIDR):
 *
 *   qemu-system-arm -M kp -kernel unpacked/main.bin -display none -monitor none \
 *       -serial stdio [-global kp-gpio.board-ver=4] [-global kp-pmon.wake=9]
 *
 * -serial is the debug UART (USIO channel 5). -M kp,turbo=K, or qom-set /machine turbo K at run time: guest time
 * runs K times faster (every timer is on QEMU_CLOCK_VIRTUAL) and the CPUs do not, for tests that wait on firmware
 * timeouts; with icount, K is rounded down to a power of two and multiplies the ns per instruction.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "exec/icount.h"
#include "qapi/visitor.h"
#include "system/cpu-timers.h"
#include "chardev/char.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "hw/cpu/a9mpcore.h"
#include "hw/misc/unimp.h"
#include "hw/sd/sdhci.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/system.h"
#include "target/arm/cpu.h"
#include "hw/misc/kp-hook.h"
#include "hw/misc/kp-nand.h"
#include "hw/misc/kp-liveview.h"
#include "hw/misc/kp-ui.h"

#define KP_LOW_RAM_BASE 0x01000000   /* page table, vectors, exception stacks */
#define KP_LOW_RAM_SIZE 0x00100000
#define KP_RAM_BASE 0x40000000       /* main.bin is loaded at its start */
#define KP_RAM_ALIAS_BASE 0xC0000000 /* (inferred) the first 256 MB again */
#define KP_RAM_ALIAS_SIZE 0x10000000
#define KP_PERIPHBASE 0xF8100000
#define KP_RESET_PC 0x40300000       /* both cores; they branch on MPIDR */
#define KP_GIC_INTERNAL 32

/*
 * Emulator link (kp-hostlink.c, docs/usb-live.md "Emulator link"): the mailbox sits in the 0x3A000000 device section
 * the firmware's page table maps, where the SoC has nothing (DMA is at 0x3B000000). The agent touches it only after
 * it found the marker in RAM (the top 16 bytes of the KPHB app slots, past the loader at 0x48F00000; the firmware
 * never uses 0x44CC0000..0x5F400000) and C:\KPHB\HOSTLINK.ON. Its chardev is `-chardev socket,id=hostlink,...`.
 */
#define KP_HOSTLINK_BASE 0x3BFF0000
#define KP_HOSTLINK_MARK 0x48FFFFF0
static const char kp_hostlink_mark[16] = "KPHB QEMU LINK1";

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
 * Tap on Log::Log_Prepare's return (as emu/soc/devices/usio.py): from here on
 * the firmware's log state sends printf and every log level to the UART.
 */
#define KP_LOG_PREPARE_RET 0x40742388
#define KP_LOG_STATE 0x41026540

static bool kp_log_to_uart(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, KP_LOG_STATE + 0x2A, 1);
    kp_w8(cpu, KP_LOG_STATE + 0x25, 0);
    return false;
}

/*
 * Both cores run from reset; the firmware parks CPU1 itself (its wfe loop at
 * 0x403001d4 polls the flag at 0x413ffff0). The DC releases it a few ms before
 * it sets up the CC's log ring (0x413b0000, buffer pointer at +0x10), and the
 * CC's first log line writes into that ring: if the CC gets there first it
 * takes a data abort at 0x40029fe4 (seen with the DC's thread stalled 50 ms).
 * The Python emulator only avoids it by running CPU0 first in each quantum.
 * Here the CC waits at the entry of its ring writer until the ring has a buffer.
 */
#define KP_CC_RING_WRITE 0x40029EAC  /* (entry) */
#define KP_CC_RING_PTR 0x40201EE4    /* -> the ring; its buffer pointer at +0x10 */

static bool kp_cc_ring_wait(ARMCPU *cpu, void *opaque)
{
    uint32_t ring = kp_r32(cpu, KP_CC_RING_PTR);

    return !(ring && kp_r32(cpu, ring + 0x10)) && kp_wait(cpu, KP_CC_RING_WRITE);
}

/*
 * The DC's Log task (FUN_407434d0) polls that ring without the inter-core lock, and the CC's writer (FUN_40029EAC)
 * moves the write index before it stores each byte. On the SoC the CC writes an entry in well under a microsecond;
 * a vCPU stopped inside one (its time slice under thread=single, a host preemption under MTTCG) let the DC format a
 * half-written entry: strcmp(NULL, "OVF") at 0x4074867c on its task name, or a stale pointer as DFAR. While the CC
 * holds the lock (IPCU mailbox 2 SRC = 0x8000, the CC's value; the DC's is 0x4000) the Log task takes its own
 * empty-ring path, a 10 ms sleep and a new poll (a spin here would starve the DC's lower tasks).
 */
#define KP_DC_LOG_POLL 0x40743524    /* ldrd of the ring's read and write index */
#define KP_DC_LOG_SLEEP 0x40743514   /* mov r0, #10; bl FUN_4074036c (dly_tsk); back to the poll */
#define KP_IPCU_LOCK 0xFFF50200
#define KP_CC_LOCKED 0x8000

static bool kp_dc_log_wait(ARMCPU *cpu, void *opaque)
{
    return kp_r32(cpu, KP_IPCU_LOCK) == KP_CC_LOCKED && kp_jump(cpu, KP_DC_LOG_SLEEP);
}

/*
 * qom-set /machine cc-log-stall MS (tests/test_qemu_log_ring.py): the CC's next log entry stops for MS of guest
 * time between moving the ring's write index and storing its first byte, as a vCPU descheduled there would.
 */
#define KP_CC_RING_BYTE 0x40029FE4   /* strb of a header byte, after the str of the write index */
static uint32_t kp_cc_log_stall;
static int64_t kp_cc_log_stall_end;

static bool kp_cc_log_stall_wait(ARMCPU *cpu, void *opaque)
{
    if (kp_cc_log_stall) {
        kp_log("cc-log-stall: %u ms\n", kp_cc_log_stall);
        kp_cc_log_stall_end = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + kp_cc_log_stall * SCALE_MS;
        kp_cc_log_stall = 0;
    }
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < kp_cc_log_stall_end && kp_wait(cpu, KP_CC_RING_BYTE);
}

static void kp_visit_stall(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &kp_cc_log_stall, errp);  /* get and set */
}

static void kp_cpu_reset(void *opaque)
{
    CPUState *cs = CPU(opaque);

    cpu_reset(cs);
    cpu_set_pc(cs, KP_RESET_PC);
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

static bool kp_boot_nand;  /* -machine kp,boot-nand=on: load main from the NAND model, as the boot ROM would */

static bool kp_get_boot_nand(Object *obj, Error **errp)
{
    return kp_boot_nand;
}

static void kp_set_boot_nand(Object *obj, bool value, Error **errp)
{
    kp_boot_nand = value;
}

static char *kp_flash;     /* -machine kp,flash=FILE: the NAND sector store kept between runs (default: a new temporary one) */
static char *kp_sdcard;    /* -machine kp,sdcard=DIR: host directory served as drive C: (as `--set sdcard=DIR`) */
static char *kp_photo;     /* -machine kp,photo=PICTURE: what a shot develops (default: the live-view frame, else logo:) */

static uint32_t kp_turbo = 1;   /* -machine kp,turbo=K */
static bool kp_ready;           /* the clocks are configured: a new turbo takes effect at once */

static void kp_apply_turbo(void)
{
    if (icount_enabled()) {
        icount_set_turbo(31 - __builtin_clz(kp_turbo));
    } else {
        cpu_set_clock_scale(kp_turbo);
    }
}

static void kp_get_turbo(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &kp_turbo, errp);
}

static void kp_set_turbo(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t k;

    if (!visit_type_uint32(v, name, &k, errp)) {
        return;
    }
    if (k < 1 || k > 1000) {
        error_setg(errp, "turbo must be 1..1000");
        return;
    }
    kp_turbo = k;
    if (kp_ready) {
        kp_apply_turbo();
    }
}

static char *kp_get_flash(Object *obj, Error **errp)
{
    return g_strdup(kp_flash);
}

static void kp_set_flash(Object *obj, const char *value, Error **errp)
{
    g_free(kp_flash);
    kp_flash = g_strdup(value);
}

static char *kp_get_sdcard(Object *obj, Error **errp)
{
    return g_strdup(kp_sdcard);
}

static void kp_set_sdcard(Object *obj, const char *value, Error **errp)
{
    g_free(kp_sdcard);
    kp_sdcard = g_strdup(value);
}

static char *kp_get_photo(Object *obj, Error **errp)
{
    return g_strdup(kp_photo);
}

static void kp_set_photo(Object *obj, const char *value, Error **errp)
{
    g_free(kp_photo);
    kp_photo = g_strdup(value);
}

static void kp_init(MachineState *machine)
{
    MemoryRegion *sysmem = get_system_memory();
    MemoryRegion *low = g_new(MemoryRegion, 1);
    MemoryRegion *alias = g_new(MemoryRegion, 1);
    DeviceState *gic, *exiu, *dev, *gpio, *nandc, *usio;

    kp_ready = true;
    if (kp_turbo > 1) {
        kp_apply_turbo();
    }
    memory_region_init_ram(low, NULL, "kp.lowram", KP_LOW_RAM_SIZE, &error_fatal);
    memory_region_add_subregion(sysmem, KP_LOW_RAM_BASE, low);
    memory_region_add_subregion(sysmem, KP_RAM_BASE, machine->ram);
    memory_region_init_alias(alias, NULL, "kp.ram-alias", machine->ram, 0,
                             KP_RAM_ALIAS_SIZE);
    memory_region_add_subregion(sysmem, KP_RAM_ALIAS_BASE, alias);

    for (int i = 0; i < machine->smp.cpus; i++) {
        Object *cpuobj = object_new(machine->cpu_type);

        object_property_set_int(cpuobj, "reset-cbar", KP_PERIPHBASE, &error_fatal);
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
    for (int ch = 0; ch < 5; ch++) {    /* RX, TX: both go to the channel's one handler (docs/mmio.md) */
        kp_wire(dev, 2 * ch, gic, 162 + 2 * ch);
        kp_wire(dev, 2 * ch + 1, gic, 163 + 2 * ch);
    }
    kp_wire(dev, 2 * 5, gic, 206);      /* debug UART: RX, TX */
    kp_wire(dev, 2 * 5 + 1, gic, 207);
    usio = dev;

    dev = qdev_new("kp-ipcu");
    object_property_add_child(qdev_get_machine(), "kp-ipcu", OBJECT(dev));   /* its counters, for tests */
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xFFF50000);
    for (int u = 0; u < 16; u++) {
        kp_wire(dev, u, gic, 48 + u);
    }

    gpio = kp_map("kp-gpio", 0xD0002000);
    kp_map("kp-rtc", 0xD0003000);
    kp_map("kp-pmon", 0xD0004000);
    kp_keys_create(0xD0004008);  /* the SWITCH register, over kp-pmon's page */
    kp_usio_set_slave(usio, 1, kp_keys_port_chip, NULL);
    kp_disp_create(0x200C0000, qdev_get_gpio_in(gic, 77 - KP_GIC_INTERNAL),   /* HDMI vsync */
                   qdev_get_gpio_in(gic, 76 - KP_GIC_INTERNAL));              /* LCD vsync */
    exiu = kp_map("kp-exiu", 0xFFF6F000);
    for (int n = 0; n < 32; n++) {
        kp_wire(exiu, n, gic, n < 20 ? 172 + n : 208 + n - 20);
    }
    kp_map("kp-mxic", 0x20010000);
    kp_wire(kp_map("kp-rawcodec", 0x200E0000), 0, gic, 84);
    kp_map("kp-i2c", 0x2C013000);
    kp_map("kp-nandglue", 0x3F000000);
    nandc = kp_nandc_create(0x32000000, object_property_get_uint(OBJECT(gpio), "boot-pins", &error_fatal));
    kp_plain(0xD0000000, 0x100);
    kp_plain(0xD0001000, 0x100);
    kp_plain(0x31000000, 0x10);
    kp_plain(0x2C012000, 0x1000);
    kp_plain(0x24130000, 0x1000);

    /* SD host (a card comes from -device sd-card: PRESENT_STATE bit 16 stays clear without one). SDMA, high speed, ADMA2, 50 MHz, 3.3/3.0/1.8 V. */
    dev = qdev_new(TYPE_SYSBUS_SDHCI);
    qdev_prop_set_uint64(dev, "capareg",
                         0x07ull << 24 | 1 << 22 | 1 << 21 | 1 << 19 | 50 << 8 | 0x20);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0x36000000);

    dev = qdev_new("kp-hostlink");
    if (qemu_chr_find("hostlink")) {
        qdev_prop_set_chr(dev, "chardev", qemu_chr_find("hostlink"));
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, KP_HOSTLINK_BASE);
    rom_add_blob_fixed("kp.hostlink-mark", kp_hostlink_mark, sizeof(kp_hostlink_mark), KP_HOSTLINK_MARK);

    kp_hooks_init(gic, exiu);
    kp_hook(KP_LOG_PREPARE_RET, KP_DC, kp_log_to_uart, NULL);
    kp_hook(KP_CC_RING_WRITE, KP_CC, kp_cc_ring_wait, NULL);
    kp_hook(KP_CC_RING_BYTE, KP_CC, kp_cc_log_stall_wait, NULL);
    kp_hook(KP_DC_LOG_POLL, KP_DC, kp_dc_log_wait, NULL);
    kp_stub_nand_init();
    kp_stub_flash_init(kp_flash);
    if (machine->kernel_filename) {
        g_autofree char *dir = g_path_get_dirname(machine->kernel_filename);

        kp_stub_files_init(dir, kp_sdcard);
    }
    kp_stub_rx113_init();
    kp_stub_sric_init();
    kp_stub_i2c_init();
    kp_stub_ppu_init();
    kp_stub_level_init();
    kp_stub_capture_init(kp_photo);
    kp_stub_keys_init();
    kp_stub_afmotor_init();   /* before the sensor: it adds its properties to /machine/kp-af */
    kp_stub_afsensor_init();
    kp_stub_aflog_init();
    kp_stub_dma_init();
    kp_stub_audio_init();
    kp_stub_h264_init();
    kp_stub_ahip_init();
    kp_stub_jpeg_init();
    kp_stub_rawcodec_init();
    kp_stub_mech_init();
    kp_stub_liveview_init();
    kp_stub_face_init();     /* after live view, which creates kp-framesrc */

    if (kp_boot_nand) {
        kp_romboot_load(nandc, KP_RAM_BASE, &error_fatal);
    } else if (machine->kernel_filename) {
        if (load_image_targphys(machine->kernel_filename, KP_RAM_BASE,
                                machine->ram_size, &error_fatal) < 0) {
            exit(1);
        }
    }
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
    object_class_property_add_bool(oc, "boot-nand", kp_get_boot_nand, kp_set_boot_nand);
    object_class_property_add_str(oc, "flash", kp_get_flash, kp_set_flash);
    object_class_property_add_str(oc, "sdcard", kp_get_sdcard, kp_set_sdcard);
    object_class_property_add_str(oc, "photo", kp_get_photo, kp_set_photo);
    object_class_property_add(oc, "turbo", "uint32", kp_get_turbo, kp_set_turbo, NULL, NULL);
    object_class_property_add(oc, "cc-log-stall", "uint32", kp_visit_stall, kp_visit_stall, NULL, NULL);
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
