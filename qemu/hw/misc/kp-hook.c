/*
 * Hook table of the KP board (see kp-hook.h and qemu/patches/fw-hook.patch).
 */
#include "qemu/osdep.h"
#include "qemu/main-loop.h"
#include "exec/icount.h"
#include "system/cpu-timers.h"
#include "kp-hook.h"

typedef struct KpHook KpHook;
struct KpHook {
    unsigned cpus;
    KpHookFn *fn;
    void *opaque;
    KpHook *next;    /* the next hook at the same address, in the order added */
};

static GHashTable *kp_hooks;  /* addr -> first KpHook; read-only once the guest runs */
static DeviceState *kp_gic, *kp_exiu;

static bool kp_hook_at(uint32_t pc)
{
    return g_hash_table_contains(kp_hooks, GUINT_TO_POINTER(pc));
}

/* The translator does not sync env.regs[15] before a helper, and writing it there breaks the TB (seen: a tap's log line
 * garbled); so the hooked pc is kept here for kp_hook_pc(). */
static uint32_t kp_pc;

uint32_t kp_hook_pc(void)
{
    return kp_pc;
}

static bool kp_hook_run(ARMCPU *cpu, uint32_t pc)
{
    BQL_LOCK_GUARD();
    CPU(cpu)->exception_index = -1;
    kp_pc = pc;
    for (KpHook *h = g_hash_table_lookup(kp_hooks, GUINT_TO_POINTER(pc)); h; h = h->next) {
        if ((h->cpus >> CPU(cpu)->cpu_index & 1) && h->fn(cpu, h->opaque)) {
            return true;
        }
    }
    return false;
}

void kp_hook(uint32_t addr, unsigned cpus, KpHookFn *fn, void *opaque)
{
    KpHook *h = g_new0(KpHook, 1), **last = NULL;

    if (!kp_hooks) {
        kp_hooks = g_hash_table_new(NULL, NULL);
        arm_fw_hook_at = kp_hook_at;
        arm_fw_hook_run = kp_hook_run;
    }
    *h = (KpHook){ cpus, fn, opaque, NULL };
    addr &= ~1;
    for (KpHook *p = g_hash_table_lookup(kp_hooks, GUINT_TO_POINTER(addr)); p; p = p->next) {
        last = &p->next;
    }
    if (last) {
        *last = h;
    } else {
        g_hash_table_insert(kp_hooks, GUINT_TO_POINTER(addr), h);
    }
}

void kp_hooks_init(DeviceState *gic, DeviceState *exiu)
{
    kp_gic = gic;
    kp_exiu = exiu;
}

qemu_irq kp_irq(int id)
{
    return qdev_get_gpio_in(kp_gic, id - 32);
}

qemu_irq kp_ext_irq(int n)
{
    return qdev_get_gpio_in(kp_exiu, n);
}

/* Nested; the BQL (held by every hook) protects the depth. */
static int kp_time_stopped;

void kp_time_stop(void)
{
    if (!kp_time_stopped++ && !icount_enabled()) {
        cpu_disable_ticks();
    }
}

void kp_time_start(void)
{
    if (!--kp_time_stopped && !icount_enabled()) {
        cpu_enable_ticks();
    }
}
