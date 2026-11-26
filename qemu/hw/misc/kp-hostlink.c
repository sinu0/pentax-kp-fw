/*
 * kp-hostlink: a mailbox between the camera agent (mods/assets/kphb/agent.c) and a host tool, in place of the
 * USB device controller QEMU does not model. The chardev (`-chardev socket,id=hostlink,...`) carries the PTP USB
 * container stream: host -> camera are PTP containers (first u32 = total length), camera -> host the same bytes
 * USB bulk-in would carry. The guest moves whole messages with one DMA-style copy (docs/usb-live.md, "Emulator link").
 *
 * Registers (32-bit):
 *   +0x00 MAGIC   RO  0x4C48504B "KPHL"
 *   +0x04 STATUS  RO  bit 0 a complete host message is pending, bit 1 a host is connected
 *   +0x08 RX_LEN  RO  length of the pending message (0: none)
 *   +0x0C ADDR    RW  guest physical address for RX / TX
 *   +0x10 LEN     RW  byte count (RX: at most, TX: exact)
 *   +0x14 OFF     RW  RX: offset into the pending message
 *   +0x18 CMD     WO  1 RX: copy LEN bytes of the pending message from OFF to ADDR; 2 DROP the pending message;
 *                     3 TX: send LEN bytes from ADDR to the host
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "chardev/char-fe.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "system/address-spaces.h"

#define TYPE_KP_HOSTLINK "kp-hostlink"
OBJECT_DECLARE_SIMPLE_TYPE(KpHostlinkState, KP_HOSTLINK)

#define HL_MAGIC 0x4C48504B
#define HL_MAX_MSG (32 * 1024 * 1024)   /* larger than any PTP container the tools send (16 MB extend buffer) */

struct KpHostlinkState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    CharFrontend chr;
    GByteArray *rx;     /* host bytes not yet dropped; the first container is the pending message */
    bool connected;
    uint32_t addr, len, off;
};

/* A first container that is not a PTP container: the stream is out of step, start over */
static void resync(KpHostlinkState *s)
{
    uint32_t n = s->rx->len >= 4 ? ldl_le_p(s->rx->data) : 12;

    if (n < 12 || n > HL_MAX_MSG) {
        qemu_log_mask(LOG_GUEST_ERROR, "kp-hostlink: bad container length %u, dropping %u bytes\n", n, s->rx->len);
        g_byte_array_set_size(s->rx, 0);
    }
}

/* Length of the first container once all of it arrived, else 0 */
static uint32_t pending(KpHostlinkState *s)
{
    uint32_t n = s->rx->len >= 4 ? ldl_le_p(s->rx->data) : 0;

    return n && n <= s->rx->len ? n : 0;
}

static uint64_t hl_read(void *opaque, hwaddr off, unsigned size)
{
    KpHostlinkState *s = opaque;

    switch (off) {
    case 0x00: return HL_MAGIC;
    case 0x04: return (pending(s) ? 1 : 0) | (s->connected ? 2 : 0);
    case 0x08: return pending(s);
    case 0x0C: return s->addr;
    case 0x10: return s->len;
    case 0x14: return s->off;
    }
    return 0;
}

static void hl_write(void *opaque, hwaddr off, uint64_t value, unsigned size)
{
    KpHostlinkState *s = opaque;
    uint32_t n = pending(s);

    switch (off) {
    case 0x0C: s->addr = value; return;
    case 0x10: s->len = value; return;
    case 0x14: s->off = value; return;
    case 0x18: break;
    default: return;
    }
    if (value == 1 && s->off < n) {
        address_space_write(&address_space_memory, s->addr, MEMTXATTRS_UNSPECIFIED, s->rx->data + s->off,
                            MIN(s->len, n - s->off));
    } else if (value == 2 && n) {
        g_byte_array_remove_range(s->rx, 0, n);
        resync(s);
        qemu_chr_fe_accept_input(&s->chr);
    } else if (value == 3 && s->len && s->len <= HL_MAX_MSG) {
        g_autofree uint8_t *buf = g_malloc(s->len);

        address_space_read(&address_space_memory, s->addr, MEMTXATTRS_UNSPECIFIED, buf, s->len);
        if (s->connected) {
            qemu_chr_fe_write_all(&s->chr, buf, s->len);
        }
    }
}

static const MemoryRegionOps hl_ops = {
    .read = hl_read,
    .write = hl_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static int hl_can_receive(void *opaque)
{
    KpHostlinkState *s = opaque;

    return s->rx->len < 2 * HL_MAX_MSG ? 1 << 20 : 0;
}

static void hl_receive(void *opaque, const uint8_t *buf, int size)
{
    KpHostlinkState *s = opaque;

    g_byte_array_append(s->rx, buf, size);
    resync(s);
}

static void hl_event(void *opaque, QEMUChrEvent event)
{
    KpHostlinkState *s = opaque;

    if (event == CHR_EVENT_OPENED || event == CHR_EVENT_CLOSED) {
        s->connected = event == CHR_EVENT_OPENED;
        g_byte_array_set_size(s->rx, 0);
    }
}

static void hl_realize(DeviceState *dev, Error **errp)
{
    KpHostlinkState *s = KP_HOSTLINK(dev);

    s->rx = g_byte_array_new();
    memory_region_init_io(&s->iomem, OBJECT(dev), &hl_ops, s, "kp-hostlink", 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    qemu_chr_fe_set_handlers(&s->chr, hl_can_receive, hl_receive, hl_event, NULL, s, NULL, true);
}

static const Property hl_props[] = {
    DEFINE_PROP_CHR("chardev", KpHostlinkState, chr),
};

static void hl_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = hl_realize;
    device_class_set_props(dc, hl_props);
}

static const TypeInfo hl_info = {
    .name = TYPE_KP_HOSTLINK,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpHostlinkState),
    .class_init = hl_class_init,
};

static void hl_register_types(void)
{
    type_register_static(&hl_info);
}

type_init(hl_register_types)
