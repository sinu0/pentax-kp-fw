/*
 * KP ten 32-bit reload timers at 0x2C011000 + 0x10*n (port of
 * emu/soc/devices/timer32.py; IRQs 128..135, 200, 201).
 *
 * Per timer: +0 TMCSR, +4 TMR (count, read only), +8 TMRLR (reload value).
 * TMCSR: bit 0 TRG (load and start, reads 0), 1 CNTE, 2 UF (underflow, write 0
 * to clear), 3 INTE, 4 RELD (periodic), 10..12 CSL clock select. The counter
 * runs down from TMRLR at 27 MHz >> (2*CSL) on the virtual clock (inferred).
 * The Python model's busy-wait parking is not needed: a core spinning on TMR
 * just spins.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qemu/host-utils.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "kp-regs.h"

#define TYPE_KP_TIMER32 "kp-timer32"
OBJECT_DECLARE_SIMPLE_TYPE(KpTimer32State, KP_TIMER32)

#define TIMERS 10
#define TRG 0x01
#define CNTE 0x02
#define UF 0x04
#define INTE 0x08
#define RELD 0x10
#define CLOCK_HZ 27000000

typedef struct KpTimer32 {
    KpTimer32State *s;
    int n;
    int64_t t0;        /* virtual ns when triggered; -1 = stopped */
    uint32_t acked;    /* underflows acknowledged by clearing UF */
    uint32_t count;    /* TMR while stopped */
    int64_t last;      /* ticks at the last TMR read */
    QEMUTimer *timer;
} KpTimer32;

struct KpTimer32State {
    SysBusDevice parent_obj;
    KpRegs regs;
    qemu_irq irq[TIMERS];
    KpTimer32 t[TIMERS];
};

static uint32_t csr(KpTimer32State *s, int n)
{
    return s->regs.v[0x10 * n];
}

static uint32_t reload(KpTimer32State *s, int n)
{
    return s->regs.v[0x10 * n + 8];
}

static uint64_t rate(KpTimer32State *s, int n)
{
    return CLOCK_HZ >> 2 * (csr(s, n) >> 10 & 7);
}

static int64_t ticks(KpTimer32State *s, int n)
{
    return muldiv64(kp_now_ns() - s->t[n].t0, rate(s, n), NANOSECONDS_PER_SECOND);
}

static uint32_t underflows(KpTimer32State *s, int n)
{
    uint64_t under;

    if (s->t[n].t0 < 0) {
        return s->t[n].acked;
    }
    under = ticks(s, n) / ((uint64_t)reload(s, n) + 1);
    return csr(s, n) & RELD ? under : MIN(under, 1);
}

/* With INTE on, raise the line at the next underflow; clearing UF lowers it. */
static void schedule(KpTimer32State *s, int n)
{
    KpTimer32 *t = &s->t[n];
    uint64_t period = (uint64_t)reload(s, n) + 1;
    int64_t wait;

    if (t->t0 < 0 || !(csr(s, n) & INTE) || (!(csr(s, n) & RELD) && t->acked)) {
        return;
    }
    if (underflows(s, n) > t->acked) {
        qemu_set_irq(s->irq[n], 1);
        return;
    }
    wait = muldiv64(period * (t->acked + 1) - ticks(s, n),
                    NANOSECONDS_PER_SECOND, rate(s, n)) + 1;
    timer_mod(t->timer, kp_now_ns() + wait);
}

static void expire(void *opaque)
{
    KpTimer32 *t = opaque;

    schedule(t->s, t->n);
}

static uint64_t timer_status(void *opaque, hwaddr off)
{
    KpTimer32State *s = opaque;
    int n = off >> 4;

    return s->regs.v[off] | (underflows(s, n) > s->t[n].acked ? UF : 0);
}

static uint32_t counter(KpTimer32State *s, int n)
{
    KpTimer32 *t = &s->t[n];
    uint64_t period = (uint64_t)reload(s, n) + 1;
    int64_t tk;

    if (t->t0 < 0) {
        return t->count;
    }
    /* two reads never return the same count: the CC's elapsed time takes equal counts as a full wrap */
    tk = t->last = MAX(ticks(s, n), t->last + 1);
    if (!(csr(s, n) & RELD) && tk >= period) {
        return 0;
    }
    return period - 1 - tk % period;
}

static uint64_t timer_counter(void *opaque, hwaddr off)
{
    return counter(opaque, off >> 4);
}

static void timer_control(void *opaque, hwaddr off, uint64_t value)
{
    KpTimer32State *s = opaque;
    KpTimer32 *t;
    int n = off >> 4;

    t = &s->t[n];
    if ((value & CNTE) && (value & TRG)) {
        t->t0 = kp_now_ns();
        t->acked = 0;
    } else if (!(value & CNTE) && t->t0 >= 0) {
        t->count = counter(s, n);
        t->acked = underflows(s, n);
        t->t0 = -1;
    }
    if (!(value & UF)) {
        t->acked = underflows(s, n);
    }
    s->regs.v[off] = value & ~(TRG | UF);
    if (value & TRG) {
        t->last = -1;
    }
    qemu_set_irq(s->irq[n], 0);
    timer_del(t->timer);
    schedule(s, n);
}

static const KpReg timer32_table[] = {
    { 0x00, "TMCSR", .count = TIMERS, .step = 0x10, .read = timer_status,
      .write = timer_control },
    { 0x04, "TMR", .count = TIMERS, .step = 0x10, .read = timer_counter },
    { 0x08, "TMRLR", .count = TIMERS, .step = 0x10 },
};

static void kp_timer32_realize(DeviceState *dev, Error **errp)
{
    KpTimer32State *s = KP_TIMER32(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-timer32", s, timer32_table,
                    ARRAY_SIZE(timer32_table), 0x100);
    for (int n = 0; n < TIMERS; n++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[n]);
        s->t[n].s = s;
        s->t[n].n = n;
        s->t[n].t0 = -1;
        s->t[n].last = -1;
        s->t[n].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, expire, &s->t[n]);
    }
}

static void kp_timer32_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_timer32_realize;
}

static const TypeInfo kp_timer32_info = {
    .name = TYPE_KP_TIMER32,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpTimer32State),
    .class_init = kp_timer32_class_init,
};

static void kp_timer32_register_types(void)
{
    type_register_static(&kp_timer32_info);
}

type_init(kp_timer32_register_types)
