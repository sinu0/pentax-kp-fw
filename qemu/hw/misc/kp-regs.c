/* Register-table helper of the Pentax KP devices, see kp-regs.h. */
#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/log.h"
#include "system/reset.h"
#include "kp-regs.h"

void kp_write_ignore(void *opaque, hwaddr off, uint64_t val)
{
}

static const KpReg *kp_find(KpRegs *r, hwaddr off)
{
    for (size_t i = 0; i < r->rows; i++) {
        const KpReg *row = &r->table[i];
        hwaddr step = row->step ? row->step : 4;
        uint32_t count = row->count ? row->count : 1;

        if (off >= row->off && (off - row->off) % step == 0 &&
            (off - row->off) / step < count) {
            return row;
        }
    }
    return NULL;
}

static void kp_unmapped(KpRegs *r, hwaddr off, const char *what)
{
    if (!test_and_set_bit(off, r->seen)) {
        qemu_log_mask(LOG_UNIMP, "%s: unmapped %s at offset 0x%" HWADDR_PRIx
                      " (first access)\n", r->name, what, off);
    }
}

static uint64_t kp_regs_read(void *opaque, hwaddr off, unsigned size)
{
    KpRegs *r = opaque;
    const KpReg *row = kp_find(r, off);
    uint64_t val;

    if (!row) {
        kp_unmapped(r, off, "read");
        return 0;
    }
    r->access = size;
    val = row->read ? row->read(r->opaque, off) : r->v[off];
    return size == 4 ? val : val & MAKE_64BIT_MASK(0, size * 8);
}

static void kp_regs_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    KpRegs *r = opaque;
    const KpReg *row = kp_find(r, off);

    if (!row) {
        kp_unmapped(r, off, "write");
        return;
    }
    r->access = size;
    if (row->write) {
        row->write(r->opaque, off, val);
    } else {
        r->v[off] = val;
    }
}

static const MemoryRegionOps kp_regs_ops = {
    .read = kp_regs_read,
    .write = kp_regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

void kp_regs_reset(KpRegs *r)
{
    memset(r->v, 0, r->size * sizeof(*r->v));
    for (size_t i = 0; i < r->rows; i++) {
        const KpReg *row = &r->table[i];
        hwaddr step = row->step ? row->step : 4;

        for (uint32_t n = 0; n < (row->count ? row->count : 1) &&
                             row->off + n * step < r->size; n++) {
            r->v[row->off + n * step] = row->reset;
        }
    }
}

static void kp_regs_reset_cb(void *opaque)
{
    kp_regs_reset(opaque);
}

void kp_regs_init(KpRegs *r, Object *owner, const char *name, void *opaque,
                  const KpReg *table, size_t rows, hwaddr size)
{
    r->table = table;
    r->rows = rows;
    r->size = size;
    r->opaque = opaque;
    r->name = name;
    r->v = g_new0(uint32_t, size);
    r->seen = bitmap_new(size);
    memory_region_init_io(&r->iomem, owner, &kp_regs_ops, r, name, size);
    kp_regs_reset(r);
    qemu_register_reset(kp_regs_reset_cb, r);  /* a power cycle: the registers start over */
}

void kp_regs_realize(SysBusDevice *sbd, KpRegs *r, const char *name, void *opaque,
                     const KpReg *table, size_t rows, hwaddr size)
{
    kp_regs_init(r, OBJECT(sbd), name, opaque, table, rows, size);
    sysbus_init_mmio(sbd, &r->iomem);
}
