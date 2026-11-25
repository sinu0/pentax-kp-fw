/*
 * JPEG codec (0x24138000) at function level: header analysis and decoding for JpegCodecService (port of
 * emu/soc/stubs/jpeg.py; notes there). The picture is decoded by ImageMagick, spawned like the Python
 * emulator does (decision #22): it gives the same planes, which a library (libjpeg-turbo) would not bit for
 * bit, and the frame comparison with the Python emulator is exact. The stream goes to `magick` through a
 * temporary file (g_spawn_sync has no stdin), the planes come back on stdout.
 * shortcut: no encoder (capture, Q4); the interrupt follows 1 ms after the codec is started.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "kp-hook.h"

#define ANALYZE 0x40508E30       /* JpegCodecService::AnalyzeMarker(this, _, param) */
#define DECODE 0x4050904C        /* JpegCodecService::Decode(this, param) */
#define INT_ENABLE 0x405F0CB0
#define INT_FLAGS 0x405F0CC4
#define INT_CLEAR 0x405F0CD8
#define GET_SIZE 0x40395508      /* (driver, int *width, int *height) */
#define GET_SAMPLING 0x403952A0
#define GET_CODE_SIZE 0x40395528
#define IRQ 68
#define ANALYZED 0x8
#define DECODED 0x80000000u
#define ENABLE 0x31F
/* sampling codes: 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0, 3 = other */
#define SAMPLING_OTHER 3

static uint32_t flags, found_w, found_h, found_sampling = SAMPLING_OTHER, pending;
static QEMUTimer *timer;

static void finish(uint32_t flag)
{
    pending |= flag;
    timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
}

static void interrupt(void *opaque)
{
    flags |= pending;
    pending = 0;
    qemu_set_irq(kp_irq(IRQ), 1);
}

/* width, height, sampling code of a JPEG stream's frame header; false when it has none */
static bool header(const uint8_t *s, size_t n, uint32_t *w, uint32_t *h, uint32_t *sampling)
{
    for (size_t at = 2; at + 4 <= n && s[at] == 0xFF; at += 2 + (s[at + 2] << 8 | s[at + 3])) {
        uint8_t marker = s[at + 1];

        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (at + 20 > n || s[at + 9] != 3) {
                *sampling = SAMPLING_OTHER;   /* not three components: width and height only */
            } else if (s[at + 14] == 0x11 && s[at + 17] == 0x11) {
                *sampling = s[at + 11] == 0x22 ? 2 : s[at + 11] == 0x21 ? 1 : s[at + 11] == 0x11 ? 0 : SAMPLING_OTHER;
            } else {
                *sampling = SAMPLING_OTHER;
            }
            *h = s[at + 5] << 8 | s[at + 6];
            *w = s[at + 7] << 8 | s[at + 8];
            return true;
        }
    }
    return false;
}

/* Decode to luma and interleaved Cb Cr planes of `pitch` bytes per row (framesource.to_planes); false on failure. */
static bool decode_planes(const uint8_t *stream, size_t n, unsigned w, unsigned h, unsigned pitch, unsigned sampling,
                          bool resize, uint8_t *luma, uint8_t *chroma)
{
    g_autofree char *in = NULL, *out = NULL, *src = NULL, *dst = NULL, *size = g_strdup_printf("%ux%u!", w, h);
    g_autofree gchar *yuv = NULL;
    gsize len = 0;
    unsigned rows = sampling == 2 ? 2 : 1, cw = w / 2, ch = (h + rows - 1) / rows;
    gint fd = g_file_open_tmp("kp-jpeg-XXXXXX", &in, NULL), fd2 = g_file_open_tmp("kp-yuv-XXXXXX", &out, NULL);
    gint status = -1;
    bool ok = fd >= 0 && fd2 >= 0 && write(fd, stream, n) == n;
    const char *argv[16] = { "magick" };
    int k = 1;

    if (fd >= 0) {
        close(fd);
    }
    if (fd2 >= 0) {
        close(fd2);
    }
    src = g_strdup_printf("jpeg:%s", in);
    dst = g_strdup_printf("yuv:%s", out);
    argv[k++] = src;
    if (resize) {
        argv[k++] = "-resize";
        argv[k++] = size;
    }
    for (const char *a[] = { "-sampling-factor", sampling == 2 ? "4:2:0" : "4:2:2", "-interlace", "plane", "-depth", "8" },
         **p = a; p < a + 6; p++) {
        argv[k++] = *p;
    }
    argv[k++] = dst;
    argv[k] = NULL;
    ok = ok && g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                            G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status, NULL) &&
         status == 0 && g_file_get_contents(out, &yuv, &len, NULL) &&
         len == (gsize)w * h + 2 * cw * ch;
    if (in) {
        unlink(in);
    }
    if (out) {
        unlink(out);
    }
    if (!ok) {
        return false;
    }
    memset(luma, 0, pitch * h);
    memset(chroma, 0, pitch * ch);
    for (unsigned r = 0; r < h; r++) {
        memcpy(luma + r * pitch, yuv + r * w, w);
    }
    for (unsigned r = 0; r < ch; r++) {
        for (unsigned c = 0; c < cw; c++) {
            chroma[r * pitch + 2 * c] = yuv[w * h + r * cw + c];
            chroma[r * pitch + 2 * c + 1] = yuv[w * h + cw * ch + r * cw + c];
        }
    }
    return true;
}

/* param: +0 stream, +4 luma plane, +8 chroma plane, +0x10 stream size, halfwords +0x14 pitch (0 = width),
 * +0x16 width, +0x18 height; bytes +0x1a sampling found, +0x20 sampling the caller wants */
static bool analyze(ARMCPU *cpu, void *opaque)
{
    uint32_t param = kp_arg(cpu, 2), stream = kp_r32(cpu, param), size = kp_r32(cpu, param + 0x10);
    g_autofree uint8_t *data = g_malloc(size);

    kp_read(cpu, stream, data, size);
    if (header(data, size, &found_w, &found_h, &found_sampling)) {
        finish(ANALYZED);
    } else {
        kp_log("jpeg: no frame header in the stream; the firmware's alarm will end the wait\n");
    }
    return false;
}

static bool decode(ARMCPU *cpu, void *opaque)
{
    uint32_t param = kp_arg(cpu, 1), stream = kp_r32(cpu, param), luma = kp_r32(cpu, param + 4),
             chroma = kp_r32(cpu, param + 8), size = kp_r32(cpu, param + 0x10);
    uint16_t pitch = 0, dst_w = 0, dst_h = 0;
    uint8_t want;
    g_autofree uint8_t *data = g_malloc(size);
    uint32_t src_w, src_h, src_sampling, sampling, width, height;
    unsigned rows;
    g_autofree uint8_t *lp = NULL, *cp = NULL;

    kp_read(cpu, stream, data, size);
    kp_read(cpu, param + 0x14, &pitch, 2);
    kp_read(cpu, param + 0x16, &dst_w, 2);
    kp_read(cpu, param + 0x18, &dst_h, 2);
    kp_read(cpu, param + 0x20, &want, 1);
    if (!header(data, size, &src_w, &src_h, &src_sampling)) {
        src_w = found_w;
        src_h = found_h;
        src_sampling = found_sampling;
    }
    sampling = want == 1 || want == 2 ? want : src_sampling == 1 || src_sampling == 2 ? src_sampling : 2;
    width = dst_w ? le16_to_cpu(dst_w) : src_w;
    height = dst_h ? le16_to_cpu(dst_h) : src_h;
    pitch = pitch ? le16_to_cpu(pitch) : width;
    rows = sampling == 2 ? 2 : 1;
    lp = g_malloc0(pitch * height);
    cp = g_malloc(pitch * ((height + rows - 1) / rows));
    if (!decode_planes(data, size, width, height, pitch, sampling, width != src_w || height != src_h, lp, cp)) {
        kp_log("jpeg: %ux%u picture not decoded (magick missing or failed); black instead\n", width, height);
        memset(lp, 0, pitch * height);
        memset(cp, 0x80, pitch * ((height + rows - 1) / rows));
    }
    kp_write(cpu, luma, lp, pitch * height);
    kp_write(cpu, chroma, cp, pitch * ((height + rows - 1) / rows));
    finish(DECODED);
    return false;
}

static bool enable(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, ENABLE);
}

static bool get_flags(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, flags);
}

static bool clear(ARMCPU *cpu, void *opaque)
{
    flags &= ~kp_arg(cpu, 1);
    if (!flags) {
        qemu_set_irq(kp_irq(IRQ), 0);
    }
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool get_size(ARMCPU *cpu, void *opaque)
{
    kp_w32(cpu, kp_arg(cpu, 1), found_w);
    kp_w32(cpu, kp_arg(cpu, 2), found_h);
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool get_sampling(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, found_sampling);
}

static bool code_size(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, 0);   /* no encoder yet */
}

void kp_stub_jpeg_init(void)
{
    timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, interrupt, NULL);
    kp_hook(ANALYZE, KP_DC, analyze, NULL);
    kp_hook(DECODE, KP_DC, decode, NULL);
    kp_hook(GET_CODE_SIZE, KP_DC, code_size, NULL);
    kp_hook(INT_ENABLE, KP_DC, enable, NULL);
    kp_hook(INT_FLAGS, KP_DC, get_flags, NULL);
    kp_hook(INT_CLEAR, KP_DC, clear, NULL);
    kp_hook(GET_SIZE, KP_DC, get_size, NULL);
    kp_hook(GET_SAMPLING, KP_DC, get_sampling, NULL);
}
