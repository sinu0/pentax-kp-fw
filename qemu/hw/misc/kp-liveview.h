/* Live view (kp-stub-liveview.c): sensor VSYNC and ColorProcess frame-done registers, interrupts and ring buffers. */
#ifndef HW_MISC_KP_LIVEVIEW_H
#define HW_MISC_KP_LIVEVIEW_H

#include "kp-framesrc.h"

/*
 * Create the frame source (/machine/kp-framesrc) and the live-view registers (0x2004002C, 0x20061080; GIC 65 and 81),
 * and add the firmware hooks. Call after kp_hooks_init().
 */
void kp_stub_liveview_init(void);

/* For the capture port: the newest full-size live frame (kp_framesrc_latest), or NULL when live view never ran. */
GBytes *kp_liveview_latest(int *w, int *h, KpYuv *fmt);

#endif
