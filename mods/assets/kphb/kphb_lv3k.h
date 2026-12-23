#ifndef KPHB_LV3K_H
#define KPHB_LV3K_H
/* Full-size frames of still live view for background apps: the 3000x2000 drive mode, where the frame lies, its timing, the
 * hardware JPEG codec, cache care and the memory pool. Used by mjpeg.c and livend.c; what it does on the camera and how it was
 * found: docs/mjpeg-video.md. RAM only. Include it after `static const kphb_api_t *api;` and the LCD register names; the app
 * has in_liveview(). */
#include <stdint.h>
#include "kphb_api.h"

#define FW_LV_FACTORY        0x4054C470u  /* LiveViewServiceFactory* (): +0x14 LVState*, +0x18 LVService* */
#define FW_GET_BACKEND_PIPE  0x403F1800u  /* GetBackendPipeline() -> *(+0x18) = JpegCodecPipeService* */
#define FW_JCS_ENCODE        0x40508AC4u  /* JpegCodecService::EncodeProcess(jcs, listener, cfg) */
#define FW_JCS_FINISH        0x405092D8u  /* JpegCodecService finish + mutex unlock */
#define FW_EFLG_SET          0x40741084u  /* bool EventFlag::Set(eflg, set_ptn) */
#define FW_EFLG_CLEAR        0x407410ECu  /* bool EventFlag::Clear(eflg, clr_ptn) */
#define FW_GET_MEMPOOL       0x4073D4E0u  /* MemoryPool *() (api->alloc's IMAGE pool is its index 0) */
#define FW_MEMPOOL_REF       0x4073D92Cu  /* bool (mgr, idx, *free_total, *largest_block): ref_mpl */
#define FW_GUI_FACTORY       0x4101FDE0u  /* *(+4) = GuiApp*, *(GuiApp+0xAC) = GuiModeManager* */
#define FW_GUI_ACTIVE_MODE   0x406ED14Cu  /* uint32_t GuiModeManager::GetActiveModeId(mgr) */
#define FW_PL310_BASE        0xF8102000u
#define FW_L2_CLEAN_INV_ALL  0x40982A88u  /* thread-safe per-way PL310 clean+inv all 8 ways (svc #7 + HW spinlock) */
#define FW_L2_INV_RANGE      0x40982AECu  /* thread-safe PL310 invalidate PA range (0x770) */
#define FW_L2_CLEAN_INV_RNG  0x40982BBCu  /* thread-safe PL310 clean+inv PA range (0x7F0) */
#define RAM_BASE             0x40000000u

#ifndef M_CSA0
#define M_CSA0 0x220u
#endif

/* HW JPEG encoder state */
static uint32_t g_eflg[4];
static int      g_eflg_ok = 0;
static volatile uint32_t g_jcs_done = 0u;
static volatile uint32_t g_jcs_len  = 0u;
static uint32_t g_jcs_cfg[11];
static uint32_t g_jpg_q = 900u;

static uint32_t jcs_on_done(void *self, uint32_t msg_id, uint32_t arg) {
    (void)self;
    g_jcs_len = (msg_id == 0x00E00001u) ? arg : 0u;
    g_jcs_done = 1u;
    if (g_eflg_ok) ((uint32_t (*)(void *, uint32_t))FW_EFLG_SET)(g_eflg, 1u);
    return 0u;
}

static const uint32_t g_jcs_listener_vt[4] = { 0u, 0u, (uint32_t)jcs_on_done, 0u };
static const uint32_t *g_jcs_listener = g_jcs_listener_vt;

static void mem_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0u;
}

static uint32_t udiv32(uint32_t n, uint32_t d) {
    if (!d) return 0u;
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

/* --- Cache maintenance & RW DRAM alias (matching agent.c / patcher.c / fw 0x40a284e0) ---
 * Cortex-A9 L1 DCache = 32 KB (1024 lines), PL310 L2 = 256 KB (8 ways).
 * Above 32 KB, way-based L2 (8 writes via fw thread-safe 0x40982A88) + set/way L1 (svc #10) is ~30x faster
 * than per-line MVA/PA loops (15,360 iterations for 480 KB JPEG took ~8-10 ms on KP!) and holds the HW spinlock. */
static void cache_sync_range(uint32_t addr, uint32_t len) {
    if (!len) return;
    if (len >= 32768u) {
        __asm__ volatile("svc #10" : : : "r0", "r1", "r2", "r3", "ip", "lr", "memory", "cc");
        if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) != 0u)
            ((void (*)(void))FW_L2_CLEAN_INV_ALL)();
        __asm__ volatile("dsb" : : : "memory");
        return;
    }
    register uint32_t r0 __asm__("r0") = addr & ~31u;
    register uint32_t r1 __asm__("r1") = len + (addr & 31u);
    __asm__ volatile("svc #13" : "+r"(r0), "+r"(r1) : : "r2", "r3", "ip", "lr", "memory", "cc");
    if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) != 0u)
        ((void (*)(uint32_t, uint32_t))FW_L2_CLEAN_INV_RNG)(addr, len);
    __asm__ volatile("dsb" : : : "memory");
}

/* DMA -> CPU invalidation (g_jpg_buf, y_unwritten): L2 FIRST, then L1 (matches fw 0x40a28624, prevents A9 speculative
 * prefetch from pulling stale L2 lines into L1). Never drops dirty data of other tasks: >= 32 KB uses L2 clean+inv
 * all ways + L1 clean+inv all; < 32 KB uses L2 inv range + L1 inv range (svc #11). */
static void cache_inv_dma(uint32_t addr, uint32_t len) {
    if (!len) return;
    if (len >= 32768u) {
        if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) != 0u)
            ((void (*)(void))FW_L2_CLEAN_INV_ALL)();
        __asm__ volatile("svc #10" : : : "r0", "r1", "r2", "r3", "ip", "lr", "memory", "cc");
        __asm__ volatile("dsb" : : : "memory");
        return;
    }
    if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) != 0u)
        ((void (*)(uint32_t, uint32_t))FW_L2_INV_RANGE)(addr, len);
    register uint32_t r0 __asm__("r0") = addr & ~31u;
    register uint32_t r1 __asm__("r1") = len + (addr & 31u);
    __asm__ volatile("svc #11" : "+r"(r0), "+r"(r1) : : "r2", "r3", "ip", "lr", "memory", "cc");
    __asm__ volatile("dsb" : : : "memory");
}

static int ram_ptr(uint32_t p) { return p >= RAM_BASE && p < 0x80000000u && !(p & 3u); }

static uint32_t lv_service(void) {
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)();
    return fac ? *(const volatile uint32_t *)(fac + 0x04u) : 0u;
}

/* LiveViewService+0xA38 FrontEndViewDriver, +0x10 FrontEndDriver, +0x14 SynchronousSignalDriver */
static uint32_t sync_driver(void) {
    uint32_t p = lv_service();
    if (!ram_ptr(p)) return 0u;
    p = *(const volatile uint32_t *)(p + 0xA38u);
    if (!ram_ptr(p)) return 0u;
    p = *(const volatile uint32_t *)(p + 0x10u);
    if (!ram_ptr(p)) return 0u;
    p = *(const volatile uint32_t *)(p + 0x14u);
    return ram_ptr(p) ? p : 0u;
}

/* sync entry = u16 {hd_clocks, 100, div, vd_lines, half, alt} (FUN_409f92c4) */
static int sync_entry_is(uint32_t e, uint32_t hd, uint32_t lines) {
    return ram_ptr(e) && *(const volatile uint16_t *)e == hd && *(const volatile uint16_t *)(e + 6u) == lines;
}

/* --- 3000x2000 --- */
/* Real 3K (mode 0x24 = eDebugLiveViewMode 6, RO=7, 3000x2000 2x2 binned full APS-C, sync entry 0x19):
 * Stock sync[0x19] is {hd=1516, 100, div=2, vd=3174, half=1586, alt=1032}: FUN_409f9b30 writes SG_HD = 1516/2-1 = 757
 * and FUN_409f9d28 writes SG_VD = 3174*2-1 = 6347 (already 14.99 Hz!), while FUN_409fa130 double-counts div=2 into
 * 133.45 ms (7.49 Hz) and FUN_409f9fc0 clamps SHR at 3174 (half the frame!). Normalizing sync[0x19] to div=1 fixes both
 * LV AE and SHR, and trimming the 1122 wasted V-blanking lines (active+OPB = 2052 lines = 4104 XHS ticks) yields:
 *   - 15p: hd=758, vd=6348 (100% stock SG timing, AE/SHR fixed) -> 14.99 fps
 *   - 22p: hd=758, vd=4240 (100% stock XHS=758, +68 lines blanking) -> 22.44 fps
 *   - 24p: hd=708, vd=4248 (-6.6% XHS, +72 lines blanking) -> 23.98 fps Cinema
 *   - 30p: hd=540, vd=4456 (stock HS XHS=540, +176 lines blanking, 2.82/3.76 px/clk) -> 29.97 fps
 * All pure RAM data writes (zero .text patch, zero I-cache risk). */
#define SSD_SYNC_3K    0x19u
typedef struct { uint16_t hd, pulse, div, vd, half, alt; } ssd_sync_entry_t;
static uint32_t g_ssd19_slot = 0u;   /* &ssd->sync[0x19] while redirected for 3K */
static uint32_t g_ssd19_orig = 0u;   /* its stock pointer */
static ssd_sync_entry_t g_sync19_custom;
static uint8_t  g_debug_lv_armed = 0u;      /* eDebugLV index + 1 while the app holds the flag */
static uint8_t  g_lvbm_restore_pending = 0u; /* FUN_4054d118 permanently raises lvbm dims under eDebugLV */
static uint32_t g_patched_3k_rot = 0u;      /* non-zero if 0x4067495C patched to 4-slot recipe type 2 */

/* Redirect ssd->sync[0x19] (mode 0x24 = 3000x2000) to g_sync19_custom (div=1, XHS=hd, VD=vd XHS ticks). */
static int redirect_3k_sync(uint32_t hd, uint32_t vd) {
    uint32_t ssd = sync_driver();
    if (!ssd) return 0;
    uint32_t slot = ssd + 0x14u + SSD_SYNC_3K * 4u;
    uint32_t orig = *(const volatile uint32_t *)slot;
    if (!sync_entry_is(orig, 0x5ECu, 0xC66u)) return 0;
    vd &= ~1u;
    g_sync19_custom.hd    = (uint16_t)hd;
    g_sync19_custom.pulse = 100u;
    g_sync19_custom.div   = 1u;
    g_sync19_custom.vd    = (uint16_t)vd;
    g_sync19_custom.half  = (uint16_t)((vd >> 1) & ~1u);
    /* alt = round(hd * 49090 / 72115), matches FUN_409fa06c (516 for 758, 368 for 540, 482 for 708) */
    g_sync19_custom.alt   = (uint16_t)udiv32(hd * 49090u + 36057u, 72115u);
    __asm__ volatile("dmb" : : : "memory");
    g_ssd19_slot = slot;
    g_ssd19_orig = orig;
    *(volatile uint32_t *)slot = (uint32_t)&g_sync19_custom;
    return 1;
}

/* FUN_4054d118 overwrites lvbm+0x118/11a/120/122 from 6080x1334 to 6096x4144 (202 MB YCC) whenever eDebugLiveViewMode
 * is on and never restores them. Reset to stock 6080x1334 once LV buffers are freed (lvbm+0x181 == 0). */
static void lvbm_restore_if_idle(void) {
    if (!g_lvbm_restore_pending || g_debug_lv_armed) return;
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)();
    uint32_t lvbm = fac ? *(const volatile uint32_t *)(fac + 0x1Cu) : 0u;
    if (!ram_ptr(lvbm) || *(const volatile uint8_t *)(lvbm + 0x181u)) return;
    if (*(const volatile uint16_t *)(lvbm + 0x118u) != 0x17D0u || *(const volatile uint16_t *)(lvbm + 0x11Au) != 0x1030u) {
        g_lvbm_restore_pending = 0u;  /* not the debug size: nothing to put back */
        return;
    }
    *(volatile uint16_t *)(lvbm + 0x118u) = 0x17C0u;
    *(volatile uint16_t *)(lvbm + 0x11Au) = 0x0536u;
    *(volatile uint16_t *)(lvbm + 0x120u) = 0x17C0u;
    *(volatile uint16_t *)(lvbm + 0x122u) = 0x0536u;
    g_lvbm_restore_pending = 0u;
}

/* LiveViewBufferManager+0x181: LV buffers allocated (FUN_4054D118 sets it, FUN_4054CE04 clears it) = an LV session is
 * set up, whatever GUI mode is on top */
static int lv_session_live(void) {
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvbm = fac ? *(const volatile uint32_t *)(fac + 0x1Cu) : 0u;
    return ram_ptr(lvbm) && *(const volatile uint8_t *)(lvbm + 0x181u) != 0u;
}

/* The drive mode the sensor runs (FrontEndViewDriver+0x20), 0 without one */
static uint32_t sensor_mode_now(void) {
    uint32_t lv = lv_service(), fevd = ram_ptr(lv) ? *(const volatile uint32_t *)(lv + 0xA38u) : 0u;
    return ram_ptr(fevd) ? *(const volatile uint32_t *)(fevd + 0x20u) : 0u;
}

/* eDebugLiveViewMode on (idx 6 = 3000x2000): LiveViewDebugService (factory+0x14) +0xF on, +0x10 index. Works from the next
 * LV entry on. */
static int lv3k_arm(uint32_t idx) {
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvs = fac ? *(const volatile uint32_t *)(fac + 0x14u) : 0u;
    if (!lvs) return 0;
    *(volatile uint32_t *)(lvs + 0x10u) = idx;
    *(volatile uint8_t *)(lvs + 0x0Fu)  = 1u;
    g_debug_lv_armed = (uint8_t)(idx + 1u);
    g_lvbm_restore_pending = 0u;
    return 1;
}

static void lv3k_disarm(void) {
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)();
    if (fac && g_debug_lv_armed) {
        uint32_t lvs = *(const volatile uint32_t *)(fac + 0x14u);
        if (lvs) {
            *(volatile uint8_t *)(lvs + 0x0Fu) = 0u;
            *(volatile uint32_t *)(lvs + 0x10u) = 0u;
        }
        g_debug_lv_armed = 0u;
        g_lvbm_restore_pending = 1u;
        lvbm_restore_if_idle();
    }
    if (g_ssd19_slot) {
        *(volatile uint32_t *)g_ssd19_slot = g_ssd19_orig;
        g_ssd19_slot = 0u;
    }
}

/* --- LV exposure cap (lv_cap=0 turns it off, docs/mjpeg-video.md "Exposure cap") ---
 * The LV AE (FUN_409ACD64 and the other program functions) integrates over at most *(LVA+0x6974) sensor frames:
 * SetupAeConfig 0x4069BA28 writes 6 for drive mode 6 and 0x18..0x24 (still LV, 3K), 2 for 0x10/0x11, 4 for 0x12/0x13
 * and 1 for the movie modes 1..5. Over 1 the sensor delivers every 2nd..6th frame in dim light (KP: 100 Hz -> 50/s).
 * The app uses the movie modes' 1. RAM only; SetupAeConfig rewrites it at every LV entry, so leaving LV needs no
 * restore (and the LV factory must not be called outside LV: it crashed QEMU later in rel_mpl). */
#define LVA_MAX_VD 0x6974u
static uint32_t g_cap_lva, g_cap_lva_orig;  /* the LVA patched and its old limit */

static uint32_t lv_ae(void) {
    uint32_t lv = lv_service(), lva = ram_ptr(lv) ? *(const volatile uint32_t *)(lv + 0xAA4u) : 0u;
    return ram_ptr(lva) ? lva : 0u;
}

static void lv_cap_set(void) {
    uint32_t lva = lv_ae();
    if (!lva) return;
    volatile uint32_t *mx = (volatile uint32_t *)(lva + LVA_MAX_VD);
    if (*mx < 2u || *mx > 8u) return;       /* already 1, or not a value SetupAeConfig writes */
    g_cap_lva = lva;
    g_cap_lva_orig = *mx;
    *mx = 1u;
}

static int in_liveview(void);
static void lv_cap_restore(void) {  /* app exit while in LV */
    if (g_cap_lva && in_liveview() && lv_ae() == g_cap_lva && *(volatile uint32_t *)(g_cap_lva + LVA_MAX_VD) == 1u)
        *(volatile uint32_t *)(g_cap_lva + LVA_MAX_VD) = g_cap_lva_orig;
    g_cap_lva = 0u;
}

/* Sensor frame timing as programmed: XHS clocks per line, lines per frame (SG setters 0x409FC370). 0 = unknown */
static int sg_timing(uint32_t *hd, uint32_t *vd) {
    uint32_t ssd = sync_driver(), sg = ssd ? *(const volatile uint32_t *)(ssd + 0x90u) : 0u;
    if (!ram_ptr(sg)) return 0;
    *hd = *(const volatile uint16_t *)(sg + 0x64u) + 1u;
    *vd = *(const volatile uint16_t *)(sg + 0x6Au) + 1u;
    return *hd >= 200u && *hd <= 2000u && *vd >= 500u && *vd <= 10000u;
}

/* --- Camera & LiveView inspection --- */
static uint32_t get_gui_mode(void) {
    uint32_t app = *(const volatile uint32_t *)(FW_GUI_FACTORY + 4u);
    if (!app) return 0u;
    uint32_t mgr = *(const volatile uint32_t *)(app + 0xACu);
    if (!mgr) return 0u;
    return ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr);
}

typedef struct {
    uint32_t y_base;
    uint32_t uv_base;
    uint32_t w;
    uint32_t h;
    uint32_t pitch;
    uint32_t slot;        /* the YCC slot taken */
    uint32_t vsync;
    uint8_t  is_fullres;
    uint8_t  rot;         /* Ch0 rotates over the 4 slots (movie / remote LV, drive modes 0x10..0x17) */
    uint8_t  still;       /* still LV: the source is the whole 3:2 sensor area, squeezed (2000x800: pixels 0.6 wide) */
} lv_frame_src_t;

static int get_lv_frame_src(lv_frame_src_t *out) {
    mem_zero(out, sizeof(*out));
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)();
    if (fac) {
        uint32_t lv   = *(const volatile uint32_t *)(fac + 0x04u); /* m_pcLiveViewService */
        uint32_t lvbm = *(const volatile uint32_t *)(fac + 0x1Cu); /* m_pcLiveViewBufferManager */
        uint32_t bset = *(const volatile uint32_t *)(fac + 0x20u); /* m_pcCaptureBayerParameterSetting */
        if (lv >= RAM_BASE && lv < 0x80000000u &&
            lvbm >= RAM_BASE && lvbm < 0x80000000u &&
            bset >= RAM_BASE && bset < 0x80000000u) {
            uint32_t bayer = *(const volatile uint32_t *)(bset + 0x17E4u);
            if (bayer >= RAM_BASE && bayer < 0x80000000u) {
                uint32_t sw = *(const volatile uint16_t *)(bayer + 6u);
                uint32_t sh = *(const volatile uint16_t *)(bayer + 8u);
                uint32_t sp = *(const volatile uint16_t *)(bayer + 10u);
                uint32_t uv_off = *(const volatile uint32_t *)(lvbm + 0x108u);
                /* Recipe types 0/3 (still and magnified LV, +0x440 = 1): ColorProcess Ch0 always writes YCC slot 0 (the
                 * firmware's LCD resize reads it, SetupResizeProcessConfig 0x409C8130; KP: the other slots are never
                 * written). Types 1/2/4/5 (remote LV lv+0x7DB bit 1, movie lv+0x959C, drive modes 0x10..0x17:
                 * CreateRecipeSequence / FUN_409D0760) rotate over the slots: the Ch0 start bank YWBANK 0x20061210 bits 4-5
                 * is the slot of the frame being written or, once the LV task has set up the next frame, the one after it. Two
                 * slots before it is finished in both cases and stays untouched for over a frame. */
                uint32_t fevd = *(const volatile uint32_t *)(lv + 0xA38u);
                uint32_t mode = ram_ptr(fevd) ? *(const volatile uint8_t *)(fevd + 0x20u) : 0u;
                uint32_t rot = *(const volatile uint8_t *)(lv + 0x959Cu) || (*(const volatile uint8_t *)(lv + 0x7DBu) & 2u) ||
                               (mode >= 0x10u && mode <= 0x17u) ||
                               (g_patched_3k_rot && *(const volatile uint8_t *)(lv + 0xF4Cu) == 0u);
                uint32_t slot = rot ? ((R(0x20061210u) >> 4) + 2u) & 3u : 0u;
                uint32_t yb = *(const volatile uint32_t *)(lvbm + 0x4Cu + slot * 4u);
                if (yb >= RAM_BASE && yb < 0x80000000u &&
                    sw >= 160u && sw <= 6096u && sh >= 120u && sh <= 4144u &&
                    sp >= sw && sp <= 8192u && uv_off >= sp * sh) {
                    out->y_base     = yb;
                    out->uv_base    = yb + uv_off;
                    out->w          = sw;
                    out->h          = sh;
                    out->pitch      = sp;
                    out->slot       = slot;
                    out->vsync      = *(const volatile uint16_t *)(lv + 0x7E8u);
                    out->is_fullres = 1u;
                    out->rot        = (uint8_t)rot;
                    out->still      = !*(const volatile uint8_t *)(lv + 0x959Cu) && !*(const volatile uint8_t *)(lv + 0x7DBu);
                    return 1;
                }
            }
        }
    }
    /* Fallback: LCD_MAIN NV12 display plane (720x480) */
    uint32_t isz = R(LCD_MAIN + M_ISIZE);
    uint32_t w = isz & 0xFFFFu, h = isz >> 16;
    uint32_t ysa = R(LCD_MAIN + M_YSA0), csa = R(LCD_MAIN + M_CSA0), p = R(LCD_MAIN + M_YHGA);
    if ((R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u &&
        ysa >= RAM_BASE && csa >= RAM_BASE && w >= 160u && h >= 120u && p >= w) {
        out->y_base     = ysa;
        out->uv_base    = csa;
        out->w          = w;
        out->h          = h;
        out->pitch      = p;
        out->vsync      = api->ticks_ms();
        out->is_fullres = 0u;
        return 1;
    }
    return 0;
}

/* --- Hardware 1-pass JPEG encode (JpegCodecService::EncodeProcess 0x40508AC4) ---
 * EncodeProcess takes the codec mutex, programs the codec and returns; the listener fires when the frame is done (g_jcs_done,
 * and g_eflg when the app made one). Then FW_JCS_FINISH(the value returned) frees the codec. */
static uint32_t hw_jpeg_submit(const lv_frame_src_t *src, uint32_t out_w, uint32_t out_h, uint8_t *dst, uint32_t max_jpg) {
    if (!dst || out_w < 64u || out_h < 64u) return 0u;
    if (out_w > src->w) out_w = src->w;
    if (out_h > src->h) out_h = src->h;
    out_w &= ~15u;
    out_h &= ~15u;
    if (out_w < 64u || out_h < 64u) return 0u;

    uint32_t x0 = ((src->w - out_w) >> 1) & ~15u;
    uint32_t y0 = ((src->h - out_h) >> 1) & ~1u;
    uint32_t ysa = src->y_base + y0 * src->pitch + x0;
    uint32_t csa = src->uv_base + (y0 >> 1) * src->pitch + x0;

    uint32_t bp = ((uint32_t (*)(void))FW_GET_BACKEND_PIPE)();
    if (!bp) return 0u;
    uint32_t pipe = *(const volatile uint32_t *)(bp + 0x18u);
    if (!pipe) return 0u;
    uint32_t jcs = *(const volatile uint32_t *)(pipe + 0x54u);
    if (!jcs) return 0u;

    uint8_t *cfg = (uint8_t *)g_jcs_cfg;
    mem_zero(g_jcs_cfg, sizeof(g_jcs_cfg));
    g_jcs_cfg[0] = ysa;
    g_jcs_cfg[1] = csa;
    g_jcs_cfg[2] = 0u;
    g_jcs_cfg[3] = (uint32_t)dst;
    *(uint16_t *)(cfg + 0x10u) = (uint16_t)src->pitch;
    *(uint16_t *)(cfg + 0x12u) = (uint16_t)out_w;
    *(uint16_t *)(cfg + 0x14u) = (uint16_t)out_h;
    *(uint16_t *)(cfg + 0x16u) = 4u;
    g_jcs_cfg[6] = max_jpg;
    g_jcs_cfg[8] = g_jpg_q;
    cfg[0x24u] = 0u;    /* full resolution (no 1/2 downscale) */
    cfg[0x25u] = 0u;
    cfg[0x26u] = 2u;    /* 4:2:0 NV12 */
    cfg[0x27u] = 0u;
    cfg[0x28u] = 2u;    /* eCacheFlush = 2: skip full L1 svc #10 */

    g_jcs_done = 0u;
    g_jcs_len  = 0u;
    if (g_eflg_ok) ((uint32_t (*)(void *, uint32_t))FW_EFLG_CLEAR)(g_eflg, 1u);
    ((uint32_t (*)(uint32_t, const void *, void *))FW_JCS_ENCODE)(jcs, &g_jcs_listener, g_jcs_cfg);
    return jcs;
}

#define POOL_MARGIN (64u * 1024u * 1024u)  /* IMAGE pool left free by a burst (a still capture takes ~57 MB) */
/* IMAGE pool (api->alloc's): free bytes in total and the largest free block */
static void pool_info(uint32_t *free_total, uint32_t *largest) {
    *free_total = *largest = 0u;
    uint32_t mgr = ((uint32_t (*)(void))FW_GET_MEMPOOL)();
    if (mgr) ((int (*)(uint32_t, int, uint32_t *, uint32_t *))FW_MEMPOOL_REF)(mgr, 0, free_total, largest);
}

/* The AF mode button or GREEN alone (released, INFO not touched: with INFO they are the launcher's hotkey) */
static inline int settings_tap(void) {
    static uint8_t down, combo;
    if (api->key_is_down(KPHB_KEY_AFMODE) || api->key_is_down(KPHB_KEY_GREEN)) {
        if (!down) combo = 0u;
        down = 1u;
        if (api->key_is_down(KPHB_KEY_INFO)) combo = 1u;
        return 0;
    }
    int tap = down && !combo;
    down = 0u;
    return tap;
}
#endif
