/*
 * Faces for the live-view face detection. The engine (AHIP, kp-stub-ahip.c) only scales the picture and proposes windows;
 * which of them are faces is decided on the ARM side, by the DigitalOptics library's pixel classifiers over the engine's
 * picture planes. Neither the engine's cascade nor its plane formats are known, so this stub answers for the library's
 * detector instead: method +4 (DETECT), once per engine result. It fills the detector's own face list; the firmware's
 * EnumerateDetectedFaces, FaceDetectionService, contrast AF and GUI do the rest.
 * Detector: +4 count, +8 list of record pointers, +0xc configuration (+8 width, +0xc height), +0x18 library (+0x58 the
 * 64-entry list, +0x1c0 -> +0xec the engine's result, +0x30 its 8 KB window buffer: the records go there, nothing else
 * reads it), +0x34 id of the main face. Record, 0x64 bytes, 24.8 detector pixels: +4 face, +0x24 and +0x34 eyes
 * (the firmware's eye 2 and eye 1), +0x44 mouth (each x, y, w, h), +0x1c score 100..1000, +0x20 id.
 * Knob: QOM /machine/kp-framesrc faces, "x,y,w,h[,eye 1 x,y,w,h,eye 2 x,y,w,h];...", fractions of the source picture. It
 * belongs to the picture shown when it is set: another source has no faces. Empty: the library's own code runs.
 * The detector sees only the middle of the live-view frame, FaceDetectionService +0x86 x +0x88 per mille of it (from
 * FUN_4069998c: 778 x 750 in still live view); a face not wholly inside is not found.
 * shortcut: the faces are given, not found in the pixels; upright only (angles, smile and blink scores 0).
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qapi/error.h"
#include "kp-hook.h"
#include "kp-framesrc.h"

#define DETECT 0x40690E08      /* (detector) -> 0 faces found, 100 none, 0x65 nothing new */
#define SETUP 0x4098C520       /* FaceDetectionService::SetupFaceDetection(service, config) */
#define MAX_FACES 16
#define RECORD 0x64

static double faces[MAX_FACES][12];
static int nfaces;
static uint32_t service;
static char *text, *picture;   /* the property's text; the source it was set for */

static char *faces_get(Object *obj, Error **errp)
{
    return g_strdup(text ?: "");
}

static void faces_set(Object *obj, const char *value, Error **errp)
{
    g_auto(GStrv) list = g_strsplit(value, ";", -1);
    double f[MAX_FACES][12] = { 0 };
    int n = *value ? g_strv_length(list) : 0;

    if (n > MAX_FACES) {
        error_setg(errp, "faces: at most %d", MAX_FACES);
        return;
    }
    for (int i = 0; i < n; i++) {
        g_auto(GStrv) v = g_strsplit(list[i], ",", -1);
        int k = g_strv_length(v);
        bool ok = k == 4 || k == 12;

        for (int j = 0; ok && j < k; j++) {
            char *end;

            f[i][j] = g_ascii_strtod(v[j], &end);
            ok = end != v[j] && !*end && f[i][j] >= 0 && f[i][j] <= 1;
        }
        for (int j = 0; ok && j < k; j += 4) {
            ok = f[i][j + 2] > 0 && f[i][j + 3] > 0 && f[i][j] + f[i][j + 2] <= 1 && f[i][j + 1] + f[i][j + 3] <= 1;
        }
        if (!ok) {
            error_setg(errp, "faces: want x,y,w,h or x,y,w,h and two eyes, fractions inside the picture, got '%s'", list[i]);
            return;
        }
    }
    memcpy(faces, f, sizeof(faces));
    nfaces = n;
    g_free(text);
    text = g_strdup(value);
    g_free(picture);
    picture = g_strdup(kp_framesrc_spec(DEVICE(obj)));
}

static bool setup(ARMCPU *cpu, void *opaque)
{
    service = kp_arg(cpu, 0);
    return false;
}

static bool detect(ARMCPU *cpu, void *opaque)
{
    static const int at[3] = { 0x4 / 4, 0x34 / 4, 0x24 / 4 };   /* face, eye 1, eye 2 */
    static bool ours;   /* the detector holds our faces */
    uint32_t det = kp_arg(cpu, 0), conf, lib, list, buf, view, main_id = 0;
    double w, h, vw, vh, best = -INFINITY;
    int n = 0;

    if (!nfaces || g_strcmp0(picture, kp_framesrc_spec(kp_framesrc_get()))) {
        if (ours) {
            kp_w32(cpu, det + 4, 0);
            ours = false;
        }
        return false;
    }
    conf = kp_r32(cpu, det + 0xC);
    lib = kp_r32(cpu, det + 0x18);
    list = kp_r32(cpu, lib + 0x58);
    buf = kp_r32(cpu, kp_r32(cpu, kp_r32(cpu, lib + 0x1C0) + 0xEC) + 0x30);
    w = kp_r32(cpu, conf + 8), h = kp_r32(cpu, conf + 0xC);
    view = kp_r32(cpu, service + 0x86);
    vw = (view & 0xFFFF) / 1000.0, vh = (view >> 16) / 1000.0;   /* the part of the frame it sees */
    if (!kp_ram(list) || !kp_ram(buf) || !kp_ram(service) || !vw || !vh) {
        return false;
    }
    for (int i = 0; i < nfaces; i++) {
        double t[12], dx, dy, score;   /* the face and eyes in detector pixels */
        uint32_t r[RECORD / 4] = { 0 };

        for (int j = 0; j < 12; j++) {
            double part = j & 1 ? vh : vw;

            t[j] = (j & 2 ? faces[i][j] / part : (faces[i][j] - 0.5) / part + 0.5) * (j & 1 ? h : w);
        }
        if (t[0] < 0 || t[1] < 0 || t[0] + t[2] > w || t[1] + t[3] > h) {
            continue;
        }
        for (int j = 0; j < 12; j++) {   /* no eyes: 0 */
            r[at[j / 4] + j % 4] = cpu_to_le32(t[j | 2] ? lround(t[j] * 256) : 0);
        }
        dx = t[0] + (t[2] - w) / 2, dy = t[1] + (t[3] - h) / 2;
        score = 2 * t[2] * t[2] - dx * dx - dy * dy;   /* the library's rule: big and central */
        r[0x1C / 4] = cpu_to_le32(1000);
        r[0x20 / 4] = cpu_to_le32(i + 1);
        kp_write(cpu, buf + n * RECORD, r, RECORD);
        kp_w32(cpu, list + 4 * n, buf + n * RECORD);
        n++;
        if (score > best) {
            best = score, main_id = i + 1;
        }
    }
    ours = true;
    kp_w32(cpu, det + 4, n);
    kp_w32(cpu, det + 8, list);
    kp_w32(cpu, det + 0x34, main_id);
    return kp_return(cpu, n ? 0 : 100);
}

void kp_stub_face_init(void)
{
    object_property_add_str(OBJECT(kp_framesrc_get()), "faces", faces_get, faces_set);
    kp_hook(SETUP, KP_DC, setup, NULL);
    kp_hook(DETECT, KP_DC, detect, NULL);
}
