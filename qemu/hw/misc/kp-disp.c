/*
 * KP display controller at 0x200C0000 (port of emu/soc/devices/disp.py and emu/soc/frame.py).
 *
 * Two identical interfaces, HDMI (0x0000) and LCD (0x4000), each with four 4 KB blocks: main layer
 * (YCbCr picture), output, OSD 0, OSD 1. Every register is storage; a trigger reads back "running" (3)
 * or "stopped" (2); a running output raises the vsync interrupt at 60 Hz (flags are write-1-to-clear).
 *
 * The LCD picture is composed like frame.py: main layer (YCbCr 4:2:0, full-range BT.601, luminance alarm),
 * then OSD 0 and OSD 1 (RGBA8888, straight alpha) over it; a stopped output is black, FDOEN shows FODATA.
 * It is composed when the console is updated (a display window, or QMP `screendump`), at the size of the
 * layers (720x480 for the GUI). Scaling to the 640x480 panel and the colour matrices are not applied.
 * Save the picture: QMP `screendump` (filename, format png) on the first console.
 * Live view without a console update: `-global kp-disp.shm=PATH` makes the LCD vsync wake a thread that composes the
 * picture (at most ~30 times a host second, outside the BQL) and, when it
 * differs from the last one, copy it into the file PATH (mmap-ed, 32-byte header: "KPFB", width, height, stride,
 * u64 sequence at offset 16, odd while the pixels are being written; then width x height x4 bytes B G R A).
 * Output: sysbus IRQ 0 = HDMI vsync, 1 = LCD vsync.
 */
#include "qemu/osdep.h"
#include <sys/mman.h>
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "qemu/thread.h"
#include "qemu/rcu.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "system/address-spaces.h"
#include "ui/console.h"
#include "ui/surface.h"
#include "qom/object.h"
#include <math.h>
#include "kp-ui.h"

#define TYPE_KP_DISP "kp-disp"
OBJECT_DECLARE_SIMPLE_TYPE(KpDispState, KP_DISP)

#define HDMI 0
#define LCD 1
#define SIZE 0x8000
#define MAIN 0x0000
#define OUT 0x1000
#define OSD0 0x2000
#define OSD1 0x3000
#define TRG 0x100
#define INTE 0x110
#define INTF 0x114
#define TRG_START 1
#define TRG_RUNNING 3
#define TRG_STOPPED 2
#define INT_VSYNC (1u << 16)
#define INT_ALL 0x13131u
#define VSYNC_NS 16666667

#define IDT 0x200
#define MAIN_YCC420 4
#define OSD_RGBA8888 0
#define M_ISIZE 0x204
#define M_YSA0 0x210
#define M_CSA0 0x220
#define M_YHGA 0x240
#define M_CHGA 0x250
#define O_TDSTA 0x208
#define O_ISIZE0 0x400
#define O_SA0 0x440
#define O_HGA0 0x4C0
#define O_DSTA0 0x500
#define O_AREN 0x540
#define FDOEN 0x410
#define FODATA 0x414
#define YWTH 0x310
#define YWHS0 0x318
#define YWHS1 0x31C
#define YWLS0 0x320
#define YWLS1 0x324
#define YWBLINK 0x328
#define DEFAULT_W 720
#define DEFAULT_H 480
/* shortcut: layers larger than this are skipped, frame.py would build a canvas of any size */
#define MAX_DIM 4096
#define BLACK 0xFF000000u
#define SHM_HDR 32
#define SHM_MAX_W 1280
#define SHM_MAX_H 800
#define SHM_MIN_MS 33   /* compose for the viewer at most ~30 times a host second */

typedef struct KpDispState KpDispState;

typedef struct {
    KpDispState *s;
    int iface;
    QEMUTimer *timer;
} KpVsync;

struct KpDispState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq[2];
    uint8_t mem[SIZE];      /* the registers, little-endian */
    KpVsync vsync[2];
    bool ticking[2];
    uint64_t vsyncs[2];     /* per interface, for the luminance alarm's blink */
    QemuConsole *con;
    char *shm_path;         /* property shm: frame file for the viewer, NULL = none */
    uint8_t *shm;
    QemuThread shm_thread;
    QemuEvent shm_kick;     /* set by the LCD vsync and reset: compose for shm */
};

static uint32_t reg(KpDispState *s, hwaddr off)
{
    return ldl_le_p(s->mem + off);
}

static void reg_set(KpDispState *s, hwaddr off, uint32_t v)
{
    stl_le_p(s->mem + off, v);
}

static void set_flags(KpDispState *s, int iface, uint32_t flags)
{
    hwaddr out = (hwaddr)iface << 14 | OUT;

    reg_set(s, out | INTF, flags);
    qemu_set_irq(s->irq[iface], !!(flags & reg(s, out | INTE) & INT_ALL));
}

static void vsync(void *opaque)
{
    KpVsync *v = opaque;
    KpDispState *s = v->s;
    hwaddr out = (hwaddr)v->iface << 14 | OUT;

    if ((reg(s, out | TRG) & 3) != TRG_RUNNING) {
        s->ticking[v->iface] = false;
        return;
    }
    timer_mod(v->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + VSYNC_NS);
    s->vsyncs[v->iface]++;
    set_flags(s, v->iface, reg(s, out | INTF) | INT_VSYNC);
    if (v->iface == LCD && s->shm) {
        qemu_event_set(&s->shm_kick);
    }
}

/* The firmware reads some registers bytewise, so every byte address has a row. */
static uint64_t disp_read(void *opaque, hwaddr off, unsigned size)
{
    KpDispState *s = opaque;

    return ldn_le_p(s->mem + off, size);
}

static void disp_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
    KpDispState *s = opaque;
    int iface = off >> 14;
    unsigned block = off & 0x3000, r = off & 0xFFF;

    if (r == TRG) {
        bool running = (val & 3) == TRG_START;

        reg_set(s, off, (val & ~3u) | (running ? TRG_RUNNING : TRG_STOPPED));
        if (block == OUT && running && !s->ticking[iface]) {
            s->ticking[iface] = true;
            timer_mod(s->vsync[iface].timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + VSYNC_NS);
        }
    } else if (block == OUT && r == INTF) {
        set_flags(s, iface, reg(s, off) & ~(uint32_t)val);
    } else {
        stn_le_p(s->mem + off, size, val);
        if (block == OUT && r == INTE) {
            set_flags(s, iface, reg(s, (hwaddr)iface << 14 | OUT | INTF));
        }
    }
}

static const MemoryRegionOps disp_ops = {
    .read = disp_read,
    .write = disp_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---- frame composition (emu/soc/frame.py) ---- */

/* Pixels are u32 0xFFRRGGBB, the layout of the console surface (x8r8g8b8). */
static uint32_t ycc(unsigned y, unsigned cb, unsigned cr)
{
    double v[3] = {
        y + 1.402 * ((int)cr - 128),
        y - 0.344136 * ((int)cb - 128) - 0.714136 * ((int)cr - 128),
        y + 1.772 * ((int)cb - 128),
    };
    uint32_t c[3];

    for (int i = 0; i < 3; i++) {   /* lrint: ties to even, like Python's round() */
        long n = lrint(v[i]);
        c[i] = n < 0 ? 0 : n > 255 ? 255 : n;
    }
    return BLACK | c[0] << 16 | c[1] << 8 | c[2];
}

/* Straight-alpha blend of an OSD pixel over an opaque one. */
static uint32_t over(uint32_t src, uint32_t dst)
{
    unsigned a = src >> 24;
    uint32_t out = BLACK;

    if (a == 255) {
        return src;
    }
    for (int shift = 0; shift < 24; shift += 8) {
        out |= ((src >> shift & 255) * a + (dst >> shift & 255) * (255 - a) + 127) / 255 << shift;
    }
    return out;
}

typedef struct {
    bool osd;
    uint32_t x, y, w, h;        /* OSD: position; main: x = y = 0 */
    uint32_t ya, ypitch, ca, cpitch;   /* main: luma and chroma planes; OSD: ya, ypitch = address, pitch */
    bool alarm;
    uint32_t pick[256];         /* alarm colour by luma, 0 = the picture shows */
    uint8_t *data;              /* the rows read from guest RAM, NULL = unreadable */
} Layer;

/* The luminance alarm as it shows now: false when nothing is replaced. */
static bool alarm_pick(KpDispState *s, int iface, uint32_t *pick)
{
    hwaddr main = (hwaddr)iface << 14 | MAIN;
    uint32_t blink = reg(s, main | YWBLINK), th = reg(s, main | YWTH);
    unsigned on = (blink & 0x3F) + 1, off = (blink >> 8 & 0x3F) + 1;   /* (inferred) */
    unsigned high = th & 0xFFFF, low = th >> 16;
    bool any = false;
    static const hwaddr regs[2][2] = { { YWHS0, YWHS1 }, { YWLS0, YWLS1 } };

    if (s->vsyncs[iface] % (on + off) >= on) {
        return false;
    }
    memset(pick, 0, 256 * sizeof(*pick));
    for (int k = 0; k < 2; k++) {
        uint32_t en = reg(s, main | regs[k][0]), col = reg(s, main | regs[k][1]);

        if (!(en & 1)) {
            continue;
        }
        for (unsigned y = 0; y < 256; y++) {
            if (k == 0 ? (y << 8) > high : (y << 8) < low) {
                pick[y] = ycc(en >> 24, col >> 8 & 0xFF, col >> 24);
            }
            any |= pick[y] != 0;
        }
    }
    return any;
}

static bool read_guest(hwaddr addr, uint8_t *buf, size_t len)
{
    return address_space_read(&address_space_memory, addr, MEMTXATTRS_UNSPECIFIED,
                              buf, len) == MEMTX_OK;
}

/* A layer's rows from guest RAM: main = (luma row, chroma row) pairs, OSD = RGBA rows. */
static bool layer_read(Layer *l)
{
    size_t row = l->osd ? 4 * (size_t)l->w : 2 * (size_t)l->w;

    l->data = g_try_malloc(row * l->h ?: 1);
    if (!l->data) {
        return false;
    }
    for (uint32_t r = 0; r < l->h; r++) {
        uint8_t *d = l->data + r * row;

        if (l->osd ? !read_guest(l->ya + (hwaddr)r * l->ypitch, d, row)
                   : !read_guest(l->ya + (hwaddr)r * l->ypitch, d, l->w) ||
                     !read_guest(l->ca + (hwaddr)(r / 2) * l->cpitch, d + l->w, l->w)) {
            g_free(l->data);
            l->data = NULL;
            return false;
        }
    }
    return true;
}

/* What the LCD shows: false while the output is stopped. Fills `forced` (FDOEN) or up to 3 layers. */
static bool layers(KpDispState *s, int iface, bool *forced, uint32_t *forced_px, Layer *out, int *n)
{
    hwaddr base = (hwaddr)iface << 14;
    hwaddr main = base | MAIN;

    *n = 0;
    *forced = false;
    if ((reg(s, base | OUT | TRG) & 3) != TRG_RUNNING) {
        return false;
    }
    if (reg(s, base | OUT | FDOEN) & 1) {
        uint32_t f = reg(s, base | OUT | FODATA);   /* Y in the low byte */

        *forced = true;
        *forced_px = ycc(f & 0xFF, f >> 8 & 0xFF, f >> 16 & 0xFF);
        return true;
    }
    if ((reg(s, main | TRG) & 3) == TRG_RUNNING && reg(s, main | IDT) == MAIN_YCC420) {
        uint32_t size = reg(s, main | M_ISIZE);
        Layer l = { .w = size & 0xFFFF, .h = size >> 16, .ya = reg(s, main | M_YSA0),
                    .ypitch = reg(s, main | M_YHGA), .ca = reg(s, main | M_CSA0),
                    .cpitch = reg(s, main | M_CHGA) };

        l.alarm = alarm_pick(s, iface, l.pick);
        out[(*n)++] = l;
    }
    for (hwaddr osd = base | OSD0; osd <= (base | OSD1); osd += OSD1 - OSD0) {
        if ((reg(s, osd | TRG) & 3) == TRG_RUNNING && (reg(s, osd | O_AREN) & 1) &&
            reg(s, osd | IDT) == OSD_RGBA8888) {
            uint32_t t = reg(s, osd | O_TDSTA), d = reg(s, osd | O_DSTA0), size = reg(s, osd | O_ISIZE0);
            Layer l = { .osd = true, .x = (t & 0xFFFF) + (d & 0xFFFF), .y = (t >> 16) + (d >> 16),
                        .w = size & 0xFFFF, .h = size >> 16, .ya = reg(s, osd | O_SA0),
                        .ypitch = reg(s, osd | O_HGA0) };

            out[(*n)++] = l;
        }
    }
    return true;
}

/* The layers to show (the number) and the picture's size. */
static int plan(KpDispState *s, int iface, Layer *ls, bool *forced, uint32_t *forced_px, uint32_t *wp, uint32_t *hp)
{
    int n, keep = 0;
    uint32_t width = 0, height = 0;

    layers(s, iface, forced, forced_px, ls, &n);
    for (int i = 0; i < n; i++) {
        uint32_t w = ls[i].x + ls[i].w, h = ls[i].y + ls[i].h;

        if (w > MAX_DIM || h > MAX_DIM) {
            continue;
        }
        ls[keep++] = ls[i];
        width = MAX(width, w);
        height = MAX(height, h);
    }
    n = keep;
    if (!n) {
        width = DEFAULT_W;
        height = DEFAULT_H;
    }
    *wp = width;
    *hp = height;
    return n;
}

/* Paint the planned layers into `pixels` (`stride` bytes a row). Reads guest RAM, needs no BQL. */
static void paint(Layer *ls, int n, bool forced, uint32_t forced_px, uint8_t *pixels, size_t stride,
                  uint32_t width, uint32_t height)
{
    for (uint32_t y = 0; y < height; y++) {
        uint32_t *row = (uint32_t *)(pixels + (size_t)y * stride);

        for (uint32_t x = 0; x < width; x++) {
            row[x] = forced ? forced_px : BLACK;
        }
    }
    for (int i = 0; i < n; i++) {
        Layer *l = &ls[i];

        if (!layer_read(l)) {   /* the layer's address is not RAM (yet) */
            continue;
        }
        for (uint32_t r = 0; r < l->h; r++) {
            uint32_t *dst = (uint32_t *)(pixels + (size_t)(r + l->y) * stride) + l->x;

            if (l->osd) {
                const uint8_t *p = l->data + (size_t)r * 4 * l->w;

                for (uint32_t x = 0; x < l->w; x++, p += 4) {   /* bytes R G B A */
                    dst[x] = over((uint32_t)p[3] << 24 | p[0] << 16 | p[1] << 8 | p[2], dst[x]);
                }
            } else {
                const uint8_t *luma = l->data + (size_t)r * 2 * l->w, *chroma = luma + l->w;

                for (uint32_t x = 0; x < l->w; x++) {
                    /* an odd width has no Cr for the last pixel (frame.py would drop it); the GUI's widths are even */
                    uint32_t px = ycc(luma[x], chroma[x & ~1u], chroma[MIN(x | 1u, l->w - 1)]);

                    dst[x] = l->alarm && l->pick[luma[x]] ? l->pick[luma[x]] : px;
                }
            }
        }
        g_free(l->data);
    }
}

/* Compose the interface's picture into its console surface (resized to the layers). */
static void compose(KpDispState *s, int iface)
{
    Layer ls[3];
    bool forced;
    uint32_t forced_px = 0, width, height;
    int n = plan(s, iface, ls, &forced, &forced_px, &width, &height);
    DisplaySurface *surf;

    if (qemu_console_get_width(s->con, 0) != width || qemu_console_get_height(s->con, 0) != height) {
        qemu_console_resize(s->con, width, height);
    }
    surf = qemu_console_surface(s->con);
    if (surface_bits_per_pixel(surf) == 32) {
        paint(ls, n, forced, forced_px, surface_data(surf), surface_stride(surf), width, height);
    }
}

/*
 * The frame file's thread: compose the LCD into a buffer and copy it into the file when it changed; the sequence is
 * odd while the pixels are written. Off the main loop and without the BQL: the ~4 ms compose held there stalled the
 * guest's MMIO and timers, and live-view AF under MTTCG ended out of focus (docs/af-loop-model.md 4.1).
 * The registers are read unlocked; a torn frame only shows in the viewer.
 */
static void *shm_thread(void *opaque)
{
    KpDispState *s = opaque;
    uint8_t *buf = g_malloc((size_t)SHM_MAX_W * SHM_MAX_H * 4), *data = s->shm + SHM_HDR;

    rcu_register_thread();   /* for address_space_read */
    for (;;) {
        Layer ls[3];
        bool forced;
        uint32_t forced_px = 0, w, h;
        uint64_t seq = ldq_le_p(s->shm + 16);
        int n;

        qemu_event_wait(&s->shm_kick);
        qemu_event_reset(&s->shm_kick);
        n = plan(s, LCD, ls, &forced, &forced_px, &w, &h);
        if (w <= SHM_MAX_W && h <= SHM_MAX_H) {
            size_t len = (size_t)w * h * 4;

            paint(ls, n, forced, forced_px, buf, w * 4, w, h);
            if (ldl_le_p(s->shm + 4) != w || ldl_le_p(s->shm + 8) != h || !seq || memcmp(data, buf, len)) {
                stq_le_p(s->shm + 16, seq + 1);
                smp_wmb();
                stl_le_p(s->shm + 4, w);
                stl_le_p(s->shm + 8, h);
                stl_le_p(s->shm + 12, w * 4);
                memcpy(data, buf, len);
                smp_wmb();
                stq_le_p(s->shm + 16, seq + 2);
            }
        }
        g_usleep(SHM_MIN_MS * 1000);
    }
    return NULL;
}

static bool disp_gfx_update(void *opaque)
{
    KpDispState *s = opaque;

    compose(s, LCD);
    qemu_console_update_full(s->con);
    return true;
}

static void disp_invalidate(void *opaque)
{
}

static const GraphicHwOps disp_gfx_ops = {
    .invalidate = disp_invalidate,
    .gfx_update = disp_gfx_update,
};

/* ---- device ---- */

static void kp_disp_realize(DeviceState *dev, Error **errp)
{
    KpDispState *s = KP_DISP(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &disp_ops, s, "kp-disp", SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    for (int i = 0; i < 2; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
        s->vsync[i] = (KpVsync){ .s = s, .iface = i };
        s->vsync[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, vsync, &s->vsync[i]);
    }
    s->con = qemu_graphic_console_create(dev, 0, &disp_gfx_ops, s);
    qemu_console_resize(s->con, DEFAULT_W, DEFAULT_H);
    if (s->shm_path) {
        size_t len = SHM_HDR + (size_t)SHM_MAX_W * SHM_MAX_H * 4;
        int fd = qemu_open_old(s->shm_path, O_RDWR | O_CREAT | O_TRUNC, 0600);

        if (fd < 0 || ftruncate(fd, len) < 0) {
            error_setg_errno(errp, errno, "kp-disp shm %s", s->shm_path);
            return;
        }
        s->shm = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (s->shm == MAP_FAILED) {
            s->shm = NULL;
            error_setg_errno(errp, errno, "kp-disp shm %s", s->shm_path);
            return;
        }
        memcpy(s->shm, "KPFB", 4);
        qemu_event_init(&s->shm_kick, false);
        qemu_thread_create(&s->shm_thread, "kp-disp-shm", shm_thread, s, QEMU_THREAD_DETACHED);
    }
}

/* Power-on state, also when the supply is cut: the outputs stop and the LCD picture turns black. */
static void kp_disp_reset(DeviceState *dev)
{
    KpDispState *s = KP_DISP(dev);

    memset(s->mem, 0, sizeof(s->mem));
    for (hwaddr off = TRG; off < SIZE; off += 0x1000) {
        s->mem[off] = TRG_STOPPED;
    }
    for (int i = 0; i < 2; i++) {
        s->ticking[i] = false;
        qemu_set_irq(s->irq[i], 0);
    }
    if (s->shm) {   /* the black picture, also for a machine whose output never starts */
        qemu_event_set(&s->shm_kick);
    }
}

void kp_disp_power_cut(void)
{
    Object *obj = object_resolve_path_type("", TYPE_KP_DISP, NULL);

    if (obj) {
        kp_disp_reset(DEVICE(obj));
    }
}

static const Property kp_disp_props[] = {
    DEFINE_PROP_STRING("shm", KpDispState, shm_path),
};

static void kp_disp_class_init(ObjectClass *oc, const void *data)
{
    device_class_set_props(DEVICE_CLASS(oc), kp_disp_props);
    DEVICE_CLASS(oc)->realize = kp_disp_realize;
    device_class_set_legacy_reset(DEVICE_CLASS(oc), kp_disp_reset);
}

static const TypeInfo kp_disp_info = {
    .name = TYPE_KP_DISP,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpDispState),
    .class_init = kp_disp_class_init,
};

DeviceState *kp_disp_create(hwaddr base, qemu_irq hdmi_irq, qemu_irq lcd_irq)
{
    DeviceState *dev = qdev_new(TYPE_KP_DISP);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    object_property_add_child(qdev_get_machine(), "kp-disp", OBJECT(dev));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, base);
    sysbus_connect_irq(sbd, 0, hdmi_irq);
    sysbus_connect_irq(sbd, 1, lcd_irq);
    return dev;
}

static void kp_disp_register_types(void)
{
    type_register_static(&kp_disp_info);
}

type_init(kp_disp_register_types)
