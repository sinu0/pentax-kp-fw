/* Live-view picture source: ffmpeg child + reader threads, see kp-framesrc.h. Reference: emu/soc/framesource.py. */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qjson.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "qemu/thread.h"
#include "qom/object.h"
#include "kp-framesrc.h"
#ifdef __linux__
#include <sys/ioctl.h>
#include <linux/videodev2.h>
#endif

#define MAX_SIZES 4
#define TEST_SPEC "test:"

typedef enum { K_CAMERA, K_VIDEO, K_IMAGE, K_TEST } Kind;
static const char *const kind_name[] = { "camera", "video", "image", "test" };
static const char *const video_ext[] = { ".mp4", ".mkv", ".mov", ".avi", ".webm", ".m4v", ".mpg", ".mpeg", ".gif" };
static const char *const image_ext[] = { ".jpg", ".jpeg", ".png", ".bmp", ".webp", ".tif", ".tiff" };

typedef struct KpFrameSrc KpFrameSrc;
typedef struct Out {
    KpFrameSrc *src;
    int w, h;
    KpYuv fmt;
    GBytes *frame;          /* newest, under src->lock */
    int fd;                 /* read end while a child runs, else -1 */
    QemuThread thread;
    bool started;
    unsigned gen;           /* the child run this reader belongs to */
    int64_t used;           /* realtime ms of the last ask: a size unasked for a second may be replaced */
} Out;

struct KpFrameSrc {
    DeviceState parent_obj;
    char *media_dir;        /* property */
    char *spec;
    Kind kind;
    QemuMutex lock;         /* frames, error, gen */
    char *error;
    unsigned gen;
    Out outs[MAX_SIZES];
    int nouts;
    GPid pid;               /* 0: no child */
    int err_fd;             /* the child's stderr */
};
OBJECT_DECLARE_SIMPLE_TYPE(KpFrameSrc, KP_FRAMESRC)

static size_t frame_bytes(int w, int h, KpYuv fmt)
{
    return (size_t)w * h + 2 * (size_t)(w / 2) * (h / (fmt == KP_YUV420 ? 2 : 1));
}

static bool has_ext(const char *name, const char *const *list, size_t n)
{
    const char *dot = strrchr(name, '.');

    for (size_t i = 0; dot && i < n; i++) {
        if (!g_ascii_strcasecmp(dot, list[i])) {
            return true;
        }
    }
    return false;
}
#define HAS_EXT(name, list) has_ext(name, list, ARRAY_SIZE(list))

static void set_error(KpFrameSrc *s, const char *msg)
{
    qemu_mutex_lock(&s->lock);
    g_free(s->error);
    s->error = g_strdup(msg);
    qemu_mutex_unlock(&s->lock);
}

static void *reader(void *opaque)
{
    Out *o = opaque;
    KpFrameSrc *s = o->src;
    size_t size = frame_bytes(o->w, o->h, o->fmt);
    bool got = false;

    for (;;) {
        uint8_t *buf = g_malloc(size);
        size_t n = 0;

        while (n < size) {
            ssize_t r = read(o->fd, buf + n, size - n);

            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r <= 0) {
                break;
            }
            n += r;
        }
        qemu_mutex_lock(&s->lock);
        if (n < size || o->gen != s->gen) {
            qemu_mutex_unlock(&s->lock);
            g_free(buf);
            break;
        }
        g_clear_pointer(&o->frame, g_bytes_unref);
        o->frame = g_bytes_new_take(buf, size);
        got = true;
        qemu_mutex_unlock(&s->lock);
    }
    qemu_mutex_lock(&s->lock);
    if (o->gen == s->gen && !*s->error && !(got && s->kind >= K_IMAGE)) {   /* a picture ends after its frame */
        char text[512] = "";
        ssize_t r = read(s->err_fd, text, sizeof(text) - 1);
        char *last = r > 0 ? g_strchomp(text) : text;

        if (strrchr(last, '\n')) {
            last = strrchr(last, '\n') + 1;
        }
        s->error = g_strdup_printf("%s: %s%s", s->spec, *last ? last : "ffmpeg ended",
                                   s->kind == K_CAMERA ? " (camera busy?)" : "");
    }
    qemu_mutex_unlock(&s->lock);
    return NULL;
}

/* Kill the child and join the readers; the frames stay. */
static void stop(KpFrameSrc *s)
{
    qemu_mutex_lock(&s->lock);
    s->gen++;
    qemu_mutex_unlock(&s->lock);
    if (s->pid) {
        kill(s->pid, SIGKILL);
    }
    for (int i = 0; i < s->nouts; i++) {
        if (s->outs[i].started) {
            qemu_thread_join(&s->outs[i].thread);
            s->outs[i].started = false;
        }
        if (s->outs[i].fd >= 0) {
            close(s->outs[i].fd);
            s->outs[i].fd = -1;
        }
    }
    if (s->pid) {
        waitpid(s->pid, NULL, 0);
        g_spawn_close_pid(s->pid);
        s->pid = 0;
    }
    if (s->err_fd >= 0) {
        close(s->err_fd);
        s->err_fd = -1;
    }
}

typedef struct { int src[MAX_SIZES], n; } PipeSetup;

/* In the child: the write ends become fds 3, 4, ... (only dup2, async-signal-safe) */
static void pipes_setup(void *opaque)
{
    PipeSetup *ps = opaque;

    for (int i = 0; i < ps->n; i++) {
        dup2(ps->src[i], 3 + i);
    }
}

static void start(KpFrameSrc *s)
{
    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
    PipeSetup ps;
    int srcfds[MAX_SIZES], dstfds[MAX_SIZES], err_fd = -1, made = 0;
    g_autoptr(GError) err = NULL;
    bool still = s->kind >= K_IMAGE;
    GPid pid;

    stop(s);
    set_error(s, "");
#define ARG(...) g_ptr_array_add(argv, g_strdup_printf(__VA_ARGS__))
    ARG("ffmpeg"); ARG("-loglevel"); ARG("error"); ARG("-nostdin");
    switch (s->kind) {
    case K_CAMERA: ARG("-f"); ARG("v4l2"); ARG("-i"); ARG("%s", s->spec); break;
    case K_VIDEO: ARG("-stream_loop"); ARG("-1"); ARG("-i"); ARG("%s", s->spec); break;
    case K_IMAGE: ARG("-i"); ARG("%s", s->spec); break;
    case K_TEST: ARG("-f"); ARG("lavfi"); ARG("-i"); ARG("testsrc2=size=720x480:rate=30"); break;
    }
    for (int i = 0; i < s->nouts; i++) {
        Out *o = &s->outs[i];
        int p[2];

        if (pipe2(p, O_CLOEXEC) < 0) {
            set_error(s, "cannot create a pipe");
            goto out;
        }
        o->fd = p[0];
        srcfds[made++] = fcntl(p[1], F_DUPFD_CLOEXEC, 10);   /* above the target numbers */
        close(p[1]);
        dstfds[i] = 3 + i;
        o->gen = s->gen;
        ARG("-map"); ARG("0:v:0"); ARG("-vf"); ARG("scale=%d:%d%s", o->w, o->h, s->kind == K_VIDEO ? ",realtime" : "");
        ARG("-pix_fmt"); ARG("%s", o->fmt == KP_YUV420 ? "yuv420p" : "yuv422p");
        if (still) {
            ARG("-frames:v"); ARG("1");
        }
        ARG("-flush_packets"); ARG("1"); ARG("-f"); ARG("rawvideo"); ARG("pipe:%d", dstfds[i]);
    }
    g_ptr_array_add(argv, NULL);
    ps = (PipeSetup){ .n = made };
    memcpy(ps.src, srcfds, sizeof(srcfds));
    if (!g_spawn_async_with_pipes(NULL, (char **)argv->pdata, NULL,
                                  G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL |
                                  G_SPAWN_LEAVE_DESCRIPTORS_OPEN, pipes_setup, &ps,
                                  &pid, NULL, NULL, &err_fd, &err)) {
        g_autofree char *msg = g_strdup_printf("ffmpeg: %s", err->message);

        set_error(s, msg);
        goto out;
    }
    s->pid = pid;
    s->err_fd = err_fd;
    fcntl(err_fd, F_SETFL, O_NONBLOCK);
    for (int i = 0; i < s->nouts; i++) {
        qemu_thread_create(&s->outs[i].thread, "kp-framesrc", reader, &s->outs[i], QEMU_THREAD_JOINABLE);
        s->outs[i].started = true;
    }
out:
    while (made--) {
        close(srcfds[made]);
    }
    for (int i = 0; i < s->nouts && !s->pid; i++) {   /* nothing runs: nobody reads the pipes */
        if (s->outs[i].fd >= 0) {
            close(s->outs[i].fd);
            s->outs[i].fd = -1;
        }
    }
    g_ptr_array_free(argv, TRUE);
}

static bool classify(const char *spec, Kind *kind)
{
    if (!strcmp(spec, TEST_SPEC) || !strcmp(spec, "logo:")) {
        *kind = K_TEST;
    } else if (g_str_has_prefix(spec, "/dev/video")) {
        *kind = K_CAMERA;
        return g_file_test(spec, G_FILE_TEST_EXISTS);
    } else if (HAS_EXT(spec, video_ext)) {
        *kind = K_VIDEO;
        return g_file_test(spec, G_FILE_TEST_IS_REGULAR);
    } else {
        *kind = K_IMAGE;   /* an unknown suffix is left to ffmpeg */
        return g_file_test(spec, G_FILE_TEST_IS_REGULAR);
    }
    return true;
}

static void set_source(Object *obj, const char *value, Error **errp)
{
    KpFrameSrc *s = KP_FRAMESRC(obj);
    Kind kind;

    if (!*value || !classify(value, &kind)) {
        g_autofree char *msg = g_strdup_printf("%s: no such file or device", value);

        set_error(s, msg);
        error_setg(errp, "%s", msg);
        return;
    }
    stop(s);
    qemu_mutex_lock(&s->lock);
    for (int i = 0; i < s->nouts; i++) {
        g_clear_pointer(&s->outs[i].frame, g_bytes_unref);
    }
    qemu_mutex_unlock(&s->lock);
    g_free(s->spec);
    s->spec = g_strdup(value);
    s->kind = kind;
    set_error(s, "");
    if (s->nouts) {
        start(s);
    }
}

static char *get_source(Object *obj, Error **errp)
{
    return g_strdup(KP_FRAMESRC(obj)->spec);
}

static char *get_error(Object *obj, Error **errp)
{
    KpFrameSrc *s = KP_FRAMESRC(obj);
    char *e;

    qemu_mutex_lock(&s->lock);
    e = g_strdup(s->error);
    qemu_mutex_unlock(&s->lock);
    return e;
}

static void add_source(QList *list, const char *spec, const char *label, Kind kind)
{
    QDict *d = qdict_new();

    qdict_put_str(d, "spec", spec);
    qdict_put_str(d, "label", label);
    qdict_put_str(d, "kind", kind_name[kind]);
    qlist_append(list, d);
}

static int by_name(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool is_capture(const char *dev)
{
#ifdef VIDIOC_QUERYCAP
    struct v4l2_capability cap;
    int fd = open(dev, O_RDONLY | O_NONBLOCK);
    bool ok = false;

    if (fd >= 0) {
        ok = ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 &&
            ((cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities) & V4L2_CAP_VIDEO_CAPTURE);
        close(fd);
    }
    return ok;
#else
    return false;
#endif
}

static int video_index(const char *name)
{
    return atoi(name + 5);
}

static int by_video_index(gconstpointer a, gconstpointer b)
{
    return video_index(*(char *const *)a) - video_index(*(char *const *)b);
}

static char *get_sources(Object *obj, Error **errp)
{
    KpFrameSrc *s = KP_FRAMESRC(obj);
    QList *list = qlist_new();
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    GDir *dir;
    const char *n;
    g_autoptr(GString) json = NULL;

    add_source(list, TEST_SPEC, "Test picture", K_TEST);
    if ((dir = g_dir_open("/sys/class/video4linux", 0, NULL))) {
        while ((n = g_dir_read_name(dir))) {
            if (g_str_has_prefix(n, "video")) {
                g_ptr_array_add(names, g_strdup(n));
            }
        }
        g_dir_close(dir);
        g_ptr_array_sort(names, by_video_index);
        for (guint i = 0; i < names->len; i++) {
            const char *node = g_ptr_array_index(names, i);
            g_autofree char *dev = g_strdup_printf("/dev/%s", node);
            g_autofree char *file = g_strdup_printf("/sys/class/video4linux/%s/name", node);
            g_autofree char *name = NULL;

            if (is_capture(dev) && g_file_get_contents(file, &name, NULL, NULL)) {
                g_autofree char *label = g_strdup_printf("%s (%s)", g_strstrip(name), dev);

                add_source(list, dev, label, K_CAMERA);
            }
        }
    }
    g_ptr_array_set_size(names, 0);
    if (s->media_dir && (dir = g_dir_open(s->media_dir, 0, NULL))) {
        while ((n = g_dir_read_name(dir))) {
            g_ptr_array_add(names, g_strdup(n));
        }
        g_dir_close(dir);
        g_ptr_array_sort(names, by_name);
        for (guint i = 0; i < names->len; i++) {
            const char *f = g_ptr_array_index(names, i);
            g_autofree char *path = g_build_filename(s->media_dir, f, NULL);
            bool video = HAS_EXT(f, video_ext);

            if ((video || HAS_EXT(f, image_ext)) && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
                add_source(list, path, f, video ? K_VIDEO : K_IMAGE);
            }
        }
    }
    json = qobject_to_json(QOBJECT(list));
    qobject_unref(list);
    return g_strdup(json->str);
}

GBytes *kp_framesrc_frame(DeviceState *dev, int w, int h, KpYuv fmt)
{
    KpFrameSrc *s = KP_FRAMESRC(dev);
    GBytes *f = NULL;
    int i;

    for (i = 0; i < s->nouts; i++) {
        if (s->outs[i].w == w && s->outs[i].h == h && s->outs[i].fmt == fmt) {
            break;
        }
    }
    if (i == s->nouts) {
        if (w < 2 || h < 2) {
            set_error(s, "bad frame size");
            return NULL;
        }
        if (i == MAX_SIZES) {   /* full: drop the size asked for least recently (an ended LV mode's) */
            i = 0;
            for (int k = 1; k < MAX_SIZES; k++) {
                if (s->outs[k].used < s->outs[i].used) {
                    i = k;
                }
            }
            if (qemu_clock_get_ms(QEMU_CLOCK_REALTIME) - s->outs[i].used < 1000) {
                set_error(s, "too many different frame sizes at once");   /* all in use: replacing would thrash */
                return NULL;
            }
            stop(s);
            qemu_mutex_lock(&s->lock);
            g_clear_pointer(&s->outs[i].frame, g_bytes_unref);
            qemu_mutex_unlock(&s->lock);
        } else {
            s->nouts++;
        }
        s->outs[i] = (Out){ .src = s, .w = w, .h = h, .fmt = fmt, .fd = -1 };
        start(s);   /* a camera can be opened only once: one ffmpeg writes every size */
    }
    s->outs[i].used = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
    qemu_mutex_lock(&s->lock);
    if (s->outs[i].frame) {
        f = g_bytes_ref(s->outs[i].frame);
    }
    qemu_mutex_unlock(&s->lock);
    return f;
}

GBytes *kp_framesrc_grab(DeviceState *dev, int w, int h, KpYuv fmt, int timeout_ms)
{
    KpFrameSrc *s = KP_FRAMESRC(dev);
    int64_t end = g_get_monotonic_time() + timeout_ms * 1000LL;
    GBytes *f;

    if (s->kind == K_TEST) {
        return NULL;
    }
    while (!(f = kp_framesrc_frame(dev, w, h, fmt)) && !*s->error && g_get_monotonic_time() < end) {
        g_usleep(10000);
    }
    return f;
}

GBytes *kp_framesrc_latest(DeviceState *dev, int *w, int *h, KpYuv *fmt)
{
    KpFrameSrc *s = KP_FRAMESRC(dev);
    Out *best = NULL;
    GBytes *f = NULL;

    qemu_mutex_lock(&s->lock);
    for (int i = 0; i < s->nouts; i++) {
        Out *o = &s->outs[i];

        if (o->frame && (!best || o->w * o->h > best->w * best->h)) {
            best = o;
        }
    }
    if (best) {
        f = g_bytes_ref(best->frame);
        *w = best->w;
        *h = best->h;
        *fmt = best->fmt;
    }
    qemu_mutex_unlock(&s->lock);
    return f;
}

bool kp_framesrc_live(DeviceState *dev)
{
    KpFrameSrc *s = KP_FRAMESRC(dev);

    return s->kind == K_CAMERA || s->kind == K_VIDEO;
}

const char *kp_framesrc_spec(DeviceState *dev)
{
    return KP_FRAMESRC(dev)->spec;
}

const char *kp_framesrc_error(DeviceState *dev)
{
    return KP_FRAMESRC(dev)->error;
}

DeviceState *kp_framesrc_get(void)
{
    return (DeviceState *)object_resolve_path_component(qdev_get_machine(), "kp-framesrc");
}

DeviceState *kp_framesrc_create(void)
{
    DeviceState *dev = qdev_new(TYPE_KP_FRAMESRC);

    object_property_add_child(qdev_get_machine(), "kp-framesrc", OBJECT(dev));
    qdev_realize_and_unref(dev, NULL, &error_fatal);
    return dev;
}

static void kp_framesrc_init(Object *obj)
{
    KpFrameSrc *s = KP_FRAMESRC(obj);

    qemu_mutex_init(&s->lock);
    s->spec = g_strdup(TEST_SPEC);
    s->kind = K_TEST;
    s->error = g_strdup("");
    s->err_fd = -1;
    object_property_add_str(obj, "source", get_source, set_source);
    object_property_add_str(obj, "error", get_error, NULL);
    object_property_add_str(obj, "sources", get_sources, NULL);
}

static void kp_framesrc_finalize(Object *obj)
{
    KpFrameSrc *s = KP_FRAMESRC(obj);

    stop(s);
    for (int i = 0; i < s->nouts; i++) {
        g_clear_pointer(&s->outs[i].frame, g_bytes_unref);
    }
    g_free(s->spec);
    g_free(s->error);
    qemu_mutex_destroy(&s->lock);
}

static const Property kp_framesrc_props[] = {
    DEFINE_PROP_STRING("media-dir", KpFrameSrc, media_dir),
};

static void kp_framesrc_class_init(ObjectClass *oc, const void *data)
{
    device_class_set_props(DEVICE_CLASS(oc), kp_framesrc_props);
}

static const TypeInfo kp_framesrc_info = {
    .name = TYPE_KP_FRAMESRC,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(KpFrameSrc),
    .instance_init = kp_framesrc_init,
    .instance_finalize = kp_framesrc_finalize,
    .class_init = kp_framesrc_class_init,
};

static void kp_framesrc_register_types(void)
{
    type_register_static(&kp_framesrc_info);
}

type_init(kp_framesrc_register_types)
