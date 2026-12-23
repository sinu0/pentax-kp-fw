#ifndef KPHB_SETTING_H
#define KPHB_SETTING_H
/*
 * Camera settings (0x2F8 one-byte values: ids 0..0x1AD per user mode, 0x1AE..0x2F7 common; docs/sysparam.md).
 * The firmware has 6 UserDataService instances; each keeps its own copy at svc + 0x18 and all share one store
 * (*(svc + 0x10)). FW_SETTING_SET writes the store and the copy of the instance it is called on, FW_SETTING_GET reads
 * the copy: another instance's change (the GUI's is factory + 8) is missing there until the next sync.
 */
#include <stdint.h>

#define FW_SETTING_FACTORY 0x4105C808u  /* *(+4) = UserDataService* of the scheduler, 0 before it is built */
#define FW_SETTING_SYNC    0x4072FE70u  /* (svc): memcpy of the 22.7 KB store into the copy, unlocked: not from a background task */
#define FW_SETTING_GET     0x40731F34u  /* (svc, id, user mode) -> val */
#define FW_SETTING_SET     0x407305ECu  /* (svc, id, val, user mode; 0xff = the instance's own) */
#define FW_SETTING_STORE   0x410844ACu  /* the shared store, *(svc + 0x10) */
#define FW_USER_MODE       0x4100FE9Cu  /* UserModeInformation, *(svc + 0x58e4): the user mode in use, 0..6 */

/* The current value of setting `id` (< 0x2F8), from the shared store. One byte, so there is nothing to lock (the firmware
 * has no lock here either). The getter only adds 0x18 to its svc once the user mode is given. */
static inline uint32_t setting_read(uint32_t id) {
    return ((uint32_t (*)(uint32_t, uint32_t, uint32_t))FW_SETTING_GET)(
        FW_SETTING_STORE - 0x18u, id, *(const volatile uint32_t *)FW_USER_MODE) & 0xFFu;
}

#endif
