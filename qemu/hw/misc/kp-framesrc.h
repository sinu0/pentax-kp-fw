/*
 * Live-view picture source (the C twin of emu/soc/framesource.py): one ffmpeg child reads a camera, a video
 * file (looped) or a picture and scales it to every size asked for (YUV planar); a reader thread per size keeps
 * the newest frame, so kp_framesrc_frame() never blocks. QOM path /machine/kp-framesrc, properties:
 *   source     string  /dev/videoN, a video or picture file, or "test:" (test pattern); settable at run time
 *   error      string  last problem ("" = none): missing file, busy camera, ffmpeg gone; read-only
 *   sources    string  JSON [{"spec", "label", "kind"}], kind camera|video|image|test: capture devices of
 *                      /sys/class/video4linux, then the media files of `media-dir`; read-only
 *   media-dir  string  folder of video and picture files, for `sources` and the viewer's upload
 * All functions run with the BQL held (hooks, timers, QMP).
 */
#ifndef HW_MISC_KP_FRAMESRC_H
#define HW_MISC_KP_FRAMESRC_H

#include "hw/core/qdev.h"

#define TYPE_KP_FRAMESRC "kp-framesrc"

typedef enum { KP_YUV420, KP_YUV422 } KpYuv;

/* Create the device and attach it to the machine as "kp-framesrc". */
DeviceState *kp_framesrc_create(void);
/* The machine's device, or NULL if the board has none. */
DeviceState *kp_framesrc_get(void);
/* Latest w x h frame, planar Y, Cb, Cr (w*h + 2 * (w/2) * (h/rows) bytes), as a new GBytes reference; NULL until the
 * first frame arrives. The same GBytes comes back until a newer frame arrives, so callers compare pointers.
 * The first call for a size (re)starts ffmpeg with that output added. */
GBytes *kp_framesrc_frame(DeviceState *dev, int w, int h, KpYuv fmt);
/* The biggest frame so far, for a one-off full-size grab (capture); NULL if none. */
GBytes *kp_framesrc_latest(DeviceState *dev, int *w, int *h, KpYuv *fmt);
/* A fresh w x h frame of a camera, video or picture for a photo: opens the source on demand and waits up to timeout_ms
 * (real time) for the first frame. NULL for the test pattern, on timeout or on error (see kp_framesrc_error). */
GBytes *kp_framesrc_grab(DeviceState *dev, int w, int h, KpYuv fmt, int timeout_ms);
/* True while the source is a camera or a video (frames keep coming), false for a picture or the test pattern. */
bool kp_framesrc_live(DeviceState *dev);
/* Source spec and last error ("" for none); owned by the device, valid until the next change. */
const char *kp_framesrc_spec(DeviceState *dev);
const char *kp_framesrc_error(DeviceState *dev);

#endif
