/*
 * Register-table helper of the Pentax KP devices (the C twin of emu/soc/device.py).
 *
 * A device has one static table of rows; a row is one register or `count`
 * registers `step` bytes apart. A row without handlers is plain storage in
 * regs.v[offset]; with handlers, the write handler stores the value itself.
 * Reads and writes outside every row are logged once per offset (LOG_UNIMP).
 */
#ifndef HW_MISC_KP_REGS_H
#define HW_MISC_KP_REGS_H

#include "hw/core/sysbus.h"
#include "system/memory.h"
#include "qemu/timer.h"

typedef uint64_t (*KpRegRead)(void *opaque, hwaddr off);
typedef void (*KpRegWrite)(void *opaque, hwaddr off, uint64_t val);

typedef struct KpReg {
    hwaddr off;
    const char *name;
    uint32_t reset;
    uint32_t count;   /* 0 = 1 */
    hwaddr step;      /* 0 = 4 */
    KpRegRead read;
    KpRegWrite write;
} KpReg;

typedef struct KpRegs {
    MemoryRegion iomem;
    const KpReg *table;
    size_t rows;
    hwaddr size;
    void *opaque;
    const char *name;
    uint32_t *v;          /* value per byte offset */
    unsigned long *seen;  /* unmapped offsets already logged */
    unsigned access;      /* size in bytes of the access being handled */
} KpRegs;

void kp_regs_init(KpRegs *r, Object *owner, const char *name, void *opaque,
                  const KpReg *table, size_t rows, hwaddr size);
void kp_regs_reset(KpRegs *r);
/* kp_regs_init() plus sysbus_init_mmio(): the common realize step. */
void kp_regs_realize(SysBusDevice *sbd, KpRegs *r, const char *name, void *opaque,
                     const KpReg *table, size_t rows, hwaddr size);
void kp_write_ignore(void *opaque, hwaddr off, uint64_t val);

/* Event mode of reload timer 2 (kp-timer32.c): n encoder pulses of the AF motor. */
void kp_timer32_count(unsigned pulses);

static inline int64_t kp_now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

#endif
