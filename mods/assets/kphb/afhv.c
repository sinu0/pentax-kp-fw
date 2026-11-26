/*
 * AF Point Memory for Horizontal / Vertical Composition (backported from Pentax K-3 Mark III).
 *
 * Background KPHB daemon (bg=1), started/stopped from the Launcher Apps tab.
 * Polls KP's AutoHorizontalInformationService (SRIC accelerometer orientation) every 100 ms
 * across 3 independent orientation banks:
 *   0 = Landscape (normal / 180 deg)
 *   1 = Portrait CW  (raw orient == 3)
 *   2 = Portrait CCW (raw orient == 4)
 *
 * On a debounced (200 ms) orientation change, saves the active OVF Phase AF Point (SettingData
 * ID 0xA4) and Phase AF Area Mode (ID 0xA1) for the previous orientation, restores the saved
 * values for the new orientation, and persists the 3 banks to C:\KPHB\AFHV.BIN.
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_SETTING_FACTORY 0x4105C808u
#define FW_SETTING_SYNC    0x4072FE70u
#define FW_SETTING_GET     0x40731F34u
#define FW_SETTING_SET     0x407305ECu

#define FW_CAMINFO_FACTORY 0x4073C05Cu  /* CameraInformationServiceFactory::Instance() -> *(+0x20)=AutoHorizSvc */

#define SET_PHASE_AF_AREA  0xA1u
#define SET_PHASE_AF_POINT 0xA4u
#define USER_SET_MAX       0x1AEu

#define AFHV_PATH          "C:\\KPHB\\AFHV.BIN"
#define AFHV_MAGIC         0x56484641u  /* "AFHV" */

typedef struct {
    uint32_t magic;
    uint8_t  pt[3];
    uint8_t  area[3];
    uint8_t  valid[3];
    uint8_t  pad[3];
} afhv_store_t;

static const kphb_api_t *api;

static int get_setting(uint32_t id, uint8_t *out) {
    if (id >= USER_SET_MAX) return 0;
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0;
    /* Do NOT call FW_SETTING_SYNC (0x4072FE70) from a background task: it does an unlocked
     * 22.7 KB memcpy into svc+0x18 while GUI/AF tasks run. FW_SETTING_GET reads svc+0x18 safely. */
    *out = (uint8_t)(((uint32_t (*)(uint32_t, uint32_t, uint32_t))FW_SETTING_GET)(svc, id, 0xFFu) & 0xFFu);
    return 1;
}

static int set_setting(uint32_t id, uint8_t val) {
    if (id >= USER_SET_MAX) return 0;
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0;
    /* FW_SETTING_SET updates both svc+0x18 and *(svc+0x10) atomically for this single ID. */
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(svc, id, val, 0xFFu);
    return 1;
}

static uint32_t get_autohoriz_svc(void) {
    uint32_t fac = ((uint32_t (*)(void))FW_CAMINFO_FACTORY)();
    if (!fac) return 0u;
    return *(const volatile uint32_t *)(fac + 0x20u);
}

static uint32_t read_orient_bucket(uint32_t svc) {
    if (!svc) return 0u;
    uint32_t idx = *(const volatile uint32_t *)(svc + 0x10u);
    if (idx & 0x8000u) idx = (~idx) & 1u;
    else idx &= 1u;
    uint32_t slot = *(const volatile uint32_t *)(svc + idx * 4u + 8u);
    if (slot < 0x40000000u) return 0u;
    uint32_t raw = *(const volatile uint8_t *)(slot + 4u) & 7u;
    if (raw == 3u) return 1u;  /* Portrait CW */
    if (raw == 4u) return 2u;  /* Portrait CCW */
    return 0u;                 /* Landscape */
}

static void load_store(afhv_store_t *st, uint8_t cur_pt, uint8_t cur_area) {
    st->magic = AFHV_MAGIC;
    for (int i = 0; i < 3; i++) {
        st->pt[i] = cur_pt;
        st->area[i] = cur_area;
        st->valid[i] = 0u;
        st->pad[i] = 0u;
    }
    uint32_t h = 0, sz = 0;
    if (!api->file_open(AFHV_PATH, KPHB_O_RDONLY, &h)) return;
    afhv_store_t tmp;
    int ok = api->file_size(h, &sz) && sz == sizeof(tmp) && api->file_read(h, &tmp, sizeof(tmp));
    api->file_close(h);
    if (ok && tmp.magic == AFHV_MAGIC) *st = tmp;
}

static void save_store(const afhv_store_t *st) {
    uint32_t h = 0;
    if (!api->file_open(AFHV_PATH, KPHB_O_CREATE, &h)) return;
    api->file_write(h, st, sizeof(*st));
    api->file_close(h);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;

    uint32_t svc = get_autohoriz_svc();
    uint32_t s0 = svc ? *(const volatile uint32_t *)(svc + 8u) : 0u;
    uint32_t s1 = svc ? *(const volatile uint32_t *)(svc + 12u) : 0u;
    uint32_t cur_o = read_orient_bucket(svc);
    uint8_t cur_pt = 0u, cur_area = 0u;
    get_setting(SET_PHASE_AF_POINT, &cur_pt);
    get_setting(SET_PHASE_AF_AREA, &cur_area);

    afhv_store_t st;
    load_store(&st, cur_pt, cur_area);
    st.pt[cur_o] = cur_pt;
    st.area[cur_o] = cur_area;
    st.valid[cur_o] = 1u;

    api->printf("[AFHV] running svc=0x%08x s0=0x%08x s1=0x%08x orient=%u pt=%u area=%u\n",
                svc, s0, s1, cur_o, cur_pt, cur_area);

    uint32_t cand_o = cur_o;
    uint32_t cand_cnt = 0u;
    while (!api->stop_requested()) {
        api->sleep_ms(100);
        uint32_t o = read_orient_bucket(svc);
        if (o != cur_o) {
            if (o == cand_o) {
                cand_cnt++;
            } else {
                cand_o = o;
                cand_cnt = 1u;
            }
            if (cand_cnt >= 2u) {
                uint8_t now_pt = cur_pt, now_area = cur_area;
                get_setting(SET_PHASE_AF_POINT, &now_pt);
                get_setting(SET_PHASE_AF_AREA, &now_area);
                st.pt[cur_o] = now_pt;
                st.area[cur_o] = now_area;
                st.valid[cur_o] = 1u;

                uint32_t old_o = cur_o;
                cur_o = o;
                cand_cnt = 0u;

                if (!st.valid[cur_o]) {
                    st.pt[cur_o] = now_pt;
                    st.area[cur_o] = now_area;
                    st.valid[cur_o] = 1u;
                }
                set_setting(SET_PHASE_AF_POINT, st.pt[cur_o]);
                set_setting(SET_PHASE_AF_AREA, st.area[cur_o]);
                save_store(&st);
                api->printf("[AFHV] orient %u->%u saved(pt=%u,area=%u) loaded(pt=%u,area=%u)\n",
                            old_o, cur_o, now_pt, now_area, st.pt[cur_o], st.area[cur_o]);
            }
        } else {
            cand_o = cur_o;
            cand_cnt = 0u;
        }
    }

    uint8_t fin_pt = 0u, fin_area = 0u;
    if (get_setting(SET_PHASE_AF_POINT, &fin_pt) && get_setting(SET_PHASE_AF_AREA, &fin_area)) {
        st.pt[cur_o] = fin_pt;
        st.area[cur_o] = fin_area;
        st.valid[cur_o] = 1u;
        save_store(&st);
    }
    api->printf("[AFHV] stopped\n");
}
