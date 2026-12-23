/*
 * JPEG codec (0x24138000) at function level: header analysis and decoding for JpegCodecService (port of
 * emu/soc/stubs/jpeg.py; notes there). The picture is decoded by ImageMagick, spawned like the Python
 * emulator does (decision #22): it gives the same planes, which a library (libjpeg-turbo) would not bit for
 * bit, and the frame comparison with the Python emulator is exact. The stream goes to `magick` through a
 * temporary file (g_spawn_sync has no stdin), the planes come back on stdout. Encoding is in-process with libjpeg
 * (QEMU links it for VNC): HW JPEG live view encodes every frame, and a magick spawn took ~24 ms of each.
 * shortcut: the interrupt follows 1 ms after the codec is started.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "system/reset.h"
#include "kp-hook.h"
#include <jpeglib.h>

#define ANALYZE 0x40508E30       /* JpegCodecService::AnalyzeMarker(this, _, param) */
#define DECODE 0x4050904C        /* JpegCodecService::Decode(this, param) */
#define INT_ENABLE 0x405F0CB0
#define INT_FLAGS 0x405F0CC4
#define INT_CLEAR 0x405F0CD8
#define GET_SIZE 0x40395508      /* (driver, int *width, int *height) */
#define GET_SAMPLING 0x403952A0
#define ENCODE 0x40508AC4        /* JpegCodecService::EncodeProcess(this, listener, param) */
#define GET_CODE_SIZE 0x40395528
#define IRQ 68
#define ANALYZED 0x8
#define DECODED 0x80000000u
#define ENABLE 0x31F
/* sampling codes: 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0, 3 = other */
#define SAMPLING_OTHER 3

static uint32_t code_len;
static uint32_t flags, found_w, found_h, found_sampling = SAMPLING_OTHER, pending;
static QEMUTimer *timer;

/*
 * The codec's interrupt follows 1 ms after the firmware has finished starting it. A hook at the function's entry only notes
 * the flag; the interrupt is timed from the hooks at the function's return sites (`bl` sites found in main.bin), as a
 * timer from the entry could fire before the function body has set up what its interrupt handler looks for (the body
 * runs in real time, and its first run is translated first). ENCODE is hooked at its own `pop pc` instead: the agent
 * and apps call it from outside main.bin, and the fallback held their HW JPEG live view at ~12 FPS. The fallback is long: at
 * 50 ms a vCPU thread that got no host CPU in time lost the interrupt, and the shot hung (no file, no keys).
 */
static void finish(uint32_t flag)
{
    pending |= flag;
    timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 2000000000);   /* only if a call site is unknown */
}

static bool started(ARMCPU *cpu, void *opaque)
{
    if (pending) {
        timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1000000);
    }
    return false;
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

/* "@IN" / "@OUT" inside arg -> path (g_free) */
static char *subst(const char *arg, const char *in, const char *out)
{
    g_auto(GStrv) p1 = g_strsplit(arg, "@IN", -1);
    g_autofree char *a = g_strjoinv(in, p1);
    g_auto(GStrv) p2 = g_strsplit(a, "@OUT", -1);

    return g_strjoinv(out, p2);
}

/* Planar Y, Cb, Cr (w*h + 2 * (w/2) * (h/rows)) -> luma and interleaved chroma planes, `pitch` bytes per row. */
void kp_planes(const uint8_t *yuv, unsigned w, unsigned h, unsigned pitch, unsigned rows, uint8_t *luma, uint8_t *chroma)
{
    unsigned cw = w / 2, ch = (h + rows - 1) / rows;
    const uint8_t *cb = yuv + w * h, *cr = cb + cw * ch;

    memset(luma, 0, (size_t)pitch * h);
    memset(chroma, 0, (size_t)pitch * ch);
    for (unsigned y = 0; y < h; y++) {
        memcpy(luma + (size_t)y * pitch, yuv + (size_t)y * w, w);
    }
    for (unsigned y = 0; y < ch; y++) {
        for (unsigned x = 0; x < cw; x++) {
            chroma[(size_t)y * pitch + 2 * x] = cb[y * cw + x];
            chroma[(size_t)y * pitch + 2 * x + 1] = cr[y * cw + x];
        }
    }
}

/* The reverse: the planar layout magick reads (g_free). */
uint8_t *kp_unplanes(const uint8_t *luma, const uint8_t *chroma, unsigned w, unsigned h, unsigned pitch, unsigned rows)
{
    unsigned cw = w / 2, ch = h / rows;
    uint8_t *yuv = g_malloc((size_t)w * h + 2 * cw * ch), *cb = yuv + w * h, *cr = cb + cw * ch;

    for (unsigned y = 0; y < h; y++) {
        memcpy(yuv + (size_t)y * w, luma + (size_t)y * pitch, w);
    }
    for (unsigned y = 0; y < ch; y++) {
        for (unsigned x = 0; x < cw; x++) {
            cb[y * cw + x] = chroma[(size_t)y * pitch + 2 * x];
            cr[y * cw + x] = chroma[(size_t)y * pitch + 2 * x + 1];
        }
    }
    return yuv;
}

bool kp_magick(const char *const *args, const void *in, size_t n, uint8_t **out, size_t *len)
{
    g_autofree char *inp = NULL, *outp = NULL;
    g_autoptr(GPtrArray) argv = g_ptr_array_new_with_free_func(g_free);
    gint fd = in ? g_file_open_tmp("kp-in-XXXXXX", &inp, NULL) : -1, fd2 = g_file_open_tmp("kp-out-XXXXXX", &outp, NULL);
    gint status = -1;
    gsize got = 0;
    gchar *data = NULL;
    bool ok = fd2 >= 0 && (!in || (fd >= 0 && write(fd, in, n) == n));

    if (fd >= 0) {
        close(fd);
    }
    if (fd2 >= 0) {
        close(fd2);
    }
    g_ptr_array_add(argv, g_strdup("magick"));
    for (; *args; args++) {
        g_ptr_array_add(argv, subst(*args, inp ? inp : "", outp ? outp : ""));
    }
    g_ptr_array_add(argv, NULL);
    kp_time_stop();
    ok = ok && g_spawn_sync(NULL, (char **)argv->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                            G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status, NULL) &&
         status == 0 && g_file_get_contents(outp, &data, &got, NULL);
    kp_time_start();
    if (inp) {
        unlink(inp);
    }
    if (outp) {
        unlink(outp);
    }
    *out = (uint8_t *)data;
    *len = got;
    return ok;
}

/* Decode to luma and interleaved Cb Cr planes of `pitch` bytes per row (framesource.to_planes); false on failure. */
static bool decode_planes(const uint8_t *stream, size_t n, unsigned src_w, unsigned src_h, unsigned w, unsigned h,
                          unsigned pitch, unsigned sampling, uint8_t *luma, uint8_t *chroma)
{
    bool resize = w != src_w || h != src_h;
    g_autofree char *size = g_strdup_printf("%ux%u!", w, h);
    g_autofree uint8_t *yuv = NULL;
    size_t len = 0;
    unsigned rows = sampling == 2 ? 2 : 1, cw = w / 2, ch = (h + rows - 1) / rows;
    /* rows and columns only up to the end of the last block are padding, as the codec writes whole blocks */
    bool pad = resize && w >= src_w && w - src_w < 16 && h >= src_h && h - src_h < 16;
    const char *args[] = { "jpeg:@IN", pad ? "-extent" : resize ? "-resize" : "-strip", resize ? size : "-strip", "-sampling-factor",
                           sampling == 2 ? "4:2:0" : "4:2:2", "-interlace", "plane", "-depth", "8", "yuv:@OUT", NULL };

    if (!kp_magick(args, stream, n, &yuv, &len) || len != (size_t)w * h + 2 * cw * ch) {
        return false;
    }
    kp_planes(yuv, w, h, pitch, rows, luma, chroma);
    return true;
}

/* param: +0 stream, +4 luma plane, +8 chroma plane, +0x10 stream size, halfwords +0x14 pitch (0 = width),
 * +0x16 width, +0x18 height; bytes +0x1a sampling found, +0x20 sampling the caller wants */
static bool analyze(ARMCPU *cpu, void *opaque)
{
    uint32_t param = kp_arg(cpu, 2), stream = kp_r32(cpu, param), size = kp_r32(cpu, param + 0x10);
    g_autofree uint8_t *data = g_malloc(size);

    code_len = 0;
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

    code_len = 0;
    kp_time_stop();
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
    if (!decode_planes(data, size, src_w, src_h, width, height, pitch, sampling, lp, cp)) {
        kp_log("jpeg: %ux%u picture not decoded (magick missing or failed); black instead\n", width, height);
        memset(lp, 0, pitch * height);
        memset(cp, 0x80, pitch * ((height + rows - 1) / rows));
    }
    kp_write(cpu, luma, lp, pitch * height);
    kp_write(cpu, chroma, cp, pitch * ((height + rows - 1) / rows));
    kp_time_start();
    finish(DECODED);
    return false;
}

struct jpeg_err {
    struct jpeg_error_mgr mgr;
    jmp_buf jump;
};

static void jpeg_fail(j_common_ptr ci)
{
    longjmp(((struct jpeg_err *)ci->err)->jump, 1);
}

/*
 * libjpeg's stream (malloc) with the codec's header: both quantization tables in one segment, then the restart interval,
 * then the frame header (as in the pictures inside the camera's own DNG and PEF files). The firmware patches the height of a
 * movie's thumbnail at byte 0x93, where this layout has it.
 */
static uint8_t *camera_header(uint8_t *jpg, size_t *len, unsigned restart)
{
    enum { TABLE = 69, FRAME = 2 + 2 * TABLE };   /* SOI, two segments of marker, length, table id and 64 values */
    unsigned head = restart ? 0x8E : 0x88;
    uint8_t *out;

    if (*len < FRAME + 2 || jpg[2] != 0xFF || jpg[3] != 0xDB || jpg[FRAME] != 0xFF || jpg[FRAME + 1] != 0xC0) {
        return jpg;
    }
    out = malloc(*len - FRAME + head);
    memcpy(out, "\xFF\xD8\xFF\xDB\x00\x84", 6);
    memcpy(out + 6, jpg + 6, TABLE - 4);
    memcpy(out + 6 + TABLE - 4, jpg + 6 + TABLE, TABLE - 4);
    if (restart) {
        memcpy(out + 0x88, "\xFF\xDD\x00\x04", 4);
        stw_be_p(out + 0x8C, restart);
    }
    memcpy(out + head, jpg + FRAME, *len - FRAME);
    *len = *len - FRAME + head;
    free(jpg);
    return out;
}

/*
 * Luma and interleaved Cb Cr planes (`pitch` bytes per row, chroma rows = luma rows / `rows`) -> a baseline JPEG
 * (malloc) of ow x oh, `d` times smaller than the planes: luma averaged over d x d, chroma sampled. No JFIF segment:
 * the firmware puts its own Exif header after the SOI. `restart`: MCUs per restart interval, 0 = none. The header is laid
 * out as the camera's (camera_header). NULL on a libjpeg error.
 */
static uint8_t *jpeg_encode(const uint8_t *l, const uint8_t *c, unsigned pitch, unsigned rows, unsigned ow, unsigned oh,
                            unsigned d, int quality, unsigned restart, size_t *len)
{
    struct jpeg_compress_struct ci;
    struct jpeg_err err;
    /* our own first buffer: libjpeg frees only buffers it grew itself, so a longjmp after a grow leaves `out` valid
     * to free (jpeg_mem_dest's own 4 KB buffer would be freed by it and then again by us) */
    unsigned long size = 64 * 1024;
    unsigned char *out = malloc(size), *first = out;
    g_autofree uint8_t *line = g_malloc(ow * 3);
    JSAMPROW row = line;

    ci.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = jpeg_fail;   /* the default exit()s QEMU */
    if (setjmp(err.jump)) {
        jpeg_destroy_compress(&ci);
        free(first);   /* term_destination never ran: `out` is still ours */
        return NULL;
    }
    jpeg_create_compress(&ci);
    jpeg_mem_dest(&ci, &out, &size);
    ci.image_width = ow;
    ci.image_height = oh;
    ci.input_components = 3;
    ci.in_color_space = JCS_YCbCr;
    jpeg_set_defaults(&ci);
    jpeg_set_quality(&ci, quality, TRUE);
    ci.write_JFIF_header = FALSE;
    ci.restart_interval = restart;
    ci.comp_info[0].v_samp_factor = rows;   /* h 2 from the defaults: 4:2:0 or 4:2:2 */
    jpeg_start_compress(&ci, TRUE);
    for (unsigned y = 0; y < oh; y++) {
        const uint8_t *cr = c + (size_t)(y * d / rows) * pitch;

        for (unsigned x = 0; x < ow; x++) {
            unsigned sum = 0;

            for (unsigned j = 0; j < d; j++) {
                for (unsigned i = 0; i < d; i++) {
                    sum += l[(size_t)(y * d + j) * pitch + x * d + i];
                }
            }
            line[3 * x] = sum / (d * d);
            line[3 * x + 1] = cr[x * d / 2 * 2];
            line[3 * x + 2] = cr[x * d / 2 * 2 + 1];
        }
        jpeg_write_scanlines(&ci, &row, 1);
    }
    jpeg_finish_compress(&ci);
    jpeg_destroy_compress(&ci);
    if (out != first) {
        free(first);   /* the output outgrew it: libjpeg's grown buffer is the result */
    }
    *len = size;
    return camera_header(out, len, restart);
}

/* param: +0 luma, +4 chroma (Cb Cr interleaved), +0xc stream buffer, halfwords +0x10 pitch, +0x12 width, +0x14 height,
 * +0x16 restart interval, +0x18 stream space, bytes +0x24 scaled down, +0x25 divisor (2, 4, 8), +0x26 sampling (1 = 4:2:2, 2 = 4:2:0).
 * libjpeg encodes the planes in-process (jpeg_encode). */
static bool encode(ARMCPU *cpu, void *opaque)
{
    static const struct { uint8_t divisor, step_w, step_h; } steps[] = { { 2, 0x40, 0x10 }, { 4, 0x40, 0x20 }, { 8, 0x80, 0x40 } };
    static const int qualities[] = { 92, 80, 60, 40 };
    uint32_t param = kp_arg(cpu, 2), luma = kp_r32(cpu, param), chroma = kp_r32(cpu, param + 4),
             stream = kp_r32(cpu, param + 0xC), space = kp_r32(cpu, param + 0x18);
    uint16_t v[4];
    uint8_t opt[3];
    unsigned pitch, w, h, ow, oh, rows;
    g_autofree uint8_t *data = NULL;
    size_t len = 0;

    kp_time_stop();
    kp_read(cpu, param + 0x10, v, 8);
    kp_read(cpu, param + 0x24, opt, 3);
    pitch = le16_to_cpu(v[0]);
    w = ow = le16_to_cpu(v[1]);
    h = oh = le16_to_cpu(v[2]);
    rows = opt[2] == 2 ? 2 : 1;
    if (opt[0]) {
        for (int i = 0; i < ARRAY_SIZE(steps); i++) {
            if (steps[i].divisor == opt[1]) {   /* a scaled encode rounds down to whole blocks first */
                w = w / steps[i].step_w * steps[i].step_w;
                h = h / (steps[i].step_h * rows) * steps[i].step_h * rows;
                ow = w / opt[1];
                oh = h / opt[1];
            }
        }
    }
    if ((opt[2] == 1 || opt[2] == 2) && w && h) {
        /* chroma: rows rounded up (an odd height reads row h/rows) and 2 B of slack (an odd width with pitch == w
         * reads Cr one past the row) */
        size_t cbytes = (size_t)pitch * ((h + rows - 1) / rows);
        g_autofree uint8_t *l = g_malloc((size_t)pitch * h), *c = g_malloc0(cbytes + 2);

        kp_read(cpu, luma, l, (size_t)pitch * h);
        kp_read(cpu, chroma, c, cbytes);
        for (int i = 0; i < ARRAY_SIZE(qualities); i++) {
            g_free(data);
            data = jpeg_encode(l, c, pitch, rows, ow, oh, w / ow, qualities[i], le16_to_cpu(v[3]), &len);
            if (!data || len <= space) {
                break;
            }
        }
    }
    if (!data || !len || len > space) {
        kp_log("jpeg: %ux%u picture not encoded (libjpeg failed, sampling code %u, or over %u bytes); "
               "the firmware gets an empty stream\n", w, h, opt[2], space);
        len = 0;
    } else {
        kp_write(cpu, stream, data, len);
        kp_log("jpeg: encoded %ux%u at 0x%08x -> %ux%u, %zu bytes\n", w, h, luma, ow, oh, len);
    }
    code_len = len;
    kp_time_start();
    finish(DECODED);   /* the same flag ends an encode */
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
    return kp_return(cpu, code_len);
}

/* a power cycle: no decode or encode in flight, nothing found */
static void jpeg_reset(void *opaque)
{
    timer_del(timer);
    flags = pending = code_len = found_w = found_h = 0;
    found_sampling = SAMPLING_OTHER;
}

void kp_stub_jpeg_init(void)
{
    timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, interrupt, NULL);
    qemu_register_reset(jpeg_reset, NULL);
    kp_hook(ANALYZE, KP_DC, analyze, NULL);
    kp_hook(0x403B32D4, KP_DC, started, NULL);   /* after the call of ANALYZE */
    kp_hook(0x40508C38, KP_DC, started, NULL);   /* ENCODE: its pop pc (see finish) */
    kp_hook(0x405092D0, KP_DC, started, NULL);   /* DECODE */
    kp_hook(DECODE, KP_DC, decode, NULL);
    kp_hook(ENCODE, KP_DC, encode, NULL);
    kp_hook(GET_CODE_SIZE, KP_DC, code_size, NULL);
    kp_hook(INT_ENABLE, KP_DC, enable, NULL);
    kp_hook(INT_FLAGS, KP_DC, get_flags, NULL);
    kp_hook(INT_CLEAR, KP_DC, clear, NULL);
    kp_hook(GET_SIZE, KP_DC, get_size, NULL);
    kp_hook(GET_SAMPLING, KP_DC, get_sampling, NULL);
}
