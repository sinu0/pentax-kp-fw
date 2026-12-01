/*
 * KP USIO serial channels at 0x2C090000 + 0x10*ch (port of
 * emu/soc/devices/usio.py; Milbeaut multi-function serial, dd_uart.c).
 *
 * Channel 5 is the debug UART: what the firmware sends goes to the chardev
 * (-serial); bytes from the chardev arrive in RDR. A channel in CSIO mode (SMR
 * bits 7..5 = 2, and channel 3, the CC's AF sensor link) is full duplex: every
 * byte it sends clocks in a byte from the channel's slave (kp_usio_set_slave;
 * the board puts the port chip on ch1), or 0 without one, counted in FBYTE2.
 *
 * Byte registers per channel: +0 SMR, +1 SCR, +2 ESCR, +3 SSR, +4 RDR/TDR
 * (16 bit), +6 BGR, +0xc FCR0, +0xd FCR1, +0xe FBYTE1/FBYTE2.
 * - SCR: bit 4 RIE, bit 3 TIE (interrupt enables), bit 1 RXE, bit 0 TXE.
 * - SSR: bit 2 RDRF (byte to read), bit 1 TDRE, bit 0 TBI (transmitter idle).
 * - FCR1: bit 1 FTIE (FIFO transmit interrupt enable), bit 2 FDRQ.
 * A written byte occupies the transmitter for one character time at 115200
 * baud, or until the next status read; then TDRE and TBI are set and, with TIE
 * or FTIE on, the TX line is raised until disabled. Two lines per channel:
 * irq[2*ch] receive, irq[2*ch+1] transmit.
 * Not modelled, no driver needs them (docs/mmio.md): SCR UPCL and TBIE, FCR0
 * FCL1/FCL2 (FIFO clear), FCR1 FRIIE.
 *
 * Firmware hook (not here): the Python model also pokes the firmware's log
 * state at Log_Prepare's return so that printf reaches this UART.
 */
#include "qemu/osdep.h"
#include "chardev/char-fe.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "kp-regs.h"
#include "kp-ui.h"

#define TYPE_KP_USIO "kp-usio"
OBJECT_DECLARE_SIMPLE_TYPE(KpUsioState, KP_USIO)

#define CHANNELS 6
#define UART 5
#define AF_SENSOR 3
#define CSIO 2
#define TIE 0x08
#define RIE 0x10
#define FTIE 0x02
#define FDRQ 0x04
#define RDRF 0x04
#define READY 0x03
#define BYTE_NS (10 * NANOSECONDS_PER_SECOND / 115200)

typedef struct KpUsioChannel {
    KpUsioState *s;
    int ch;
    bool ready;      /* transmitter idle */
    bool unread;     /* a byte written and no status read since */
    int rdr;         /* received byte waiting (RDRF), or -1 */
    uint32_t fifo_rx;
    QEMUTimer *timer;
    KpUsioSlave *slave;
    void *slave_opaque;
    bool first;      /* CSIO: the next byte starts a slave transfer */
} KpUsioChannel;

struct KpUsioState {
    SysBusDevice parent_obj;
    KpRegs regs;
    CharFrontend chr;
    qemu_irq irq[2 * CHANNELS];
    KpUsioChannel c[CHANNELS];
};

static void update(KpUsioState *s, int ch)
{
    KpUsioChannel *c = &s->c[ch];
    uint32_t scr = s->regs.v[ch * 0x10 + 1];

    qemu_set_irq(s->irq[2 * ch], (scr & RIE) && c->rdr >= 0);
    qemu_set_irq(s->irq[2 * ch + 1],
                 ((scr & TIE) || (s->regs.v[ch * 0x10 + 0xD] & FTIE)) && c->ready);
}

static void sent(void *opaque)
{
    KpUsioChannel *c = opaque;

    c->ready = true;
    update(c->s, c->ch);
}

static void usio_control(void *opaque, hwaddr off, uint64_t value)
{
    KpUsioState *s = opaque;

    s->regs.v[off] = value;
    update(s, off >> 4);
}

static void usio_mode(void *opaque, hwaddr off, uint64_t value)
{
    KpUsioState *s = opaque;

    s->regs.v[off] = value;
    s->c[off >> 4].first = true;   /* the drivers set the mode up for every transfer */
}

static uint64_t usio_status(void *opaque, hwaddr off)
{
    KpUsioState *s = opaque;
    KpUsioChannel *c = &s->c[off >> 4];
    /* The first status read after a write shows busy even when the timer has
     * already run: the firmware's UART output waits for TDRE to drop after
     * each byte (0x40300ec8) and spins forever if it never sees it, which a
     * slow host (MTTCG, virtual time = host time) made happen mid-printf. */
    uint32_t value = (s->regs.v[off] & ~0x07) | (c->rdr >= 0 ? RDRF : 0) |
                     (c->ready && !c->unread ? READY : 0);

    c->unread = false;
    if (!c->ready) {  /* busy for one status read at most, so polled output does not spin */
        sent(c);
    }
    return value;
}

static uint64_t usio_fifo(void *opaque, hwaddr off)
{
    KpUsioState *s = opaque;

    return (s->regs.v[off] & ~FDRQ) | (s->c[off >> 4].ready ? FDRQ : 0);
}

static uint64_t usio_receive(void *opaque, hwaddr off)
{
    KpUsioState *s = opaque;
    KpUsioChannel *c = &s->c[off >> 4];
    int value = c->rdr;

    if (c->fifo_rx) {
        c->fifo_rx--;
    }
    if (value < 0) {
        return 0;
    }
    c->rdr = -1;
    update(s, c->ch);
    qemu_chr_fe_accept_input(&s->chr);
    return value;
}

static void usio_transmit(void *opaque, hwaddr off, uint64_t value)
{
    KpUsioState *s = opaque;
    KpUsioChannel *c = &s->c[off >> 4];
    uint8_t byte = value;

    c->ready = false;
    c->unread = true;
    update(s, c->ch);
    timer_mod(c->timer, kp_now_ns() + BYTE_NS);
    /* ch3 runs clocked too; its SMR mode reads otherwise. */
    if ((s->regs.v[c->ch * 0x10] >> 5) == CSIO || c->ch == AF_SENSOR) {
        c->rdr = c->slave ? c->slave(c->slave_opaque, byte, c->first) : 0;
        c->first = false;
        c->fifo_rx++;
    }
    if (c->ch == UART) {
        qemu_chr_fe_write_all(&s->chr, &byte, 1);
    }
}

static uint64_t usio_fifo_bytes(void *opaque, hwaddr off)
{
    KpUsioState *s = opaque;

    return s->c[off >> 4].fifo_rx << 8;
}

static int rx_can_receive(void *opaque)
{
    KpUsioState *s = opaque;

    return s->c[UART].rdr < 0;
}

static void rx_receive(void *opaque, const uint8_t *buf, int size)
{
    KpUsioState *s = opaque;

    s->c[UART].rdr = buf[0];
    update(s, UART);
}

static const KpReg usio_table[] = {
    { 0x0, "SMR", .count = CHANNELS, .step = 0x10, .write = usio_mode },
    { 0x1, "SCR", .count = CHANNELS, .step = 0x10, .write = usio_control },
    { 0x2, "ESCR", .count = CHANNELS, .step = 0x10 },
    { 0x3, "SSR", .count = CHANNELS, .step = 0x10, .read = usio_status,
      .write = kp_write_ignore },
    { 0x4, "DR", .count = CHANNELS, .step = 0x10, .read = usio_receive,
      .write = usio_transmit },
    { 0x6, "BGR", .count = CHANNELS, .step = 0x10 },
    { 0xC, "FCR0", .count = CHANNELS, .step = 0x10 },
    { 0xD, "FCR1", .count = CHANNELS, .step = 0x10, .read = usio_fifo,
      .write = usio_control },
    { 0xE, "FBYTE", .count = CHANNELS, .step = 0x10, .read = usio_fifo_bytes },
};

static void kp_usio_realize(DeviceState *dev, Error **errp)
{
    KpUsioState *s = KP_USIO(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, "kp-usio", s, usio_table,
                    ARRAY_SIZE(usio_table), 0x100);
    for (int ch = 0; ch < CHANNELS; ch++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[2 * ch]);
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[2 * ch + 1]);
        s->c[ch] = (KpUsioChannel){ .s = s, .ch = ch, .ready = true, .rdr = -1 };
        s->c[ch].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sent, &s->c[ch]);
    }
    qemu_chr_fe_set_handlers(&s->chr, rx_can_receive, rx_receive, NULL, NULL,
                             s, NULL, true);
}

void kp_usio_set_slave(DeviceState *usio, int ch, KpUsioSlave *xfer, void *opaque)
{
    KpUsioChannel *c = &KP_USIO(usio)->c[ch];

    c->slave = xfer;
    c->slave_opaque = opaque;
}

static const Property kp_usio_props[] = {
    DEFINE_PROP_CHR("chardev", KpUsioState, chr),
};

static void kp_usio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = kp_usio_realize;
    device_class_set_props(dc, kp_usio_props);
}

static const TypeInfo kp_usio_info = {
    .name = TYPE_KP_USIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpUsioState),
    .class_init = kp_usio_class_init,
};

static void kp_usio_register_types(void)
{
    type_register_static(&kp_usio_info);
}

type_init(kp_usio_register_types)
