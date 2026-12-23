#ifndef KPHB_INFO_H
#define KPHB_INFO_H
/* The camera's information services (exposure, mode, state, battery...): read-only, straight from RAM. */
#include <stdint.h>

#define FW_CAM_INFO_REG     0x41049D84u  /* CameraInformationServiceFactory: +8 state, +0x10 mode, +0x14 AE, ... */
#define FW_CAM_INFO_VT      0x40E2AF58u
#define FW_VT_STATE         0x40E200FCu
#define FW_VT_MODE          0x40E1CBD0u
#define FW_VT_AE            0x40E167B4u
#define FW_VT_BATT          0x40E2A464u
#define FW_VT_HORIZ         0x40E2BA0Cu
#define FW_VT_SR            0x40E2C224u

static inline int ram_ptr_ok(uint32_t a) {
    return a >= 0x40000000u && a < 0x80000000u && !(a & 3u);
}

static const uint8_t *info_svc_buf(uint32_t reg, uint32_t slot, uint32_t vt, uint32_t bufs_off) {
    uint32_t svc = *(const volatile uint32_t *)(reg + slot);
    if (!ram_ptr_ok(svc)) return 0;
    if (*(const volatile uint32_t *)svc != vt) return 0;
    uint32_t idx = *(const volatile uint32_t *)(svc + bufs_off + 8u);
    uint32_t sel = (idx & 0x8000u) ? (~idx & 1u) : (idx & 1u);
    uint32_t buf = *(const volatile uint32_t *)(svc + bufs_off + (sel << 2));
    if (!ram_ptr_ok(buf)) return 0;
    return (const uint8_t *)(buf + 4u);
}

#endif
