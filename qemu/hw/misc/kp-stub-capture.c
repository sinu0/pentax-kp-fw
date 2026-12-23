/*
 * Fake photo (port of emu/soc/stubs/capture.py; the long notes are there): a full press of the shutter ends in a
 * developed frame taken from a host picture (the machine property `photo`, default ImageMagick's `logo:`), or from the
 * newest frame of a camera or video live-view source when `photo` is not set. Release permission, no AE sensor, the
 * sensor link, the read-out (VD wait, "Cis Not Found" path), development of the full frame and the 720x480 one, the
 * resizer (thumbnail, playback) done by magick, the SR IC build date for the makernote.
 * The JPEG encode itself is kp-stub-jpeg.c.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "kp-hook.h"
#include "kp-liveview.h"
#include "qapi/visitor.h"

#define RELEASE_CHECK_UPDATE 0x4045F5A4   /* ReleaseCheckService: refresh of its state bytes (this) */
#define USER_INFO_SERVICE 0x6C            /* this+0x6c: UserDataInformationService, two 0xb7-byte buffers at [+4]+4, [+8]+4 */
#define RING_ITEM 0x61
#define AE_SENSOR_VALID_LOG 0x40936778    /* in AeSensorControl::Initialize, r4 = this */
#define AE_EXPOSURE_SENT 0x4092E578       /* CaptureBayerService (r4) sent AeSensorControl the exposure between two frames: r0 = accepted */
#define AE_WRITE_OUT 0x409108F0           /* FUN_409108f0: the AE program write-out, runs all the time */
#define AE_BV_READ 0x40912184             /* FUN_40911f48 (AE program inputs): r0 = AE id 0x2b, the photometry's Bv */
#define REGISTRY 0x41049D84               /* CameraInformationServiceFactory: +0x08 StateInformationService, +0x14 AeInformationService */
#define PHOTOMETRY_DONE 0x4104E6E7        /* CaptureAssociatedDataHelper +0x3c3: photometry done in this power hold */
#define TRAINING_COMPLETE 0x403D6260      /* SLVS-EC input driver: PPU status bits 1 and 0 */
#define STANDBY_IN_COMPLETE 0x403D6230
#define WAIT_VD 0x4092F118                /* CaptureBayerService: wait for the sensor's VD (this, timeout ms) */
#define FIRST_VD_TIMED 0x40934CDC         /* r0 = ms the first VD took, r4 = this; +0x72: m_PpuObReadComp */
#define RESIZER_STARTED 0x406C72E4        /* MultipleImageProcessService polls these for up to 5 s */
#define RESIZER_BUSY 0x406C5D90
#define DEVELOPED 0x403AFFFC              /* the development wait: r4 = develop config */
#define RESIZE 0x403BCD04                 /* ConvertYCbCrResolution(this, {source, destination descriptor}, ...) */
#define PIPE_CONVERT_0 0x403B0900         /* f(service, config): ConvertResolution on scaler 0; the movie frames (0x708004, 0x708007) */
#define PIPE_CONVERT_1 0x403A8150         /* the same on scaler 1 */
#define ZOOM_CONVERT 0x403B5428           /* the `bl ConvertResolution` in the rectangle op of ResizePipeService (0x708003) */
#define MOVIE_CONVERT 0x403B5548          /* the same in ConvertH264FormatResolution: a decoded movie picture to the display's size */
#define SRIC_DATE_WANTED 0x405EE970       /* DebugService: format the SR IC's build date (this, &version, char *text) */
#define SRIC_INFO 0x44                    /* this+0x44: SricInformationService, block buffers at [+0x40]+4, [+0x44]+4 */
#define SEARCH 0x4000                     /* the descriptor of an output lies within this many bytes of the develop config */

/* waits for the completion interrupt of an image macro that is not modelled: `bl EventFlag::Wait...` sites,
 * replaced by `mov r0, #1` */
static const uint32_t waits_skipped[] = {
    0x403B4198,   /* ProPipeService: PRO (pre-process) pass over the bayer frame */
    0x403AFFFC,   /* ColorProcessPipeService: bayer -> YCbCr development */
    /* high-ISO noise reduction, picture unchanged: */
    0x403BC350,   /* NoiseExtractPipeService, from ISO 3200 */
    0x403BAF58,   /* YCbCrOperationPipeService, its small filter (ISO 3200, 6400) */
    0x403BAA90,   /* ... and the four passes of the large one (from ISO 12800) */
    0x403BA218,
    0x403B912C,
    0x403B8A28,
    0x403AB3FC,   /* BayerOperationPipeService, from ISO 12800: AdjustFrameSubtract */
    0x403AE44C,   /* ... and RunIip, both paths */
    0x403AE7AC,
    0x403BD450,   /* ResolutionConvertService::ConvertYCbCrResolution: resizer, first pass */
    0x403BD7B0,   /* the same, second pass */
    0x403BE020,   /* ResolutionConvertService::ConvertResolution: the rectangle scaler of the playback zoom */
};
static const uint32_t outputs[] = { 0x30, 0xA4, 0x118 };   /* develop config: +0 enabled, +4 luma, +8 chroma, +0x3c pitch */

static char *photo;
#define GRAB_TIMEOUT_MS 5000
static GHashTable *resize_cache;   /* checksum -> GBytes of luma then chroma */

static bool ae_sensor_off(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, cpu->env.regs[4] + 0xC, 0);
    return false;
}

/* Continuous drive: the sensor is exposed between two frames and the next frame waits for its end (0x40E0002, flag 0x4000000)
 * with no time limit. AeSensorControl without a sensor never reports that end, so the shot hung with the GUI: say that no
 * exposure runs, and clear the control's own "exposing" byte as the read-out event does. */
static bool ae_exposure_over(ARMCPU *cpu, void *opaque)
{
    if (cpu->env.regs[0]) {
        kp_w8(cpu, kp_r32(cpu, cpu->env.regs[4] + 0x58) + 0x35, 0);
        cpu->env.regs[0] = 0;
    }
    return false;
}

static uint8_t kp_r8x(ARMCPU *cpu, uint32_t addr)
{
    uint8_t v = 0;

    kp_read(cpu, addr, &v, 1);
    return v;
}

/* the data byte 0 of an information service: buffers at `first` and `first` + 4 from the service, index after them (bit 15: write on) */
static uint8_t service_byte(ARMCPU *cpu, uint32_t svc, uint32_t first, uint32_t off)
{
    uint32_t idx = kp_r32(cpu, svc + first + 8);

    return kp_r8x(cpu, kp_r32(cpu, svc + first + 4 * ((idx & 0x8000) ? (~idx & 1) : (idx & 1))) + 4 + off);
}

/* shortcut: photometry done is faked at power hold (Bv stays the AE defaults, no scene), so the status screen shows Tv/Av in P;
 * upgrade when the AE sensor is modelled (docs/qemu-plan.md Q8) */
static bool photometry_done(ARMCPU *cpu, void *opaque)
{
    uint32_t state = kp_r32(cpu, REGISTRY + 8);

    if (state && (service_byte(cpu, state, 4, 0) & 0x80)) {
        kp_w8(cpu, PHOTOMETRY_DONE, 1);
    }
    return false;
}

static int32_t scene_ev = 10;   /* QOM /machine scene-ev: the scene's EV at ISO 100 */

static void visit_scene_ev(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_int32(v, name, &scene_ev, errp);
}

/* shortcut: the viewfinder Bv is the scene-ev knob, handed to the AE program where it reads the photometry's result (AE id
 * 0x2b, which the AE sensor path writes: Bv in 1/32 EV + 0x140, 0 = none) into calc+0x5a; flat scene, no metering pattern,
 * no sensor timing. Upgrade to the AE sensor itself (docs/qemu-plan.md Q8) when the pattern or the light's colour matters. */
static bool ae_bv(ARMCPU *cpu, void *opaque)
{
    cpu->env.regs[0] = MAX(1, 0x140 + 32 * (scene_ev - 5));   /* Bv = EV - Sv, Sv 5 at ISO 100 */
    return false;
}

static bool allow_ring(ARMCPU *cpu, void *opaque)
{
    uint32_t service = kp_r32(cpu, kp_arg(cpu, 0) + USER_INFO_SERVICE);

    for (int i = 1; i <= 2; i++) {
        kp_w8(cpu, kp_r32(cpu, service + 4 * i) + 4 + RING_ITEM, 1);
    }
    return false;
}

static bool sric_date(ARMCPU *cpu, void *opaque)
{
    static const char date[] = "20170101000000";
    uint32_t service = kp_r32(cpu, kp_arg(cpu, 0) + SRIC_INFO);

    for (int i = 0; i < 2; i++) {
        uint32_t at = kp_r32(cpu, service + 0x40 + 4 * i) + 4 + 8;
        uint8_t cur[sizeof(date) - 1];

        kp_read(cpu, at, cur, sizeof(cur));
        for (int k = 0; k < sizeof(cur); k++) {
            if (cur[k]) {
                goto have;
            }
        }
        kp_write(cpu, at, date, sizeof(cur));
have:   ;
    }
    return false;
}

static bool cis_not_found(ARMCPU *cpu, void *opaque)
{
    cpu->env.regs[0] = 1001;
    kp_w8(cpu, cpu->env.regs[4] + 0x72, 1);
    return false;
}

static bool ret(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, (uintptr_t)opaque);
}

static bool just_return(ARMCPU *cpu, void *opaque)
{
    return kp_jump(cpu, cpu->env.regs[14]);   /* r0 unchanged */
}

/* an image macro's completion wait: `mov r0, #1` in place of the call */
static bool wait_skipped(ARMCPU *cpu, void *opaque)
{
    cpu->env.regs[0] = 1;
    return kp_jump(cpu, kp_hook_pc() + 4);
}

/*
 * One plane stretched from sw x sh to dw x dh with a triangle filter (bilinear up, box-like down: its support grows with
 * the reduction), separably. In-process replacement of magick's -resize for the per-frame live-view path.
 */
static void scale_plane(const uint8_t *src, unsigned sw, unsigned sh, uint8_t *dst, unsigned dw, unsigned dh)
{
    g_autofree float *tmp = g_new(float, (size_t)dw * sh);
    /* shortcut: at most 64 taps, so reductions over 32x are truncated; fine for 2000x800 -> 720x480 */
    enum { TAPS = 64 };
    g_autofree float *wts = g_new(float, (size_t)MAX(dw, dh) * TAPS);
    g_autofree int *first = g_new(int, MAX(dw, dh)), *count = g_new(int, MAX(dw, dh));

    for (int pass = 0; pass < 2; pass++) {
        unsigned n = pass ? dh : dw, from = pass ? sh : sw;
        double scale = (double)from / n, support = MAX(1.0, scale);

        for (unsigned i = 0; i < n; i++) {
            double c = (i + 0.5) * scale - 0.5;
            int lo = MAX(0, (int)ceil(c - support)), hi = MIN((int)from - 1, (int)floor(c + support));
            int taps = MAX(1, MIN(hi - lo + 1, TAPS));
            float *w = wts + (size_t)i * TAPS, sum = 0;

            for (int k = 0; k < taps; k++) {
                w[k] = MAX(0.0, 1.0 - fabs(lo + k - c) / support);
                sum += w[k];
            }
            if (sum <= 0) {   /* no tap inside the support: nearest */
                lo = MIN(MAX((int)c, 0), (int)from - 1);
                w[0] = 1;
                sum = 1;
                taps = 1;
            }
            for (int k = 0; k < taps; k++) {
                w[k] /= sum;
            }
            first[i] = lo;
            count[i] = taps;
        }
        if (!pass) {
            for (unsigned l = 0; l < sh; l++) {
                for (unsigned i = 0; i < dw; i++) {
                    const uint8_t *row = src + (size_t)l * sw + first[i];
                    const float *w = wts + (size_t)i * TAPS;
                    float acc = 0;

                    for (int k = 0; k < count[i]; k++) {
                        acc += w[k] * row[k];
                    }
                    tmp[(size_t)l * dw + i] = acc;
                }
            }
        } else {
            for (unsigned i = 0; i < dh; i++) {
                const float *w = wts + (size_t)i * TAPS;

                for (unsigned x = 0; x < dw; x++) {
                    float acc = 0.5f;

                    for (int k = 0; k < count[i]; k++) {
                        acc += w[k] * tmp[(size_t)(first[i] + k) * dw + x];
                    }
                    dst[(size_t)i * dw + x] = acc > 255 ? 255 : (uint8_t)acc;
                }
            }
        }
    }
}

/* Planar Y, Cb, Cr of sw x sh (chroma sw/2 x sh/srows) stretched to dw x dh (chroma dw/2 x dh/drows); g_free. */
static uint8_t *scale_yuv(const uint8_t *yuv, unsigned sw, unsigned sh, unsigned srows, unsigned dw, unsigned dh,
                          unsigned drows)
{
    unsigned scw = sw / 2, sch = sh / srows, dcw = dw / 2, dch = dh / drows;
    uint8_t *out = g_malloc((size_t)dw * dh + 2 * dcw * dch);

    scale_plane(yuv, sw, sh, out, dw, dh);
    for (int c = 0; c < 2; c++) {
        scale_plane(yuv + (size_t)sw * sh + (size_t)c * scw * sch, scw, sch, out + (size_t)dw * dh + (size_t)c * dcw * dch,
                    dcw, dch);
    }
    return out;
}

/*
 * Luma and chroma planes of a picture stretched to w x h (yuv from magick): `src` are magick's input arguments, `in` its
 * data when it reads stdin-like input (@IN). rows = luma rows per chroma row. false on failure.
 */
static bool planes_from(const char *const *src, const void *in, size_t n, unsigned w, unsigned h, unsigned pitch,
                        unsigned rows, uint8_t *luma, uint8_t *chroma)
{
    g_autofree char *size = g_strdup_printf("%ux%u!", w, h);
    g_autofree uint8_t *yuv = NULL;
    g_autoptr(GPtrArray) a = g_ptr_array_new();
    size_t len = 0;

    for (; *src; src++) {
        g_ptr_array_add(a, (char *)*src);
    }
    for (const char *t[] = { "-auto-orient", "-resize", size, "-colorspace", "sRGB", "-sampling-factor",
                             rows == 2 ? "4:2:0" : "4:2:2", "-interlace", "plane", "-depth", "8", "yuv:@OUT" }, **p = t;
         p < t + ARRAY_SIZE(t); p++) {
        g_ptr_array_add(a, (char *)*p);
    }
    g_ptr_array_add(a, NULL);
    if (!kp_magick((const char *const *)a->pdata, in, n, &yuv, &len) || len != (size_t)w * h + 2 * (w / 2) * (h / rows)) {
        return false;
    }
    kp_planes(yuv, w, h, pitch, rows, luma, chroma);
    return true;
}

/* Size of the output whose planes are luma/chroma with `pitch`: the recipe near the config holds a descriptor
 * (luma, chroma, then halfwords width, height, pitch at +0xc). */
static bool size_of(ARMCPU *cpu, uint32_t config, uint32_t luma, uint32_t chroma, unsigned pitch, unsigned *w, unsigned *h)
{
    g_autofree uint8_t *near = g_malloc(2 * SEARCH);

    kp_read(cpu, config - SEARCH, near, 2 * SEARCH);
    for (unsigned at = 0; at + 0x12 <= 2 * SEARCH; at += 4) {
        uint32_t l, c;
        uint16_t d[3];

        memcpy(&l, near + at, 4);
        memcpy(&c, near + at + 4, 4);
        if (le32_to_cpu(l) != luma || le32_to_cpu(c) != chroma) {
            continue;
        }
        memcpy(d, near + at + 0xC, 6);
        if (le16_to_cpu(d[2]) == pitch && le16_to_cpu(d[0]) && le16_to_cpu(d[0]) <= pitch && le16_to_cpu(d[1])) {
            *w = le16_to_cpu(d[0]);
            *h = le16_to_cpu(d[1]);
            return true;
        }
    }
    return false;
}

static bool develop(ARMCPU *cpu, void *opaque)
{
    uint32_t config = cpu->env.regs[4];

    kp_time_stop();
    for (int i = 0; i < ARRAY_SIZE(outputs); i++) {
        uint8_t enabled;
        uint16_t p16;
        uint32_t luma = kp_r32(cpu, config + outputs[i] + 4), chroma = kp_r32(cpu, config + outputs[i] + 8);
        unsigned pitch, w = 0, h = 0;
        g_autofree uint8_t *lp = NULL, *cp = NULL;
        bool done = false;

        kp_read(cpu, config + outputs[i], &enabled, 1);
        if (!enabled) {
            continue;
        }
        kp_read(cpu, config + outputs[i] + 0x3C, &p16, 2);
        pitch = le16_to_cpu(p16);
        if (size_of(cpu, config, luma, chroma, pitch, &w, &h)) {
            int fw, fh;
            KpYuv fmt;
            GBytes *grab = NULL;

            if (!photo) {   /* live view's newest frame, else a fresh grab (a camera opens now, with the clock frozen) */
                DeviceState *fs = kp_framesrc_get();

                grab = kp_liveview_latest(&fw, &fh, &fmt);
                if (!grab && fs) {
                    fw = 1920;
                    fh = 1080;
                    fmt = KP_YUV420;
                    grab = kp_framesrc_grab(fs, fw, fh, fmt, GRAB_TIMEOUT_MS);
                    if (!grab && *kp_framesrc_error(fs)) {
                        kp_log("capture: no frame from the source (%s); using the test picture\n", kp_framesrc_error(fs));
                    } else if (!grab && strcmp(kp_framesrc_spec(fs), "test:")) {
                        kp_log("capture: source %s gave no frame in %d ms; using the test picture\n", kp_framesrc_spec(fs),
                               GRAB_TIMEOUT_MS);
                    }
                }
            }

            lp = g_malloc((size_t)pitch * h);
            cp = g_malloc((size_t)pitch * h);
            if (grab) {   /* the newest frame of a camera or video, stretched */
                g_autofree uint8_t *yuv = scale_yuv(g_bytes_get_data(grab, NULL), fw, fh, fmt == KP_YUV420 ? 2 : 1, w, h, 1);

                kp_planes(yuv, w, h, pitch, 1, lp, cp);
                done = true;
                g_bytes_unref(grab);
            } else {
                const char *src[] = { photo ? photo : "logo:", NULL };

                done = planes_from(src, NULL, 0, w, h, pitch, 1, lp, cp);
            }
        }
        if (!done) {
            kp_log("capture: output at 0x%08x not filled (size %ux%u; magick missing or failed)\n", luma, w, h);
            continue;
        }
        kp_write(cpu, luma, lp, (size_t)pitch * h);
        kp_write(cpu, chroma, cp, (size_t)pitch * h);
        kp_log("capture: developed %ux%u at 0x%08x, chroma 0x%08x, pitch %u\n", w, h, luma, chroma, pitch);
    }
    kp_time_start();
    return wait_skipped(cpu, NULL);
}

typedef struct {
    uint8_t sampling;
    uint32_t luma, chroma;
    uint16_t w, h, pitch, x, y;
} Desc;

static Desc read_desc(ARMCPU *cpu, uint32_t at)
{
    uint16_t v[9];
    Desc d = { .luma = kp_r32(cpu, at + 4), .chroma = kp_r32(cpu, at + 8) };

    kp_read(cpu, at, &d.sampling, 1);
    kp_read(cpu, at + 0x10, v, 12);
    d.w = le16_to_cpu(v[0]);
    d.h = le16_to_cpu(v[1]);
    d.pitch = le16_to_cpu(v[2]);
    d.x = le16_to_cpu(v[4]);
    d.y = le16_to_cpu(v[5]);
    return d;
}

/* ConvertYCbCrResolution: the first descriptor's rectangle stretched into the second's (the thumbnail, playback) */
static bool resize(ARMCPU *cpu, void *opaque)
{
    uint32_t list = kp_arg(cpu, 1);
    Desc s = read_desc(cpu, kp_r32(cpu, list)), d = read_desc(cpu, kp_r32(cpu, list + 4));
    unsigned srows = s.sampling == 2 ? 2 : 1, drows = d.sampling == 2 ? 2 : 1;
    size_t ysize = (size_t)s.pitch * s.h, csize = (size_t)s.pitch * (s.h / srows), dy = (size_t)d.pitch * d.h,
           dc = (size_t)d.pitch * (d.h / drows);
    g_autofree uint8_t *yb = g_malloc(ysize), *cb = g_malloc(csize);
    g_autofree char *key = NULL;
    g_autofree uint8_t *dl = g_malloc(dy), *dcr = g_malloc(dc);
    g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_MD5);
    GBytes *hit;
    int64_t t0 = g_get_monotonic_time();
    bool ok;

    kp_time_stop();
    kp_read(cpu, s.luma + s.pitch * s.y + s.x, yb, ysize);
    kp_read(cpu, s.chroma + s.pitch * (s.y / srows) + s.x, cb, csize);
    g_checksum_update(sum, yb, ysize);
    g_checksum_update(sum, cb, csize);
    key = g_strdup_printf("%ux%u/%u/%u>%ux%u/%u/%u/%s", s.w, s.h, s.pitch, srows, d.w, d.h, d.pitch, drows,
                          g_checksum_get_string(sum));
    hit = resize_cache ? g_hash_table_lookup(resize_cache, key) : NULL;
    if (hit) {
        memcpy(dl, g_bytes_get_data(hit, NULL), dy);
        memcpy(dcr, (const uint8_t *)g_bytes_get_data(hit, NULL) + dy, dc);
        ok = true;
    } else {
        g_autofree uint8_t *yuv = kp_unplanes(yb, cb, s.w, s.h, s.pitch, srows);
        g_autofree uint8_t *scaled = scale_yuv(yuv, s.w, s.h, srows, d.w, d.h, drows);

        kp_planes(scaled, d.w, d.h, d.pitch, drows, dl, dcr);
        ok = true;
        if (ok) {
            g_autofree uint8_t *both = g_malloc(dy + dc);

            memcpy(both, dl, dy);
            memcpy(both + dy, dcr, dc);
            if (!resize_cache || g_hash_table_size(resize_cache) >= 8) {
                if (resize_cache) {
                    g_hash_table_destroy(resize_cache);
                }
                resize_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
            }
            g_hash_table_insert(resize_cache, g_strdup(key), g_bytes_new(both, dy + dc));
        }
        kp_log("capture: resized %ux%u (%s) -> %ux%u (%s) at 0x%08x%s, %ld ms\n", s.w, s.h, srows == 2 ? "4:2:0" : "4:2:2", d.w,
               d.h, drows == 2 ? "4:2:0" : "4:2:2", d.luma, ok ? "" : ": failed, left empty", (long)((g_get_monotonic_time() - t0) / 1000));
    }
    if (ok) {
        kp_write(cpu, d.luma + d.pitch * d.y + d.x, dl, dy);
        kp_write(cpu, d.chroma + d.pitch * (d.y / drows) + d.x, dcr, dc);
    }
    kp_time_start();
    return false;
}

/*
 * ResolutionConvertService::ConvertResolution: a source window stretched to a destination layer (the playback zoom, a
 * movie frame on its way to the codec or back). The callers' calls are skipped;
 * config (r1) offsets: +1 source sampling (2 = 4:2:0, 5 = the codec's 4:2:0), +4/+8 source luma/chroma, +0x10 pitch, +0x14/+0x16 size;
 * +0x18 destination sampling, +0x1c/+0x20 luma/chroma, +0x28 pitch, +0x2c/+0x2e size, +0x34/+0x36 position;
 * +0x30/+0x32 window origin in pixels, +0x44/+0x48 source pixels per destination pixel (16.16), used if byte +0x3a is set;
 * if not, the window is the source size and fills the destination.
 * shortcut: the window origin is rounded down to even pixels and its sub-pixel part dropped; 4:4:4 sources are not drawn.
 */
static void convert_resolution(ARMCPU *cpu, uint32_t cfg)
{
    static char logged[128];
    g_autofree char *what = NULL;
    uint32_t luma = kp_r32(cpu, cfg + 4), chroma = kp_r32(cpu, cfg + 8);
    uint32_t dluma = kp_r32(cpu, cfg + 0x1C), dchroma = kp_r32(cpu, cfg + 0x20);
    uint32_t sx = kp_r32(cpu, cfg + 0x44), sy = kp_r32(cpu, cfg + 0x48);
    uint16_t v[8], dpos[2];
    uint8_t samp[2], ratio;
    unsigned spitch, sw, sh, dpitch, dw, dh, ox, oy, ww, wh, rows, drows;

    kp_read(cpu, cfg + 1, &samp[0], 1);
    kp_read(cpu, cfg + 0x18, &samp[1], 1);
    kp_read(cpu, cfg + 0x3A, &ratio, 1);
    kp_read(cpu, cfg + 0x10, v, 8);
    spitch = le16_to_cpu(v[0]);
    sw = le16_to_cpu(v[2]);
    sh = le16_to_cpu(v[3]);
    kp_read(cpu, cfg + 0x28, v, 8);
    dpitch = le16_to_cpu(v[0]);
    dw = le16_to_cpu(v[2]);
    dh = le16_to_cpu(v[3]);
    kp_read(cpu, cfg + 0x30, v, 8);
    ox = le16_to_cpu(v[0]) & ~1u;
    oy = le16_to_cpu(v[1]) & ~1u;
    dpos[0] = le16_to_cpu(v[2]);
    dpos[1] = le16_to_cpu(v[3]);
    rows = samp[0] == 2 || samp[0] == 5 ? 2 : 1;
    drows = samp[1] == 2 || samp[1] == 5 ? 2 : 1;
    ww = (ratio ? MIN(((uint64_t)dw * sx >> 16) + 3, sw - ox) : sw) & ~1u;
    wh = (ratio ? MIN(((uint64_t)dh * sy >> 16) + 3, sh - oy) : sh) & ~1u;
    if (samp[0] == 1 || !ww || !wh || !dw || !dh) {
        kp_log("capture: zoom of a %ux%u source (sampling %u) not drawn\n", sw, sh, samp[0]);
    } else {
        g_autofree uint8_t *yb = g_malloc((size_t)spitch * wh), *cb = g_malloc((size_t)spitch * (wh / rows));
        g_autofree uint8_t *dl = g_malloc((size_t)dpitch * dh), *dcr = g_malloc((size_t)dpitch * (dh / drows));
        g_autofree uint8_t *yuv = NULL, *scaled = NULL;
        int64_t t0 = g_get_monotonic_time();

        kp_time_stop();
        kp_read(cpu, luma + spitch * oy + ox, yb, (size_t)spitch * wh);
        kp_read(cpu, chroma + spitch * (oy / rows) + ox, cb, (size_t)spitch * (wh / rows));
        yuv = kp_unplanes(yb, cb, ww, wh, spitch, rows);
        scaled = scale_yuv(yuv, ww, wh, rows, dw, dh, drows);
        kp_planes(scaled, dw, dh, dpitch, drows, dl, dcr);
        kp_write(cpu, dluma + dpitch * dpos[1] + dpos[0], dl, (size_t)dpitch * dh);
        kp_write(cpu, dchroma + dpitch * (dpos[1] / drows) + dpos[0], dcr, (size_t)dpitch * (dh / drows));
        what = g_strdup_printf("capture: zoom window %ux%u at (%u,%u) of %ux%u -> %ux%u", ww, wh, ox, oy, sw, sh, dw, dh);
        if (strcmp(what, logged)) {        /* a recording converts the same window for every frame */
            g_strlcpy(logged, what, sizeof(logged));
            kp_log("%s, %ld ms\n", what, (long)((g_get_monotonic_time() - t0) / 1000));
        }
        kp_time_start();
    }
}

static bool zoom_convert(ARMCPU *cpu, void *opaque)
{
    convert_resolution(cpu, kp_arg(cpu, 1));
    return kp_jump(cpu, kp_hook_pc() + 4);
}

/* The two small services that pass a message's config on to ConvertResolution (movie frames for the codec and others) */
static bool pipe_convert(ARMCPU *cpu, void *opaque)
{
    convert_resolution(cpu, kp_arg(cpu, 1));
    return kp_return(cpu, 0);
}

void kp_stub_capture_init(const char *photo_spec)
{
    photo = g_strdup(photo_spec);
    kp_hook(SRIC_DATE_WANTED, KP_DC, sric_date, NULL);
    kp_hook(RELEASE_CHECK_UPDATE, KP_DC, allow_ring, NULL);
    kp_hook(AE_SENSOR_VALID_LOG, KP_DC, ae_sensor_off, NULL);
    kp_hook(AE_EXPOSURE_SENT, KP_DC, ae_exposure_over, NULL);
    kp_hook(AE_WRITE_OUT, KP_DC, photometry_done, NULL);
    kp_hook(AE_BV_READ, KP_DC, ae_bv, NULL);
    object_property_add(qdev_get_machine(), "scene-ev", "int32", visit_scene_ev, visit_scene_ev, NULL, NULL);
    kp_hook(TRAINING_COMPLETE, KP_DC, ret, (void *)1);
    kp_hook(STANDBY_IN_COMPLETE, KP_DC, ret, (void *)1);
    kp_hook(WAIT_VD, KP_DC, just_return, NULL);
    kp_hook(FIRST_VD_TIMED, KP_DC, cis_not_found, NULL);
    for (int i = 0; i < ARRAY_SIZE(waits_skipped); i++) {
        if (waits_skipped[i] != DEVELOPED) {
            kp_hook(waits_skipped[i], KP_DC, wait_skipped, NULL);
        }
    }
    kp_hook(DEVELOPED, KP_DC, develop, NULL);
    kp_hook(RESIZE, KP_DC, resize, NULL);
    kp_hook(PIPE_CONVERT_0, KP_DC, pipe_convert, NULL);
    kp_hook(PIPE_CONVERT_1, KP_DC, pipe_convert, NULL);
    kp_hook(ZOOM_CONVERT, KP_DC, zoom_convert, NULL);
    kp_hook(MOVIE_CONVERT, KP_DC, zoom_convert, NULL);
    kp_hook(RESIZER_STARTED, KP_DC, ret, (void *)1);
    kp_hook(RESIZER_BUSY, KP_DC, ret, (void *)0);
}
