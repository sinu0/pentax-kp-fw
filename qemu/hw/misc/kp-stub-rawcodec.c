/*
 * RAW codec (0x200E0000), in two parts.
 *
 * kp-rawcodec: the registers as RawCodecService::Codec (0x40507b0c) programs them, with their names from the driver's own
 * register dump (0x4039acb4). A start with an encode set up codes the bayer frame of a RAW shot, the entropy-coded data of
 * its DNG or PEF, and ends with GIC 84; the firmware writes the headers. The coding was checked on real DNG and PEF files,
 * coded again byte for byte (tests/test_raw_codec.py).
 * Not modelled: decoding (the camera's own RAW development) and the byte-wise mode (EncodeData); both are logged and end
 * at once with status 3.
 *
 * At function level: the Huffman stage of the icon decoder (port of
 * emu/soc/stubs/rawcodec.py and tools/icons.py huffman_decode). IconDecoder::HuffmanDecode sends the stream
 * to the hardware and waits; here the pixels are written at once. Each pixel is the previous one plus a
 * Huffman-coded difference (JPEG's difference categories, tables at 0x40d96a62 / 0x40d96a50).
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "system/address-spaces.h"
#include "kp-hook.h"
#include "kp-rawenc.h"
#include "kp-regs.h"

#define TYPE_KP_RAWCODEC "kp-rawcodec"
OBJECT_DECLARE_SIMPLE_TYPE(KpRawCodecState, KP_RAWCODEC)

struct KpRawCodecState {
    SysBusDevice parent_obj;
    KpRegs regs;
    qemu_irq irq;
    QEMUTimer *timer;
};

#define RCTL1 0x04
#define START 0x001           /* clears itself at the end (inferred): the firmware leaves it set and then sets up the next job's bits */
#define LOSSLESS_JPEG 0x0C0   /* bits 6 and 7: both set for DNG, both clear for PEF, so which does what is not known */
#define SAMPLES 0x300         /* 0: 14 bits, 1: 12 bits, 2: bytes */
#define DECODE 0x400
#define FORMAT 0x1000         /* another layout of 14-bit samples; a shot has it clear: 16 bits little-endian each */
#define COND 0x08             /* bits 0-2: 0 done, 1 over the size limit (the firmware tries a flat table, then no compression) */
#define RINTF 0x0C
#define DONE 0x1
#define RINTE 0x40
#define HSIZE 0x44
#define VSIZE 0x48
#define MSA 0x50              /* source, destination */
#define MDA 0x54
#define DEFINIT 0x58          /* the prediction of the first samples */
#define CLMT 0x5C             /* limit and result, bytes */
#define CCNT 0x60
#define CODE 0x80             /* 15 halfwords: the code of each difference class from bit 15 down */
#define LEN 0xA0              /* 15 halfwords: its length */

static void irq_update(KpRawCodecState *s)
{
    qemu_set_irq(s->irq, (s->regs.v[RINTF] & s->regs.v[RINTE]) != 0);
}

static void codec_done(void *opaque)
{
    KpRawCodecState *s = opaque;

    s->regs.v[RCTL1] &= ~START;
    s->regs.v[RINTF] |= DONE;
    irq_update(s);
}

static void codec_run(KpRawCodecState *s)
{
    uint32_t *v = s->regs.v, w = v[HSIZE], h = v[VSIZE], limit = v[CLMT];
    size_t size = (size_t)w * h * 2, len;
    g_autofree uint8_t *px = NULL, *out = NULL;
    KpRawEnc enc = { .w = w, .h = h, .bits = v[RCTL1] & SAMPLES ? 12 : 14, .init = v[DEFINIT],
                     .jpeg = (v[RCTL1] & LOSSLESS_JPEG) == LOSSLESS_JPEG };

    v[CCNT] = 0;
    if ((v[RCTL1] & (DECODE | FORMAT)) || (v[RCTL1] & SAMPLES) > 0x100) {
        kp_log("rawcodec: mode 0x%x is not modelled, nothing coded\n", v[RCTL1]);
        v[COND] = 3;
        return;
    }
    for (int i = 0; i < 15; i++) {
        enc.len[i] = v[LEN + i / 2 * 4] >> i % 2 * 16 & 0xF;
        enc.code[i] = (v[CODE + i / 2 * 4] >> i % 2 * 16 & 0xFFFF) >> (16 - enc.len[i]);
    }
    kp_time_stop();
    px = g_malloc(size);
    out = g_malloc((size_t)limit + KP_RAWENC_SLACK);
    address_space_read(&address_space_memory, v[MSA], MEMTXATTRS_UNSPECIFIED, px, size);
    len = kp_rawenc(&enc, px, out, limit);
    v[COND] = len > limit;
    if (len <= limit) {
        v[CCNT] = len;
        /* the last 16 bytes are filled up with ones: they show in the gap before the preview of real files */
        memset(out + len, 0xFF, -len & 15);
        address_space_write(&address_space_memory, v[MDA], MEMTXATTRS_UNSPECIFIED, out, ROUND_UP(len, 16));
    }
    kp_log("rawcodec: %s %ux%u at 0x%08x -> %zu bytes at 0x%08x%s\n", enc.jpeg ? "DNG" : "PEF", w, h, v[MSA], len, v[MDA],
           v[COND] ? ", over the limit" : "");
    kp_time_start();
}

static void codec_start(void *opaque, hwaddr off, uint64_t val)
{
    KpRawCodecState *s = opaque;

    s->regs.v[off] = val;
    timer_del(s->timer);
    if (val & START) {
        codec_run(s);
        timer_mod(s->timer, kp_now_ns() + SCALE_MS);   /* shortcut: 1 ms whatever the size, as the JPEG codec */
    }
}

static void codec_clear(void *opaque, hwaddr off, uint64_t val)
{
    KpRawCodecState *s = opaque;

    s->regs.v[off] &= ~val;
    irq_update(s);
}

static void codec_enable(void *opaque, hwaddr off, uint64_t val)
{
    KpRawCodecState *s = opaque;

    s->regs.v[off] = val;
    irq_update(s);
}

static const KpReg codec_table[] = {
    { 0x00, "RCTL0" },   /* bit 0: reset, pulsed before every job */
    { RCTL1, "RCTL1", .write = codec_start },
    { COND, "COND", .write = kp_write_ignore },
    { RINTF, "RINTF", .write = codec_clear },
    { RINTE, "RINTE", .write = codec_enable },
    { HSIZE, "SIZE", .count = 7 },           /* HSIZE, VSIZE, DSIZE, MSA, MDA, DEFINIT, CLMT */
    { CCNT, "CCNT", .write = kp_write_ignore },
    { 0x64, "TBLAEN", .count = 3 },
    { CODE, "CODE", .count = 8 },
    { LEN, "LEN", .count = 8 },
    { 0x100, "TABLE", .count = 64 },         /* byte-wise mode */
};

static void codec_realize(DeviceState *dev, Error **errp)
{
    KpRawCodecState *s = KP_RAWCODEC(dev);

    kp_regs_realize(SYS_BUS_DEVICE(dev), &s->regs, TYPE_KP_RAWCODEC, s, codec_table, ARRAY_SIZE(codec_table), 0x1000);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, codec_done, s);
}

static void codec_reset(DeviceState *dev)
{
    timer_del(KP_RAWCODEC(dev)->timer);
}

static void codec_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = codec_realize;
    device_class_set_legacy_reset(DEVICE_CLASS(oc), codec_reset);
}

static const TypeInfo codec_types[] = {
    {
        .name = TYPE_KP_RAWCODEC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(KpRawCodecState),
        .class_init = codec_class_init,
    },
};

DEFINE_TYPES(codec_types)

#define HUFFMAN_DECODE 0x4099CC1C   /* (this, stream, pixels out, stream length, [sp] = pixel count, [sp+4] = 0) */
#define WINDOW 13                   /* longest symbol: 5 code bits + 8 value bits */

static const uint8_t code_bits[] = { 1, 5, 5, 4, 4, 4, 4, 4, 3 };
static const uint8_t code[] = { 0, 0x10, 0x11, 0x9, 0xA, 0xB, 0xC, 0xD, 0x7 };
static struct { uint8_t used; int16_t diff; } table[1 << WINDOW];   /* 13-bit window -> bits used, difference */

static bool huffman_decode(ARMCPU *cpu, void *opaque)
{
    uint32_t stream = kp_arg(cpu, 1), out = kp_arg(cpu, 2), length = kp_arg(cpu, 3), count = kp_arg(cpu, 4);
    g_autofree uint8_t *in = g_malloc(length), *pixels = g_malloc(count);
    uint64_t acc = 0;
    unsigned nbits = 0, pos = 0;
    uint8_t prev = 0;

    kp_read(cpu, stream, in, length);
    for (uint32_t i = 0; i < count; i++) {
        while (nbits < WINDOW) {   /* past the end the stream reads as its own padding (1 bits) */
            acc = (acc & ((1u << nbits) - 1)) << 8 | (pos < length ? in[pos] : 0xFF);
            pos++;
            nbits += 8;
        }
        uint32_t window = (acc >> (nbits - WINDOW)) & ((1 << WINDOW) - 1);

        nbits -= table[window].used;
        prev += table[window].diff;
        pixels[i] = prev;
    }
    if (pos * 8 - nbits > length * 8) {
        kp_log("rawcodec: Huffman stream too short for %u pixels\n", count);
    }
    kp_write(cpu, out, pixels, count);
    return kp_jump(cpu, cpu->env.regs[14]);
}

void kp_stub_rawcodec_init(void)
{
    for (unsigned cat = 0; cat < 9; cat++) {
        for (unsigned value = 0; value < 1u << cat; value++) {
            int diff = value >= (1u << cat) >> 1 ? value : (int)value - (1 << cat) + 1;   /* JPEG sign rule */
            unsigned used = code_bits[cat] + cat, first = (code[cat] << cat | value) << (WINDOW - used);

            for (unsigned k = 0; k < 1u << (WINDOW - used); k++) {
                table[first + k].used = used;
                table[first + k].diff = diff;
            }
        }
    }
    kp_hook(HUFFMAN_DECODE, KP_DC, huffman_decode, NULL);
}
