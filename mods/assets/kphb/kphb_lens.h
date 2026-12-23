#ifndef KPHB_LENS_H
#define KPHB_LENS_H
/*
 * Lens drive for KPHB apps (focstack, staraf): the checks and the lock of the firmware's own path,
 * GuiApp event 0x4000000 -> FUN_4052c4b0 -> LiveViewUiState::ExecuteMicromotionFocus (0x406cd990), then the same
 * ContrastAfService call. Live view only: from the viewfinder the DC does not own the AF motor's timer and pulse
 * interrupts, so the drive has no speed loop and no stop at the target (docs/af-loop-model.md 4.5).
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_GUI_APP          0x4101FDE4u  /* GuiApp *: +0xa0 CaptureAssociatedDataHelper *, +0xac GuiModeManager *, +0x17c LiveViewUiState * */
#define FW_GUI_ACTIVE_MODE  0x406ED14Cu  /* uint32_t GuiModeManager::GetActiveModeId(mgr) */
#define FW_AF_MODE          0x4070E4A4u  /* (helper): 0 MF, 1 AF.S, 2 AF.C, 3 AF.A */
#define FW_LV_DSP_BUSY      0x4070F9C0u  /* (helper): DspStateInformation 0x1e */
#define FW_LV_SWITCH_BUSY   0x4071B7F8u  /* (*(ui + 0x8cd4)): switch 0x11, as ExecuteMicromotionFocus asks */
#define FW_LV_IS_MOVIE      0x406CE580u  /* LiveViewUiState::IsMovieMode(ui) */
#define FW_TLOC_MTX         0x40326B08u  /* (id, ms) -> 0 ok */
#define FW_MUTEX_UNLOCK     0x407346C0u  /* Mutex::Unlock(mutex) */
#define FW_CAF_FACTORY      0x405728ACu  /* ContrastAfServiceFactory::Instance() -> *(+4) = caf */
#define FW_CAF_MICROMOTION  0x405CF6F0u  /* (caf, step): 0 driven, 1 under 6 lens pulses */

/* step unit of the drive: 1/1000 of the lens's K value (pulses per mm of defocus), so about 1 um at the sensor */
#define LENS_OK      0
#define LENS_SMALL   1   /* the firmware refused it: fewer than 6 pulses for this lens */
#define LENS_NO_LV   (-1)
#define LENS_MF      (-2)   /* AF/MF lever on MF, or no AF lens: the motor is not coupled */
#define LENS_BUSY    (-3)
#define LENS_CHUNK   1000   /* one firmware drive gives up after 1.5 s: longer ways go in parts */

#define LENS_U8(a)   (*(volatile uint8_t *)(a))
#define LENS_U32(a)  (*(volatile uint32_t *)(a))

static inline uint32_t gui_mode_id(void) {
    uint32_t app = LENS_U32(FW_GUI_APP), mgr = app ? LENS_U32(app + 0xACu) : 0u;
    return mgr ? ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr) : 0u;
}

/* The launcher (or an app it runs) has the camera paused, or the owner's finger is on the shutter: a background app must
 * leave keys and shutter alone. An older loader can only be asked by pausing the shutter's tasks for a moment, and that waits
 * for the key to come up: with the key down it would swallow the owner's picture. */
static inline int gui_paused(const kphb_api_t *api) {
    if (api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR)) return 1;
    if (KPHB_HAS(api, camera_paused)) return api->camera_paused();
    int depth = api->camera_pause(1);
    api->camera_pause(0);
    return depth > 1;
}

static inline int lens_ready(void) {
    uint32_t app = LENS_U32(FW_GUI_APP), ui = app ? LENS_U32(app + 0x17Cu) : 0u, helper = app ? LENS_U32(app + 0xA0u) : 0u;
    if (!ui || !helper || LENS_U8(ui + 0xCu) != 2u || ((int (*)(uint32_t))FW_LV_IS_MOVIE)(ui)) return LENS_NO_LV;
    if (!((int (*)(uint32_t))FW_AF_MODE)(helper)) return LENS_MF;
    uint32_t caf_state = LENS_U8(ui + 0x17u);   /* 1..4: a contrast AF search runs */
    if ((caf_state >= 1u && caf_state <= 4u) || LENS_U8(ui + 0x14u) || LENS_U32(ui + 0x1Cu) ||
        ((int (*)(uint32_t))FW_LV_DSP_BUSY)(helper) || ((int (*)(uint32_t))FW_LV_SWITCH_BUSY)(LENS_U32(ui + 0x8CD4u)))
        return LENS_BUSY;
    return LENS_OK;
}

static inline int lens_drive(int32_t step) {
    int rc = lens_ready();
    if (rc != LENS_OK) return rc;
    uint32_t ui = LENS_U32(LENS_U32(FW_GUI_APP) + 0x17Cu), mtx = ui + 0x8CD8u;
    uint32_t caf = LENS_U32(((uint32_t (*)(void))FW_CAF_FACTORY)() + 4u);
    if (!caf || !LENS_U32(caf + 0x68u)) return LENS_MF;
    /* a timeout, not the firmware's endless lock: the launcher may have suspended the GUI task while it held it */
    if (((int (*)(int, int))FW_TLOC_MTX)(*(volatile int16_t *)(mtx + 4u), 500) != 0) return LENS_BUSY;
    if (LENS_U32(ui + 0x1Cu) || LENS_U8(ui + 0xCu) != 2u) {
        rc = LENS_BUSY;
    } else {
        LENS_U32(ui + 0x1Cu) = 0x17u;   /* the request id ExecuteMicromotionFocus marks */
        rc = ((int (*)(uint32_t, int32_t))FW_CAF_MICROMOTION)(caf, step) ? LENS_SMALL : LENS_OK;
        LENS_U32(ui + 0x1Cu) = 0u;
    }
    ((int (*)(uint32_t))FW_MUTEX_UNLOCK)(mtx);
    return rc;
}

/* A way of any length; *pos follows what was driven. */
static inline int lens_move(int32_t way, int32_t *pos) {
    while (way) {
        int32_t part = way >= 2 * LENS_CHUNK ? LENS_CHUNK : way <= -2 * LENS_CHUNK ? -LENS_CHUNK :
                       way > LENS_CHUNK || way < -LENS_CHUNK ? way / 2 : way;   /* no rest too small to drive */
        int rc = lens_drive(part);
        if (rc != LENS_OK) return rc;
        *pos += part;
        way -= part;
    }
    return LENS_OK;
}

static inline const char *lens_text(int rc) {
    return rc == LENS_OK ? "ready" : rc == LENS_SMALL ? "step too small for this lens" :
           rc == LENS_NO_LV ? "needs still live view" : rc == LENS_MF ? "needs an AF lens and AF, not MF" : "camera busy";
}

#endif
