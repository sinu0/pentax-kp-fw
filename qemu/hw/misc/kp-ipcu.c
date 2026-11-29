/*
 * KP IPCU at 0xFFF50000: the mailboxes through which the DC and the CC
 * interrupt each other (port of emu/soc/devices/cc_ipcu.py, which has the
 * derivation of the layout).
 *
 * Eight mailboxes at +0x100 + 0x80*mb:
 *   +0x00 SRC   sender's unit bit; a write sticks only while the mailbox is free, 0 frees it
 *   +0x04 MODE  0 = the receiver acknowledges by hand (ACKSET); else clearing the last DST bit acknowledges
 *   +0x08 SEND  bit 0: request the interrupt of every unit in DST that is not masked
 *   +0x10/14/18 DST set / clear / status; +0x20/24/28 MASK; +0x30/34/38 ACK
 *   +0x40.. data words
 * Unit u interrupts on GIC line 48 + u (irq[u]). MBADR(u) at +0x80 + 4u holds
 * the mailbox offset in bits 11..0, bit 12 = request, bit 13 = acknowledge.
 * +0x900 has bit mb set while mailbox mb is taken.
 */
#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "kp-regs.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "system/tcg.h"
#include "hw/core/cpu.h"

#define TYPE_KP_IPCU "kp-ipcu"
OBJECT_DECLARE_SIMPLE_TYPE(KpIpcuState, KP_IPCU)

#define MAILBOXES 8
#define UNITS 16
#define REQUEST 0x1000
#define ACK 0x2000
#define MB(off) (((off) - 0x100) >> 7)
#define MBBASE(mb) (0x100 + 0x80 * (mb))
#define SEND_WAIT_MS 50   /* a receiver that does not acknowledge within this long is parked (acks took up to 14 ms) */

struct KpIpcuState {
    SysBusDevice parent_obj;
    KpRegs regs;
    qemu_irq irq[UNITS];
    bool lines[UNITS];
    uint32_t dst[MAILBOXES], mask[MAILBOXES], ack[MAILBOXES];
    QemuCond taken;   /* a receiver cleared its DST bit */
    int8_t waits[2];      /* per vCPU (the DC, the CC): the mailbox it waits on in a SEND, else -1 */
    bool unread[MAILBOXES];   /* a request the receiver has not taken yet */
    uint64_t sends, overwrites, timeouts, mutual, wait_us;   /* QOM counters */
};

static uint32_t pending(KpIpcuState *s, int unit)
{
    for (int mb = 0; mb < MAILBOXES; mb++) {
        uint32_t m = MBBASE(mb), bit = 1u << unit, flags;

        flags = ((s->regs.v[m + 0x08] & 1 && (s->dst[mb] & ~s->mask[mb] & bit))
                 ? REQUEST : 0) |
                (s->ack[mb] && s->regs.v[m] == bit ? ACK : 0);
        if (flags) {
            return m | flags;
        }
    }
    return 0;
}

static void update(KpIpcuState *s)
{
    for (int unit = 0; unit < UNITS; unit++) {
        bool level = pending(s, unit);

        if (level != s->lines[unit]) {
            s->lines[unit] = level;
            qemu_set_irq(s->irq[unit], level);
        }
    }
}

static void ipcu_claim(void *opaque, hwaddr off, uint64_t value)
{
    KpIpcuState *s = opaque;

    if (!value) {  /* freeing the mailbox drops its acknowledge: the CC frees without ACKCLR */
        s->ack[MB(off)] = 0;
    }
    if (!value || !s->regs.v[off]) {
        s->regs.v[off] = value;
    }
    update(s);
}

static void ipcu_store(void *opaque, hwaddr off, uint64_t value)
{
    KpIpcuState *s = opaque;
    int mb = MB(off);

    s->overwrites += s->unread[mb];   /* the request is withdrawn (0) or replaced (1) before the receiver took it */
    s->unread[mb] = (value & 1) && (s->dst[mb] & ~s->mask[mb]);
    s->regs.v[off] = value;
    update(s);
    /*
     * The DC's CoreCommunicationService task sends the next message into the same mailbox without waiting for the
     * receiver (its SRC claim succeeds again, the data words are overwritten): the SoC's CC takes the request within
     * microseconds, a CC vCPU that the host delays by a millisecond lost the first message (an RX113 button press;
     * about 1 in 15). So the sender waits until the receiver has acknowledged.
     */
    if (value & 1) {
        bool wait = s->unread[mb];
        int me = current_cpu ? current_cpu->cpu_index : 0, theirs = s->waits[!me];
        int64_t t0 = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), end;

        s->sends += wait;
        if (!wait || !qemu_tcg_mttcg_enabled()) {
            return;
        }
        /*
         * A vCPU blocked here takes no interrupt, so a receiver that is itself waiting in a SEND (the other core; ours
         * would be the acknowledge it waits for) never reads our mailbox: both would wait out the cap. Then the second
         * sender does not wait. One whose acknowledge has come is only about to wake: not blocked.
         */
        if (theirs >= 0 && !s->ack[theirs]) {
            s->mutual++;
            return;
        }
        s->waits[me] = mb;
        end = qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + SEND_WAIT_MS;
        while (!s->ack[mb] && qemu_clock_get_ms(QEMU_CLOCK_REALTIME) < end) {
            qemu_cond_timedwait_bql(&s->taken, 1);
        }
        s->waits[me] = -1;
        s->timeouts += !s->ack[mb];
        s->wait_us += (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - t0) / 1000;
    }
}

/* DST/MASK/ACK set and clear: offsets +0x10/+0x20/+0x30 set, +0x14/+0x24/+0x34 clear */
static void ipcu_bits(void *opaque, hwaddr off, uint64_t value)
{
    KpIpcuState *s = opaque;
    int mb = MB(off);
    hwaddr reg = (off - 0x100) & 0x7F, base = MBBASE(mb);
    uint32_t *state = reg < 0x20 ? &s->dst[mb] : reg < 0x30 ? &s->mask[mb] : &s->ack[mb];

    if (reg >= 0x30 && (reg & 4)) {  /* any acknowledge clear drops the whole acknowledge */
        *state = value ? 0 : *state;
    } else if (reg & 4) {
        *state &= ~value;
    } else {
        *state |= value;
    }
    if (state == &s->dst[mb] && !*state &&
        (s->regs.v[base + 0x04] & 7) && (s->regs.v[base + 0x08] & 1)) {
        s->ack[mb] = 1;  /* modes other than 0: the last receiver's clear acknowledges */
    }
    if (!s->dst[mb] || s->ack[mb]) {
        s->unread[mb] = false;
    }
    update(s);
    qemu_cond_broadcast(&s->taken);
}

static uint64_t ipcu_status(void *opaque, hwaddr off)
{
    KpIpcuState *s = opaque;
    int mb = MB(off);
    hwaddr reg = (off - 0x100) & 0x7F;

    return reg < 0x20 ? s->dst[mb] : reg < 0x30 ? s->mask[mb] : s->ack[mb];
}

static uint64_t ipcu_address(void *opaque, hwaddr off)
{
    return pending(opaque, (off - 0x80) >> 2);
}

static uint64_t ipcu_taken(void *opaque, hwaddr off)
{
    KpIpcuState *s = opaque;
    uint32_t taken = 0;

    for (int mb = 0; mb < MAILBOXES; mb++) {
        taken |= (s->regs.v[MBBASE(mb)] ? 1u : 0) << mb;
    }
    return taken;
}

#define MBROW(reg, name, ...) \
    { 0x100 + (reg), name, .count = MAILBOXES, .step = 0x80, __VA_ARGS__ }
#define MBDATA(mb) { MBBASE(mb) + 0x40, "DATA", .count = 16 }

static const KpReg ipcu_table[] = {
    { 0x80, "MBADR", .count = UNITS, .read = ipcu_address },
    { 0x900, "MBSTAT", .read = ipcu_taken },
    MBROW(0x00, "SRC", .write = ipcu_claim),
    MBROW(0x04, "MODE"),
    MBROW(0x08, "SEND", .write = ipcu_store),
    MBROW(0x10, "DSET", .write = ipcu_bits),
    MBROW(0x14, "DCLR", .write = ipcu_bits),
    MBROW(0x18, "DSTAT", .read = ipcu_status),
    MBROW(0x20, "MSET", .write = ipcu_bits),
    MBROW(0x24, "MCLR", .write = ipcu_bits),
    MBROW(0x28, "MSTAT", .read = ipcu_status),
    MBROW(0x30, "ACKSET", .write = ipcu_bits),
    MBROW(0x34, "ACKCLR", .write = ipcu_bits),
    MBROW(0x38, "ACKSTAT", .read = ipcu_status),
    MBDATA(0), MBDATA(1), MBDATA(2), MBDATA(3),
    MBDATA(4), MBDATA(5), MBDATA(6), MBDATA(7),
};

static void kp_ipcu_realize(DeviceState *dev, Error **errp)
{
    KpIpcuState *s = KP_IPCU(dev);

    qemu_cond_init(&s->taken);
    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-ipcu", s, ipcu_table,
                    ARRAY_SIZE(ipcu_table), 0x1000);
    s->regs.iomem.disable_reentrancy_guard = true;  /* the other vCPU enters while a sender waits in SEND */
    for (int u = 0; u < UNITS; u++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[u]);
    }
    s->waits[0] = s->waits[1] = -1;
    object_property_add_uint64_ptr(OBJECT(dev), "sends", &s->sends, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "overwrites", &s->overwrites, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "timeouts", &s->timeouts, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "mutual", &s->mutual, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(OBJECT(dev), "wait-us", &s->wait_us, OBJ_PROP_FLAG_READ);
}

static void kp_ipcu_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_ipcu_realize;
}

static const TypeInfo kp_ipcu_info = {
    .name = TYPE_KP_IPCU,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpIpcuState),
    .class_init = kp_ipcu_class_init,
};

static void kp_ipcu_register_types(void)
{
    type_register_static(&kp_ipcu_info);
}

type_init(kp_ipcu_register_types)
