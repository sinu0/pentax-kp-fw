/*
 * KP raw NAND flash and Denali-style controller (port of emu/soc/devices/nandc.py).
 *
 * Flash: a host file of `blocks` x 64 pages x (2048 data + 64 spare) bytes, erased 0xff, created on the first
 * write (a temporary file if no `file`). Bad block = spare byte 0 of page 0 is 0; it fails every erase and program.
 * Command port at base (indexed access): +0x00 address word 0x08000000 | block << 6 | page, +0x10 command/data:
 *   0x01 erase; 0x41 / 0x42 DMA touches spare / data; 0x01802000 | 0x100 (write) | n pages, then RAM address and
 *   upper address words. Registers at base + 0x800000: geometry 0x150/0x170/0x180, interrupt status 0x410
 *   (write 1 clears): bit 2 DMA done, 0 DMA failed, 8 erase done, 5 erase failed, 13 reset done. No ECC.
 */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "system/address-spaces.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "kp-regs.h"
#include "kp-nand.h"

#define PAGE KP_NAND_PAGE
#define SPARE KP_NAND_SPARE
#define PAGES KP_NAND_PAGES
#define RAW (PAGE + SPARE)
#define DMA_FLAGS 0x01802000
#define DMA_WRITE 0x100
#define DONE_DMA (1 << 2)
#define FAIL_DMA (1 << 0)
#define DONE_ERASE (1 << 8)
#define FAIL_ERASE (1 << 5)
#define DONE_RESET (1 << 13)
#define INTR_STATUS 0x410

OBJECT_DECLARE_SIMPLE_TYPE(KpNandcState, KP_NANDC)

struct KpNandcState {
    SysBusDevice parent_obj;
    KpRegs port, ctrl;
    char *file, *bad;
    uint32_t blocks, boot_pins;
    int fd;
    uint32_t address, words[3], nwords;
    bool spare, active;
};

/* --- the flash chip --- */

static void flash_open(KpNandcState *s)
{
    if (s->fd >= 0) {
        return;
    }
    if (s->file) {
        s->fd = qemu_open_old(s->file, O_RDWR | O_CREAT | O_BINARY, 0644);
    } else {
        gchar *name = NULL;
        s->fd = g_file_open_tmp("kpemu-nand-XXXXXX", &name, NULL);
        if (name) {
            unlink(name);
            g_free(name);
        }
    }
    if (s->fd < 0) {
        error_report("kp-nandc: cannot open the NAND file: %s", strerror(errno));
        exit(1);
    }
    off_t size = lseek(s->fd, 0, SEEK_END);
    if (size == 0) {
        g_autofree uint8_t *erased = g_malloc(RAW * PAGES);
        memset(erased, 0xff, RAW * PAGES);
        for (uint32_t i = 0; i < s->blocks; i++) {
            if (pwrite(s->fd, erased, RAW * PAGES, (off_t)i * RAW * PAGES) != RAW * PAGES) {
                error_report("kp-nandc: cannot create the NAND file");
                exit(1);
            }
        }
    } else {
        s->blocks = size / (RAW * PAGES);
    }
    g_auto(GStrv) bad = g_strsplit(s->bad ? s->bad : "", ",", -1);
    for (char **p = bad; *p; p++) {
        uint64_t block;
        if (**p && !qemu_strtou64(*p, NULL, 0, &block) && block < s->blocks) {
            uint8_t zero = 0;
            (void)!pwrite(s->fd, &zero, 1, (off_t)block * PAGES * RAW + PAGE);
        }
    }
}

void kp_nandc_read(DeviceState *dev, uint32_t block, uint32_t page, uint32_t count, bool spare, uint8_t *out)
{
    KpNandcState *s = KP_NANDC(dev);
    size_t size = spare ? SPARE : PAGE;
    uint64_t first = (uint64_t)block * PAGES + page;

    for (uint32_t i = 0; i < count; i++, out += size) {
        if (s->fd < 0 || first + i >= (uint64_t)s->blocks * PAGES ||
            pread(s->fd, out, size, (first + i) * RAW + (spare ? PAGE : 0)) != size) {
            memset(out, 0xff, size);
        }
    }
}

static bool flash_is_bad(KpNandcState *s, uint32_t block)
{
    uint8_t spare[SPARE];

    kp_nandc_read(DEVICE(s), block, 0, 1, true, spare);
    return spare[0] == 0;
}

static bool flash_erase(KpNandcState *s, uint32_t block)
{
    flash_open(s);
    if (block >= s->blocks || flash_is_bad(s, block)) {
        return false;
    }
    g_autofree uint8_t *erased = g_malloc(RAW * PAGES);
    memset(erased, 0xff, RAW * PAGES);
    return pwrite(s->fd, erased, RAW * PAGES, (off_t)block * PAGES * RAW) == RAW * PAGES;
}

/* shortcut: overwrites; real NAND only clears bits. */
static bool flash_program(KpNandcState *s, uint32_t block, uint32_t page, const uint8_t *data,
                          uint32_t count, bool spare)
{
    size_t size = spare ? SPARE : PAGE;

    flash_open(s);
    if (block >= s->blocks || page + count > PAGES || flash_is_bad(s, block)) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (pwrite(s->fd, data + i * size, size, ((off_t)block * PAGES + page + i) * RAW + (spare ? PAGE : 0)) != size) {
            return false;
        }
    }
    return true;
}

/* --- the controller --- */

static void status(KpNandcState *s, uint32_t bits)
{
    s->ctrl.v[INTR_STATUS] |= bits;
}

void kp_nandc_reset_done(DeviceState *dev)
{
    KpNandcState *s = KP_NANDC(dev);

    if (s->active) {
        status(s, DONE_RESET);
    }
}

static void set_address(void *opaque, hwaddr off, uint64_t val)
{
    ((KpNandcState *)opaque)->address = val;
}

static void clear_status(void *opaque, hwaddr off, uint64_t val)
{
    KpNandcState *s = opaque;

    s->ctrl.v[off] &= ~(uint32_t)val;
}

static void dma(KpNandcState *s, uint32_t block, uint32_t page, uint32_t command, uint32_t ram)
{
    uint32_t count = command & 0xFF;
    size_t size = s->spare ? SPARE : PAGE;
    g_autofree uint8_t *buf = g_malloc(count * size + 1);
    bool ok = true;

    if (command & DMA_WRITE) {
        address_space_read(&address_space_memory, ram, MEMTXATTRS_UNSPECIFIED, buf, count * size);
        ok = flash_program(s, block, page, buf, count, s->spare);
    } else {
        kp_nandc_read(DEVICE(s), block, page, count, s->spare, buf);
        address_space_write(&address_space_memory, ram, MEMTXATTRS_UNSPECIFIED, buf, count * size);
    }
    status(s, DONE_DMA | (ok ? 0 : FAIL_DMA));
}

static void command(void *opaque, hwaddr off, uint64_t value)
{
    KpNandcState *s = opaque;
    uint32_t a = s->address & 0x07FFFFFF, block = a >> 6, page = a & (PAGES - 1);

    if (s->nwords) { /* the two words after a DMA command */
        s->words[s->nwords++] = value;
        if (s->nwords == 3) {
            dma(s, block, page, s->words[0], s->words[1]);
            s->nwords = 0;
        }
    } else if (value == 0x01) {
        status(s, DONE_ERASE | (flash_erase(s, block) ? 0 : FAIL_ERASE));
    } else if (value == 0x41 || value == 0x42) {
        s->spare = value == 0x41;
    } else if ((value & DMA_FLAGS) == DMA_FLAGS) {
        s->words[0] = value;
        s->nwords = 1;
    } else {
        qemu_log_mask(LOG_UNIMP, "kp-nandc: unknown command 0x%" PRIx64 " at address 0x%x\n", value, s->address);
    }
}

static const KpReg port_table[] = {
    { 0x00, "INDEX_ADDR", .write = set_address },
    { 0x10, "INDEX_DATA", .write = command },
};

static const KpReg ctrl_table[] = {
    { 0x150, "PAGES_PER_BLOCK", PAGES, .write = kp_write_ignore },
    { 0x170, "PAGE_SIZE", PAGE, .write = kp_write_ignore },
    { 0x180, "SPARE_SIZE", SPARE, .write = kp_write_ignore },
    { INTR_STATUS, "INTR_STATUS", .write = clear_status },
    { 0x700, "DMA_ENABLE" },
};

static void kp_nandc_realize(DeviceState *dev, Error **errp)
{
    KpNandcState *s = KP_NANDC(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->port, "kp-nandc-port", s, port_table, ARRAY_SIZE(port_table), 0x20);
    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->ctrl, "kp-nandc", s, ctrl_table, ARRAY_SIZE(ctrl_table), 0x1000);
    /* Reset-done is only raised in a run that uses the model (a file or the SD Writer boot pins): the un-stubbed
     * firmware library keeps polling it otherwise. */
    s->active = s->file || s->boot_pins == 0;
    s->fd = -1;
    if ((s->file && g_file_test(s->file, G_FILE_TEST_EXISTS)) || (s->bad && *s->bad)) {
        flash_open(s);
    }
}

static void kp_nandc_reset(DeviceState *dev)
{
    KpNandcState *s = KP_NANDC(dev);

    kp_regs_reset(&s->port);
    kp_regs_reset(&s->ctrl);
    s->address = s->nwords = 0;
    s->spare = false;
}

static const Property kp_nandc_props[] = {
    DEFINE_PROP_STRING("file", KpNandcState, file),
    DEFINE_PROP_STRING("bad", KpNandcState, bad),
    DEFINE_PROP_UINT32("blocks", KpNandcState, blocks, 1024),
    DEFINE_PROP_UINT32("boot-pins", KpNandcState, boot_pins, 1),
};

static void kp_nandc_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = kp_nandc_realize;
    device_class_set_legacy_reset(dc, kp_nandc_reset);
    device_class_set_props(dc, kp_nandc_props);
}

static const TypeInfo kp_nandc_info = {
    .name = TYPE_KP_NANDC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpNandcState),
    .class_init = kp_nandc_class_init,
};

static void kp_nandc_register_types(void)
{
    type_register_static(&kp_nandc_info);
}

type_init(kp_nandc_register_types)

DeviceState *kp_nandc_create(hwaddr base, uint32_t boot_pins)
{
    DeviceState *dev = qdev_new(TYPE_KP_NANDC);

    qdev_prop_set_uint32(dev, "boot-pins", boot_pins);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, base + 0x800000);
    return dev;
}
