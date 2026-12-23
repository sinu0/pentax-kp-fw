/*
 * H.264 codec: a separate CPU ("RB" middleware) that the DC drives through a register block and tables in DRAM
 * (docs/movie-qemu-plan.md 2.2, "Codec protocol", "Movie playback"). The model speaks that protocol; it encodes with
 * libx264 and decodes with libavcodec.
 *
 * 0xD0010000: +0x34 / +0x44 interrupt status (write 1 to clear) and enable A, +0x38 / +0x48 the same for the errors (both
 * GIC 194); +0x4100.. the memory map (codec bus address = CPU address - 0x40000000); +0x8000 + 2n 16-bit register n.
 * 0x2002A100 and 0x20024104: the image macros that feed the codec, run bits 1..0; +0x100 interrupt enable, +0x200 status
 * (write 1 to clear), GIC 72: bit 0 started, bit 16 stopped. The firmware waits for them (0x408E3884, 0x408E477C).
 * 0xD0020000: codec CPU control; bits 1..0 read 3 once bit 16 started it.
 * A doorbell (register 0x28) asks for one thing and the codec answers with the same status bit: 1 = take the raw-frame
 * queue 0x25E9.., 2 = publish the freed raw frames 0x25EF.., 4 = publish the encoded streams 0x25F5.., 8 = take the freed
 * streams 0x25FB.., 0x100 start, 0x200 stop, 0x400 end of the stream. Unasked: 0x800 booted, 0x1000 streams wait,
 * 0x2000 raw frames were freed. A queue is 6 bytes, high byte first, ended by 0xFF. The tables are big endian.
 *
 * The same engine decodes for movie playback, with its own firmware and memory map (the parameters at base + 0x2000 instead
 * of 0x108000 tell the model which). The doorbells keep their numbers: 1 = take one stream entry (register 0x25F9), 2 =
 * publish a freed one (0x25FA number waiting, 0x25FB entry), 4 = publish a decoded picture (0x25FC, 0x25FD bank), 8 = take a
 * freed bank (0x25FF). The firmware counts the events, so there is one 0x1000 per picture and one 0x2000 per stream.
 *
 * The firmware picks each frame's type (I at a GOP start, else P), so the encoder only follows.
 * shortcut: a frame takes FRAME_MS whatever its content, so the codec is never too slow; the camera's limit is not modelled.
 * shortcut: interlaced recording is refused (logged; the recording waits), x264 has no field pictures.
 * shortcut: built without libavcodec, a movie plays as grey pictures.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "qom/object.h"
#include "kp-hook.h"
#include <x264.h>
#if __has_include(<libavcodec/avcodec.h>)
#include <libavcodec/avcodec.h>
#define HAVE_AVCODEC 1
#endif

#define TYPE_KP_H264 "kp-h264"
OBJECT_DECLARE_SIMPLE_TYPE(KpH264State, KP_H264)

#define H264_GIC 194
#define MACRO_GIC 72
#define FRAME_MS 10            /* 1080p60 leaves 16 ms per frame */
#define BANKS 48               /* entries of the raw and stream tables */
#define FIFO_MAX 6
#define NALS_MAX 8
#define PICTURES 20            /* decoded-picture banks (FUN_408E4C84) */

/* codec registers, by number */
#define R_RUN 2                /* 0x1F = run */
#define R_DOORBELL 0x28
#define R_RAW_REQ 0x25E9
#define R_RAW_FREE 0x25EF
#define R_STREAM_DONE 0x25F5
#define R_STREAM_FREE 0x25FB
#define R_DEC_REQ 0x25F9       /* decoding: one entry, and in the register before it how many wait */
#define R_DEC_FREED 0x25FB
#define R_DEC_DONE 0x25FD
#define R_DEC_RETURN 0x25FF
/* memory map, offsets in the block */
#define M_PICTURE 0x4100       /* decoded pictures: base, luma size, picture size, pitch */
#define M_PICTURE_LUMA 0x4104
#define M_PICTURE_SIZE 0x4108
#define M_PICTURE_PITCH 0x410C
#define M_PARAM 0x4130
#define M_BASE 0x4188
#define M_RAW 0x41A0
#define M_RAW_LUMA 0x41A4
#define M_RAW_SIZE 0x41A8
#define M_RAW_PITCH 0x41AC
/* the work area, offsets from its base */
#define W_RAW_TABLE 0x0        /* 0x40 bytes an entry */
#define W_STREAM_TABLE 0xC00   /* 0x60 bytes an entry */
#define W_PARAM 0x2000
#define W_NAL_TABLE 0xAE0800   /* 0x40 bytes an entry */
#define W_RING 0xC00000
#define W_RING_END 0x13FFFF8
#define VALID 0x1000000        /* word 1 of an entry */

typedef struct Fifo { uint8_t v[BANKS]; unsigned n; } Fifo;

struct KpH264State {
    SysBusDevice parent_obj;
    MemoryRegion regs, ctl;
    qemu_irq irq;
    QEMUTimer *timer;
    uint8_t r[0x10000];
    uint32_t control;
    struct Macro {
        MemoryRegion mr;
        KpH264State *s;
        uint32_t run, en, st;
    } macro[2];
    qemu_irq macro_irq;
    uint16_t status, error;
    Fifo raw, raw_free, done;  /* raw frames to encode, raw frames to give back, streams to hand over */
    unsigned slot;             /* next stream-table entry */
    uint32_t ring;             /* write position, offset from the base */
    bool stopping;
    x264_t *enc;
    unsigned w, h, frames;
    uint64_t bytes;
    bool decoding;
    uint32_t busy;             /* decoded-picture banks the firmware holds, a bit each */
    unsigned picture;          /* next bank */
#ifdef HAVE_AVCODEC
    AVCodecContext *dec;
#endif
};

static uint16_t codec_reg(KpH264State *s, unsigned n)
{
    return lduw_le_p(s->r + 0x8000 + 2 * n);
}

static uint32_t base(KpH264State *s)
{
    return ldl_le_p(s->r + M_BASE) + 0x40000000;
}

static void ram_read(uint32_t a, void *buf, size_t n)
{
    address_space_read(&address_space_memory, a, MEMTXATTRS_UNSPECIFIED, buf, n);
}

static void ram_write(uint32_t a, const void *buf, size_t n)
{
    address_space_write(&address_space_memory, a, MEMTXATTRS_UNSPECIFIED, buf, n);
}

static uint32_t ram_be32(uint32_t a)
{
    uint8_t b[4];

    ram_read(a, b, 4);
    return ldl_be_p(b);
}

static void ram_wbe32(uint32_t a, uint32_t v)
{
    uint8_t b[4];

    stl_be_p(b, v);
    ram_write(a, b, 4);
}

static uint16_t param(KpH264State *s, unsigned off)
{
    uint8_t b[2];

    ram_read(base(s) + W_PARAM + off, b, 2);
    return lduw_be_p(b);
}

static void update_irq(KpH264State *s)
{
    qemu_set_irq(s->irq, (s->status & lduw_le_p(s->r + 0x44)) || (s->error & lduw_le_p(s->r + 0x48) & 0x100));
}

static void raise_status(KpH264State *s, uint16_t bits)
{
    s->status |= bits;
    update_irq(s);
}

static void fifo_push(Fifo *f, uint8_t v)
{
    if (f->n < BANKS) {
        f->v[f->n++] = v;
    } else {
        kp_log("h264: queue overflow, entry %u lost\n", v);
    }
}

static uint8_t fifo_pop(Fifo *f)
{
    uint8_t v = f->v[0];

    memmove(f->v, f->v + 1, --f->n);
    return v;
}

/* Move up to 6 entries of f to the queue registers from `reg` (every other register, 2 bytes each). */
static void publish(KpH264State *s, Fifo *f, unsigned reg)
{
    uint8_t v[FIFO_MAX];

    for (int i = 0; i < FIFO_MAX; i++) {
        v[i] = f->n ? fifo_pop(f) : 0xFF;
    }
    for (int i = 0; i < FIFO_MAX; i += 2) {
        stw_le_p(s->r + 0x8000 + 2 * (reg + i), v[i] << 8 | v[i + 1]);
    }
}

static unsigned take(KpH264State *s, unsigned reg, uint8_t *v)
{
    unsigned n = 0;

    for (int i = 0; i < FIFO_MAX; i++) {
        uint8_t b = codec_reg(s, reg + (i & ~1)) >> (i & 1 ? 0 : 8);

        if (b == 0xFF) {
            break;
        }
        v[n++] = b;
    }
    return n;
}

static void encoder_close(KpH264State *s)
{
    if (s->enc) {
        x264_encoder_close(s->enc);
        kp_log("h264: encoder closed, %u frames, %" PRIu64 " bytes\n", s->frames, s->bytes);
    }
    s->enc = NULL;
}

/* Frame rate from the parameter block, +0x0A: 0x200 = 30000/1001, 0x400 = 24000/1001, 0x500 = 25; bit 0 doubles it. */
static void frame_rate(uint16_t code, x264_param_t *p)
{
    p->i_fps_num = (code & 0xF00) == 0x500 ? 25 : (code & 0xF00) == 0x400 ? 24000 : 30000;
    p->i_fps_den = (code & 0xF00) == 0x500 ? 1 : 1001;
    p->i_fps_num <<= code & 1;
}

static void encoder_open(KpH264State *s)
{
    uint16_t rate_mode = param(s, 4), max = param(s, 6), target = param(s, 8), rate = param(s, 0xA);
    x264_param_t p;

    encoder_close(s);
    s->frames = 0;
    s->bytes = 0;
    kp_log("h264: start: rate mode %u, max %u, target %u kbit/s, +0A %04x +0E %04x +388 %04x %04x %04x\n", rate_mode, max,
           target, rate, param(s, 0xE), param(s, 0x388), param(s, 0x38A), param(s, 0x38C));
    if (param(s, 0x38C) & 0x8000) {
        kp_log("h264: interlaced recording is not modelled\n");
        return;
    }
    s->w = lduw_le_p(s->r + M_RAW_PITCH) & 0xFFF;
    s->h = s->w ? ldl_le_p(s->r + M_RAW_LUMA) / s->w : 0;
    if (!s->w || !s->h || s->h > 1088 || !max) {
        kp_log("h264: no usable frame size or rate (%ux%u)\n", s->w, s->h);
        return;
    }
    x264_param_default_preset(&p, "ultrafast", "zerolatency");
    p.i_threads = 1;                       /* one slice a frame, and the same output on every host */
    p.i_width = s->w;
    p.i_height = s->h;
    p.i_csp = X264_CSP_NV12;
    p.crop_rect.i_bottom = s->h == 1088 ? 8 : 0;
    p.b_cabac = 1;
    p.analyse.b_transform_8x8 = 1;         /* High profile, level 4.0, as the camera's files */
    p.i_level_idc = 40;
    p.b_aud = 1;                           /* the firmware (EditEncodeStream) counts on one before the SPS */
    p.vui.b_fullrange = 1;
    p.i_keyint_max = X264_KEYINT_MAX_INFINITE;
    p.i_scenecut_threshold = 0;
    frame_rate(rate, &p);
    p.b_vfr_input = 0;
    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_vbv_max_bitrate = max;
    p.rc.i_vbv_buffer_size = max;
    p.rc.i_bitrate = rate_mode == 1 && target && target < max ? target : max;
    p.i_log_level = X264_LOG_WARNING;
    x264_param_apply_profile(&p, "high");
    s->enc = x264_encoder_open(&p);
    if (!s->enc) {
        kp_log("h264: x264 refused %ux%u\n", s->w, s->h);
    }
}

/* Store n bytes at the ring position, wrapping at its end. */
static void ring_put(KpH264State *s, const void *buf, uint32_t n)
{
    uint32_t left = MIN(n, W_RING_END - s->ring);

    ram_write(base(s) + s->ring, buf, left);
    ram_write(base(s) + W_RING, (const uint8_t *)buf + left, n - left);
    s->ring = left < n ? W_RING + n - left : s->ring + n;
    if (s->ring >= W_RING_END) {
        s->ring = W_RING;
    }
}

static void encode(KpH264State *s, uint8_t bank)
{
    static const uint8_t start_code[4] = { 0, 0, 0, 1 };
    uint32_t in = base(s) + W_RAW_TABLE + bank * 0x40, out = base(s) + W_STREAM_TABLE + s->slot * 0x60;
    uint32_t w1 = ram_be32(in + 4), hi = ram_be32(in + 8), lo = ram_be32(in + 0xC), sizes[NALS_MAX] = { 0 };
    uint32_t raw = ldl_le_p(s->r + M_RAW) + 0x40000000 + (ram_be32(in + 0x28) & 0x3F) * ldl_le_p(s->r + M_RAW_SIZE);
    uint32_t start, total = 0;
    size_t luma = (size_t)s->w * s->h;
    g_autofree uint8_t *yuv = g_malloc(luma * 3 / 2);
    unsigned nals = 0;
    x264_picture_t pic, coded;
    x264_nal_t *nal;
    int n;

    if (s->ring & 15) {
        s->ring = ROUND_UP(s->ring, 16) < W_RING_END ? ROUND_UP(s->ring, 16) : W_RING;
    }
    start = s->ring;
    ram_read(raw, yuv, luma * 3 / 2);
    x264_picture_init(&pic);
    pic.img.i_csp = X264_CSP_NV12;
    pic.img.i_plane = 2;
    pic.img.plane[0] = yuv;
    pic.img.plane[1] = yuv + luma;
    pic.img.i_stride[0] = pic.img.i_stride[1] = s->w;
    pic.i_pts = s->frames;
    pic.i_type = (w1 >> 8 & 0xF) < 2 ? X264_TYPE_IDR : X264_TYPE_P;
    kp_time_stop();
    if (x264_encoder_encode(s->enc, &nal, &n, &pic, &coded) < 0) {
        kp_log("h264: x264 failed on frame %u\n", s->frames);
        n = 0;
    }
    for (int i = 0; i < n && nals < NALS_MAX; i++) {
        const uint8_t *p = nal[i].p_payload;
        uint32_t len = nal[i].i_payload, sc = p[2] == 1 ? 3 : 4;

        if (nal[i].i_type == NAL_SEI) {    /* x264's own banner: the camera's stream has none */
            continue;
        }
        ring_put(s, start_code, 4);
        ring_put(s, p + sc, len - sc);
        sizes[nals++] = len - sc;
        total += len - sc + 4;
    }
    kp_time_start();
    for (int i = 0; i < NALS_MAX; i++) {
        ram_wbe32(base(s) + W_NAL_TABLE + s->slot * 0x40 + 4 * i, sizes[i]);
    }
    for (int i = 0; i < 0x60; i += 4) {
        ram_wbe32(out + i, 0);
    }
    ram_wbe32(out, ram_be32(in));
    ram_wbe32(out + 4, w1 | VALID);
    ram_wbe32(out + 8, hi);                /* presentation and decoding time: equal, there are no B frames */
    ram_wbe32(out + 0xC, lo);
    ram_wbe32(out + 0x10, hi);
    ram_wbe32(out + 0x14, lo);
    ram_wbe32(out + 0x24, total);
    ram_wbe32(out + 0x28, start);
    ram_wbe32(out + 0x58, nals);
    fifo_push(&s->done, s->slot);
    s->slot = (s->slot + 1) % BANKS;
    s->frames++;
    s->bytes += total;
}

static void decoder_close(KpH264State *s)
{
    if (s->decoding) {
        kp_log("h264: decoder closed, %u pictures\n", s->frames);
    }
    s->decoding = false;
#ifdef HAVE_AVCODEC
    avcodec_free_context(&s->dec);
#endif
}

static void decoder_open(KpH264State *s)
{
    decoder_close(s);
    s->decoding = true;
    s->frames = s->busy = s->picture = 0;
#ifdef HAVE_AVCODEC
    av_log_set_level(AV_LOG_ERROR);
    s->dec = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_H264));
    s->dec->flags |= AV_CODEC_FLAG_LOW_DELAY;   /* a picture for every frame in: the camera's files have no B frames */
    s->dec->thread_count = 1;
    if (avcodec_open2(s->dec, NULL, NULL) < 0) {
        avcodec_free_context(&s->dec);
    }
    if (!s->dec) {
        kp_log("h264: libavcodec has no H.264 decoder; grey pictures instead\n");
    }
#else
    kp_log("h264: built without libavcodec; grey pictures instead\n");
#endif
    kp_log("h264: decoder start\n");
}

#ifdef HAVE_AVCODEC
/* One stream entry through libavcodec, the picture (if this entry completes one) to `out`: luma, then Cb Cr. 1 = a picture,
 * 0 = none yet (the first field of two), -1 = an error. */
static int decode_picture(KpH264State *s, const uint8_t *data, uint32_t n, uint32_t *pts, uint8_t *out, unsigned pitch,
                          uint32_t luma)
{
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    int r = av_new_packet(pkt, n);

    if (!r) {
        memcpy(pkt->data, data, n);
        pkt->pts = *pts;
        r = avcodec_send_packet(s->dec, pkt);
    }
    if (!r) {
        r = avcodec_receive_frame(s->dec, f);
    }
    if (!r && (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P)) {
        unsigned w = MIN(f->width, pitch), h = MIN(f->height, luma / pitch);

        for (unsigned y = 0; y < h; y++) {
            memcpy(out + (size_t)y * pitch, f->data[0] + (ptrdiff_t)y * f->linesize[0], w);
        }
        for (unsigned y = 0; y < h / 2; y++) {
            const uint8_t *cb = f->data[1] + (ptrdiff_t)y * f->linesize[1], *cr = f->data[2] + (ptrdiff_t)y * f->linesize[2];
            uint8_t *c = out + luma + (size_t)y * pitch;

            for (unsigned x = 0; x < w / 2; x++) {
                c[2 * x] = cb[x];
                c[2 * x + 1] = cr[x];
            }
        }
        *pts = f->pts;
        r = 1;
    } else if (!r) {
        kp_log("h264: decoded pixel format %d is not 4:2:0\n", f->format);
        r = -1;
    } else if (r == AVERROR(EAGAIN)) {
        r = 0;
    } else {
        kp_log("h264: picture %u not decoded: %s\n", s->frames, av_err2str(r));
        r = -1;
    }
    av_frame_free(&f);
    av_packet_free(&pkt);
    return r;
}
#endif

/* Decode one stream entry into the next free bank; the firmware always gets a picture, a grey one with an error code if
 * need be, as it waits for one per frame. */
static void decode(KpH264State *s, uint8_t entry)
{
    uint32_t in = base(s) + W_RAW_TABLE + entry * 0x40, size = ram_be32(in + 0x18), pts = ram_be32(in + 0xC);
    uint32_t luma = ldl_le_p(s->r + M_PICTURE_LUMA), bytes = ldl_le_p(s->r + M_PICTURE_SIZE);
    unsigned pitch = lduw_le_p(s->r + M_PICTURE_PITCH) & 0x7FF, bank = s->picture;
    uint32_t out = base(s) + W_STREAM_TABLE + bank * 0x60;
    g_autofree uint8_t *stream = NULL, *yuv = NULL;
    int r = -1;

    if (size > W_RING_END - W_RING || !pitch || luma + luma / 2 > bytes || bytes > 1920 * 1088 * 2) {
        kp_log("h264: bad stream entry %u: %u bytes, picture %u + %u, pitch %u\n", entry, size, luma, bytes, pitch);
        return;
    }
    stream = g_malloc(size);
    yuv = g_malloc(bytes);
    kp_time_stop();
    memset(yuv, 0x80, bytes);
#ifdef HAVE_AVCODEC
    if (s->dec) {
        ram_read(base(s) + ram_be32(in + 0x14), stream, size);
        r = decode_picture(s, stream, size, &pts, yuv, pitch, luma);
    }
#endif
    if (r) {
        ram_write(ldl_le_p(s->r + M_PICTURE) + 0x40000000 + bank * bytes, yuv, bytes);
        for (int i = 0; i < 0x60; i += 4) {
            ram_wbe32(out + i, 0);
        }
        ram_wbe32(out, s->frames++);
        ram_wbe32(out + 4, VALID);
        ram_wbe32(out + 0xC, pts);
        ram_wbe32(out + 0x10, pts);        /* decoding time: equal, there are no B frames */
        ram_wbe32(out + 0x40, ram_be32(in));
        ram_wbe32(out + 0x44, r < 0 ? 1 << 16 : 0);
        s->busy |= 1u << bank;
        s->picture = (bank + 1) % PICTURES;
        fifo_push(&s->done, bank);
    }
    kp_time_start();
    fifo_push(&s->raw_free, entry);
    raise_status(s, r ? 0x3000 : 0x2000);
}

/* One entry of f and how many there were (0 = none), for the decoder's queues. */
static void publish_one(KpH264State *s, Fifo *f, unsigned reg)
{
    stw_le_p(s->r + 0x8000 + 2 * (reg - 1), f->n);
    stw_le_p(s->r + 0x8000 + 2 * reg, f->n ? fifo_pop(f) : 0);
}

static void run(KpH264State *s)
{
    if (s->raw.n && (s->enc || (s->decoding && !(s->busy >> s->picture & 1))) && !timer_pending(s->timer)) {
        timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + FRAME_MS);
    } else if (!s->raw.n && s->stopping) {
        s->stopping = false;
        encoder_close(s);
        decoder_close(s);
        raise_status(s, 0x200);
    }
}

static void frame_done(void *opaque)
{
    KpH264State *s = opaque;
    uint8_t bank;

    if (!s->raw.n || (!s->enc && !s->decoding)) {
        return;
    }
    bank = fifo_pop(&s->raw);
    if (s->decoding) {
        decode(s, bank);
        run(s);
        return;
    }
    encode(s, bank);
    fifo_push(&s->raw_free, bank);
    raise_status(s, 0x3000);
    run(s);
}

/* The queue doorbells of the decoder; false: the request is the same for both engines. */
static bool decoder_doorbell(KpH264State *s, uint16_t req)
{
    switch (req) {
    case 1:
        fifo_push(&s->raw, codec_reg(s, R_DEC_REQ) % 32);
        break;
    case 2:
        publish_one(s, &s->raw_free, R_DEC_FREED);
        break;
    case 4:
        publish_one(s, &s->done, R_DEC_DONE);
        break;
    case 8:
        s->busy &= ~(1u << codec_reg(s, R_DEC_RETURN) % 32);
        break;
    default:
        return false;
    }
    raise_status(s, req);
    run(s);
    return true;
}

static void doorbell(KpH264State *s, uint16_t req)
{
    uint8_t v[FIFO_MAX];
    unsigned n;

    if (s->decoding && decoder_doorbell(s, req)) {
        return;
    }
    switch (req) {
    case 1:
        n = take(s, R_RAW_REQ, v);
        for (int i = 0; i < n; i++) {
            fifo_push(&s->raw, v[i] % BANKS);
        }
        break;
    case 2:
        publish(s, &s->raw_free, R_RAW_FREE);
        break;
    case 4:
        publish(s, &s->done, R_STREAM_DONE);
        break;
    case 8:
        n = take(s, R_STREAM_FREE, v);
        for (int i = 0; i < n; i++) {
            uint32_t a = base(s) + W_STREAM_TABLE + v[i] % BANKS * 0x60 + 4;

            ram_wbe32(a, ram_be32(a) & ~VALID);
        }
        break;
    case 0x100:
        if (ldl_le_p(s->r + M_PARAM) == ldl_le_p(s->r + M_BASE) + 0x2000) {
            encoder_close(s);
            decoder_open(s);
        } else {
            decoder_close(s);
            encoder_open(s);
        }
        break;
    case 0x200:
        s->stopping = true;
        run(s);
        return;                            /* answered when the queue is empty */
    case 0x400:
        break;
    default:                               /* 0x1000, 0x2000: "the queue was changed", no answer */
        run(s);
        return;
    }
    raise_status(s, req);
    if ((req == 2 && s->raw_free.n) || (req == 4 && s->done.n)) {
        raise_status(s, req == 2 ? 0x2000 : 0x1000);   /* more than 6 waited */
    }
    run(s);
}

static uint64_t regs_read(void *opaque, hwaddr off, unsigned size)
{
    KpH264State *s = opaque;

    switch (off) {
    case 0x34:
        return s->status;
    case 0x38:
        return s->error;
    default:
        return ldn_le_p(s->r + off, size);
    }
}

static void regs_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    KpH264State *s = opaque;

    switch (off) {
    case 0x34:
        s->status &= ~v;
        break;
    case 0x38:
        s->error &= ~v;
        break;
    default:
        stn_le_p(s->r + off, size, v);
    }
    if (off == 0x8000 + 2 * R_DOORBELL) {
        doorbell(s, v);
    } else if (off == 0x8000 + 2 * R_RUN && v) {
        s->raw.n = s->raw_free.n = s->done.n = s->slot = 0;
        s->ring = W_RING;
        s->stopping = false;
        decoder_close(s);
        s->status = s->error = 0;
        raise_status(s, 0x800);
    }
    update_irq(s);
}

static const MemoryRegionOps regs_ops = {
    .read = regs_read,
    .write = regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static uint64_t ctl_read(void *opaque, hwaddr off, unsigned size)
{
    KpH264State *s = opaque;

    return s->control | (s->control & 0x10000 ? 3 : 0);
}

static void ctl_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    KP_H264(opaque)->control = v;
}

static const MemoryRegionOps ctl_ops = {
    .read = ctl_read,
    .write = ctl_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t macro_read(void *opaque, hwaddr off, unsigned size)
{
    struct Macro *m = opaque;

    return off == 0 ? m->run : off == 0x100 ? m->en : off == 0x200 ? m->st : 0;
}

static void macro_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    struct Macro *m = opaque, *all = m->s->macro;

    if (off == 0) {
        m->run = v;
        m->st |= v & 3 ? 1 : 0x10000;
    } else if (off == 0x100) {
        m->en = v;
    } else if (off == 0x200) {
        m->st &= ~v;
    }
    qemu_set_irq(m->s->macro_irq, (all[0].st & all[0].en) || (all[1].st & all[1].en));
}

static const MemoryRegionOps macro_ops = {
    .read = macro_read,
    .write = macro_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void h264_reset(void *opaque)   /* a power cycle, also in the middle of a recording */
{
    KpH264State *s = opaque;

    timer_del(s->timer);
    encoder_close(s);
    decoder_close(s);
    memset(s->r, 0, sizeof(s->r));
    s->raw.n = s->raw_free.n = s->done.n = s->slot = 0;
    s->control = s->status = s->error = 0;
    s->stopping = false;
    for (int i = 0; i < 2; i++) {
        s->macro[i].run = s->macro[i].en = s->macro[i].st = 0;
    }
    update_irq(s);
    qemu_set_irq(s->macro_irq, 0);
}

static void kp_h264_realize(DeviceState *dev, Error **errp)
{
    KpH264State *s = KP_H264(dev);

    memory_region_init_io(&s->regs, OBJECT(s), &regs_ops, s, "kp-h264", sizeof(s->r));
    memory_region_init_io(&s->ctl, OBJECT(s), &ctl_ops, s, "kp-h264-control", 4);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->regs);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->ctl);
    for (int i = 0; i < 2; i++) {
        s->macro[i].s = s;
        memory_region_init_io(&s->macro[i].mr, OBJECT(s), &macro_ops, &s->macro[i], "kp-h264-macro", 0x204);
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->macro[i].mr);
    }
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->macro_irq);
    s->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, frame_done, s);
    qemu_register_reset(h264_reset, s);
}

static void kp_h264_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_h264_realize;
}

static const TypeInfo kp_h264_types[] = {
    {
        .name = TYPE_KP_H264,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(KpH264State),
        .class_init = kp_h264_class_init,
    },
};

DEFINE_TYPES(kp_h264_types)

/* Log lines for the movie tests: where a REC start got to. */
static bool tap(ARMCPU *cpu, void *opaque)
{
    kp_log("h264: %s\n", (const char *)opaque);
    return false;
}

void kp_stub_h264_init(void)
{
    DeviceState *dev = qdev_new(TYPE_KP_H264);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, 0xD0010000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, 0xD0020000);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 2, 0x2002A100);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 3, 0x20024104);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, kp_irq(H264_GIC));
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 1, kp_irq(MACRO_GIC));
    kp_hook(0x408E772C, KP_DC, tap, (void *)"MovieService::SetupMovieMain");
    kp_hook(0x408E6420, KP_DC, tap, (void *)"MovieService::BootH264Codec");
    kp_hook(0x408E3C8C, KP_DC, tap, (void *)"H264CodecService::StartH264Encode");
}
