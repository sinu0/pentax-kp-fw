/*
 * MJPEG Hardware Video Recorder & Slow-Motion / High-Res Engine (Pentax KP fw 1.31).
 *
 * Background KPHB app (bg=1), started/stopped from the Launcher Apps tab ("MJPEG Video").
 * Uses the stock M-7M hardware JPEG encoder (JpegCodecService::EncodeProcess 0x40508AC4,
 * 1-pass adaptive Q) on the full-resolution ColorProcess NV12 ring buffer in
 * LiveViewBufferManager (0x410543E8 -> +0x18 LV -> +0xA4C LVBM -> +0x4C[0..3]),
 * bypassing the Level-4.1 (~245k MB/s, 1080p30) RB H.264 encoder ceiling.
 *
 * Writes standard playable RIFF/AVI (MJPG + idx1) clips to C:\KPHB\MJPEG\MJP_NNNN.AVI
 * and telemetry / benchmark results to C:\KPHB\MJPEG.LOG. Zero NAND writes.
 *
 * 12 factory-calibrated IMX271 sensor presets + built-in HW JPEG & SD benchmark:
 *   0: 2K 24p Cinema      (2000x1120 @ 23.98p, sensor 0x01)
 *   1: 2K 3:2 OpenGate    (2000x1328 @ 29.97p, sensor 0x07)
 *   2: 2.5K Scope 1:1     (2560x1088 @ 30.00p, sensor 0x09 6000x1200 unbinned)
 *   3: 3K 16:9 15p        (2992x1680 @ 14.99p, eDebugLV=6 -> 0x24 3000x2000, stock SG timing, div fix; KP-proven 15 fps)
 *   4: 1080p50 True Full  (1920x1088 @ 50.00p, sensor 0x10 2000x1334 @ 50Hz)
 *   5: 1080p60 Scope      (1920x800  @ 59.98p, sensor 0x06 stock LV 60Hz, zero .text patch)
 *   6: 720p100 Slow-Mo    (1280x720  @ 100.0p, sensor 0x11 CAF 100Hz -> 24p 4.2x)
 *   7: 540p150 Slow-Mo    (960x544   @ 150.2p, sensor 0x12 CAF 150Hz -> 24p 6.3x)
 *   8: 480p200 Slow-Mo    (848x480   @ 200.3p, sensor 0x13 CAF 200Hz -> 24p 8.3x)
 *   9: 360p200 Slow-Mo    (640x368   @ 200.3p, sensor 0x13 CAF 200Hz -> 24p 8.3x)
 *  10: HW Bench           (measures real HW JPEG ms/frame & SD MB/s on KP)
 *  11: 3K 3:2 22p         (2992x2000 @ 22.44p, eDebugLV=6 -> 0x24, stock line time 758, V-blank trimmed)
 *  12: 3K 16:9 24p        (2992x1680 @ 23.98p, eDebugLV=6 -> 0x24, line time 708 (-6.6%); 30p only via 3k_mode=30)
 *
 * Controls in Live View (Mode 3):
 *   - GREEN (alone): cycle preset (re-enter LV for a new sensor drive mode)
 *   - RAW / Fx1:     start / stop MJPEG AVI recording (or run HW Bench)
 *
 * Optional C:\KPHB\MJPEG.INI:
 *   preset=0..12           (or preset=bench)
 *   quality_pct=50..150    (scales target KB/frame, default 100)
 *   slowmo_out_fps=0|24|30 (AVI playback fps for slow-mo presets 6..9; default 24)
 *   max_frames=N           (auto-stop after N frames; 0 = manual stop)
 *   override_sensor=1|0    (apply preset sensor drive mode on next LV entry; default 1)
 *   burst_s=0..60          (slow-mo presets 6..9: record N s into RAM, then write the AVI; 0 = stream; default 3)
 *   ring_mb=8..256         (RAM between the capture and the card writer task, 4 blocks; default 32)
 *   lv_cap=0|1             (100/150/200 Hz & 3K presets: cap the LV AE exposure to one frame, so no dropped VDs)
 *   3k_mode=0|stock|15|22|24|30 (3K sync 0x19 tier: 0=preset default, stock=untouched, 15=AE-fixed 758x6348,
 *                                22=stock XHS 758x4240, 24=708x4248 Cinema, 30=540x4456 HS)
 *   3k_hd=450..1620        (optional custom XHS clocks for 3K sync 0x19; 0=from 3k_mode)
 *   3k_vd=4060..9000       (optional custom VD XHS ticks for 3K sync 0x19; 0=from 3k_mode)
 *   3k_rot=0|1             (3K 4-slot rotating Ch0 via CreateRecipeSequence type 2; 0=1-slot RAM-only default,
 *                           1=4-slot rotating, eliminates 28 ms timed wait & gives 125 ms tear-free window)
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

/* --- Firmware 1.31 verified addresses --- */
#define FW_LV_FACTORY        0x4054C470u  /* LiveViewServiceFactory* (): +0x14 LVState*, +0x18 LVService* */
#define FW_LVBM_RING_IDX     0x410037DCu  /* AllocRecipeBuffer(2) active ring index (0..3) */
#define FW_SELECT_SENSOR_MOV 0x406795CCu  /* SelectSensorDriveMode: mov r4, #6 (0xE3A04006) */
#define FW_SELECT_STOCK_WORD 0xE3A04006u
#define FW_CREATE_REC_MOV2   0x4067495Cu  /* CreateRecipeSequence: movne r5, #2 (0x13A05002 -> 0xE3A05002 = 4-slot) */
#define FW_CREATE_REC_STOCK  0x13A05002u
#define FW_CREATE_REC_ROT    0xE3A05002u

#define FW_GET_BACKEND_PIPE  0x403F1800u  /* GetBackendPipeline() -> *(+0x18) = JpegCodecPipeService* */
#define FW_JCS_ENCODE        0x40508AC4u  /* JpegCodecService::EncodeProcess(jcs, listener, cfg) */
#define FW_JCS_FINISH        0x405092D8u  /* JpegCodecService finish + mutex unlock */
#define FW_EFLG_CREATE       0x40740E74u  /* int EventFlag::Create_2(eflg, init_ptn) */
#define FW_EFLG_SET          0x40741084u  /* bool EventFlag::Set(eflg, set_ptn) */
#define FW_EFLG_CLEAR        0x407410ECu  /* bool EventFlag::Clear(eflg, clr_ptn) */
#define FW_EFLG_WAIT_OR      0x40741154u  /* bool EventFlag::WaitOr_2(eflg, ptn, out, tmo_ms) */

#define FW_ACRE_TSK          0x40326ECCu  /* int acre_tsk(const T_CTSK *) -> tid */
#define FW_EXT_TSK           0x40316B74u  /* ext_tsk() */
#define FW_DEL_TSK           0x403272F4u  /* del_tsk(tid): delete a dormant task */
#define FW_CHG_PRI           0x40327060u  /* ER chg_pri(tskid 0 = self, pri) */
#define FW_GET_PRI           0x40331F0Cu  /* ER get_pri(tskid 0 = self, short *pri) */

#define FW_GET_MEMPOOL       0x4073D4E0u  /* MemoryPool *() (api->alloc's IMAGE pool is its index 0) */
#define FW_MEMPOOL_REF       0x4073D92Cu  /* bool (mgr, idx, *free_total, *largest_block): ref_mpl */

#define FW_GUI_FACTORY       0x4101FDE0u  /* *(+4) = GuiApp*, *(GuiApp+0xAC) = GuiModeManager* */
#define FW_GUI_ACTIVE_MODE   0x406ED14Cu  /* uint32_t GuiModeManager::GetActiveModeId(mgr) */

#define FW_PL310_BASE        0xF8102000u
#define FW_PL310_CLEAN_INV   0x403124A0u  /* bare way-by-way clean+inv (no spinlock) */
#define FW_L2_CLEAN_INV_ALL  0x40982A88u  /* thread-safe per-way PL310 clean+inv all 8 ways (svc #7 + HW spinlock) */
#define FW_L2_INV_RANGE      0x40982AECu  /* thread-safe PL310 invalidate PA range (0x770) */
#define FW_L2_CLEAN_INV_RNG  0x40982BBCu  /* thread-safe PL310 clean+inv PA range (0x7F0) */
#define RAM_BASE             0x40000000u
#define RAM_RO_END           0x41000000u
#define RAM_RW_MMU_VA        0xB0000000u
#define RAM_RW_FALLBACK      0xC0000000u

/* LCD MMIO (same as lvtrack.c / agent.c) */
#define LCD_MAIN  0x200C4000u
#define LCD_OSD0  0x200C6000u
#define R(a)      (*(volatile uint32_t *)(a))
#define TRG       0x100u
#define IDT       0x200u
#define TISIZE    0x204u
#define M_ISIZE   0x204u
#define M_YSA0    0x210u
#define M_CSA0    0x220u
#define M_YHGA    0x240u
#define O_ISIZE0  0x400u
#define O_SA0     0x440u
#define O_HGA0    0x4C0u
#define O_AREN    0x540u

#define OSD_W     720u
#define OSD_H     480u
#define HUD_X     12u
#define HUD_Y     12u
#define HUD_W     460u
#define HUD_H     74u

/* Memory budgets (allocated from 946 MB Pool 0) */
#define JPG_MAX_BYTES   (2u * 1024u * 1024u)  /* 2 MiB DMA buffer for single JPEG frame (headroom for 6 MP 3K) */
#define WRITE_BUF_SIZE  (2u * 1024u * 1024u)  /* 2 MiB sequential SD staging buffer */
#define AVI_HDR_SIZE    4096u                 /* sector-aligned RIFF/AVI header */
#define MAX_FRAMES      36000u                /* up to 36k frames per AVI clip */
#define MAX_AVI_BYTES   0xEC000000u           /* ~3.68 GiB safe ceiling under FAT32 4 GiB */

/* --- Preset table (all factory-calibrated Pentax KP IMX271 sensor drive modes) --- */
typedef struct {
    const char *name;
    uint16_t    out_w;
    uint16_t    out_h;
    uint16_t    cap_fps_x10;   /* capture fps * 10 (e.g. 240, 300, 500, 600, 1000, 1500, 2000) */
    uint16_t    play_fps;      /* default AVI header fps (24 for slow-mo, else native) */
    uint16_t    target_kb;     /* target JPEG size per frame in KiB */
    uint8_t     sensor_mode;   /* SelectSensorDriveMode value (0x01..0x24) */
    uint8_t     use_debug_lv;  /* 1 = use LiveViewState eDebugLiveViewMode (pure RAM data write) */
    uint8_t     debug_lv_idx;  /* LiveViewState+0x10 value when use_debug_lv == 1 */
    uint8_t     is_slowmo;     /* 1 = respects slowmo_out_fps */
} mjpeg_preset_t;

#define PRESET_BENCH 10u
#define N_PRESETS    13u

static const mjpeg_preset_t PRESETS[N_PRESETS] = {
    /*  0 */ { "2K 24p Cinema",    2000u, 1120u,  240u, 24u, 320u, 0x01u, 0u,  0u, 0u },
    /*  1 */ { "2K 3:2 OpenGate",  2000u, 1328u,  300u, 30u, 320u, 0x07u, 0u,  0u, 0u },
    /*  2 */ { "2.5K Scope 1:1",   2560u, 1088u,  300u, 30u, 360u, 0x09u, 0u,  0u, 0u },
    /*  3 */ { "3K 16:9 15p",      2992u, 1680u,  150u, 15u, 480u, 0x24u, 1u,  6u, 0u },
    /*  4 */ { "1080p50 True",     1920u, 1088u,  500u, 50u, 220u, 0x10u, 0u,  0u, 0u },
    /*  5 */ { "1080p60 Scope",    1920u,  800u,  600u, 60u, 180u, 0x06u, 0u,  0u, 0u },
    /*  6 */ { "720p100 SloMo",    1280u,  720u, 1000u, 24u, 110u, 0x11u, 0u,  0u, 1u },
    /*  7 */ { "540p150 SloMo",     960u,  544u, 1500u, 24u,  75u, 0x12u, 0u,  0u, 1u },
    /*  8 */ { "480p200 SloMo",     848u,  480u, 2000u, 24u,  55u, 0x13u, 0u,  0u, 1u },
    /*  9 */ { "360p200 SloMo",     640u,  368u, 2000u, 24u,  38u, 0x13u, 0u,  0u, 1u },
    /* 10 */ { "HW Bench",            0u,    0u,    0u,  0u,   0u, 0x06u, 0u,  0u, 0u },
    /* 11 */ { "3K 3:2 22p",       2992u, 2000u,  224u, 22u, 560u, 0x24u, 1u,  6u, 0u },
    /* 12 */ { "3K 16:9 24p",      2992u, 1680u,  240u, 24u, 400u, 0x24u, 1u,  6u, 0u },
};

/* --- Globals --- */
static const kphb_api_t *api;
static uint32_t g_rw_base = RAM_RW_FALLBACK;
static uint32_t g_patched_sensor_word = 0u; /* non-zero if 0x406795CC currently patched */
static uint32_t g_patched_3k_rot = 0u;      /* non-zero if 0x4067495C patched to 4-slot recipe type 2 */
static uint8_t  g_debug_lv_armed = 0u;      /* eDebugLV index + 1 while the app holds the flag */
static uint8_t  g_lvbm_restore_pending = 0u; /* FUN_4054d118 permanently raises lvbm dims under eDebugLV */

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

/* Buffers (Pool 0) */
static uint8_t  *g_jpg_raw = (uint8_t *)0;
static uint8_t  *g_jpg_buf[2];          /* codec output, ping-pong: one is encoded while the other is stored */
static uint8_t  *g_wbuf    = (uint8_t *)0;
static uint32_t *g_idx_off = (uint32_t *)0;
static uint32_t *g_idx_len = (uint32_t *)0;
static uint32_t *g_osd_fb  = (uint32_t *)0;
static uint8_t   g_avi_hdr[AVI_HDR_SIZE];
static uint32_t  g_blk_size;            /* active ring block size (0 outside recording) */

/* Configuration */
static uint32_t g_preset        = 0u;
static uint32_t g_quality_pct   = 100u;
static uint32_t g_slowmo_fps    = 24u;
static uint32_t g_max_frames    = 0u;
static uint32_t g_override_sens = 1u;
static uint32_t g_ring_mb       = 32u;
static uint32_t g_burst_s       = 3u;     /* slow-mo presets: seconds into RAM, then to the card; 0 = stream */
static uint32_t g_3k_mode       = 0u;     /* 0=preset default, 1=stock(untouched), 15/22/24/30=tuned sync 0x19 */
static uint32_t g_3k_hd         = 0u;     /* optional custom XHS clocks for 3K sync 0x19 (450..1620) */
static uint32_t g_3k_vd         = 0u;     /* optional custom VD XHS ticks for 3K sync 0x19 (4060..9000) */
static uint32_t g_3k_rot        = 0u;     /* 1 = 4-slot rotating Ch0 in 3K (CreateRecipeSequence type 2) */

/* Last status line for OSD0 */
static char g_status[64];

/* --- Minimal freestanding helpers --- */
static void mem_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0u;
}

/* Fast burst copy for word-aligned src (the codec buffer); dst is a movi chunk, 4- or 2-aligned (RIFF pads to even).
 * Uses 8-word (32 B = 1 cache line) LDMIA/STMIA bursts when 4-aligned, and 4-word unrolled shift-merge when 2-aligned. */
static void mem_copy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (!((uint32_t)s & 3u) && n >= 8u) {
        if (!((uint32_t)d & 3u)) {
            if (n >= 32u) {
                uint32_t cnt = n >> 5;
                __asm__ volatile(
                    "1:\n\t"
                    "ldmia %1!, {r3, r4, r5, r6}\n\t"
                    "stmia %0!, {r3, r4, r5, r6}\n\t"
                    "ldmia %1!, {r3, r4, r5, r6}\n\t"
                    "stmia %0!, {r3, r4, r5, r6}\n\t"
                    "subs  %2, %2, #1\n\t"
                    "bne   1b\n\t"
                    : "+r"(d), "+r"(s), "+r"(cnt)
                    :
                    : "r3", "r4", "r5", "r6", "memory", "cc");
                n &= 31u;
            }
            const uint32_t *ws = (const uint32_t *)s;
            uint32_t *wd = (uint32_t *)d;
            for (; n >= 4u; n -= 4u) *wd++ = *ws++;
            d = (uint8_t *)wd;
            s = (const uint8_t *)ws;
        } else if (((uint32_t)d & 3u) == 2u) {
            const uint32_t *ws = (const uint32_t *)s;
            uint32_t w = *ws++;
            *(uint16_t *)d = (uint16_t)w;  /* now dst is word-aligned, w's high half pending */
            uint32_t *wd = (uint32_t *)(d + 2u);
            for (n -= 4u; n >= 16u; n -= 16u) {
                uint32_t a = ws[0], b = ws[1], c = ws[2], e = ws[3];
                ws += 4;
                wd[0] = (w >> 16) | (a << 16);
                wd[1] = (a >> 16) | (b << 16);
                wd[2] = (b >> 16) | (c << 16);
                wd[3] = (c >> 16) | (e << 16);
                wd += 4;
                w = e;
            }
            for (; n >= 4u; n -= 4u) {
                uint32_t nx = *ws++;
                *wd++ = (w >> 16) | (nx << 16);
                w = nx;
            }
            *(uint16_t *)wd = (uint16_t)(w >> 16);
            d = (uint8_t *)wd + 2u;
            s = (const uint8_t *)ws;
        }
    }
    while (n--) *d++ = *s++;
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

static uint32_t str_len(const char *s) {
    uint32_t n = 0u;
    while (s[n]) n++;
    return n;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

static char *put_s(char *p, const char *s) {
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}

static char *put_u(char *p, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u) {
        uint32_t q = udiv32(v, 10u);
        tmp[n++] = (char)('0' + (v - q * 10u));
        v = q;
    }
    while (n > 0) *p++ = tmp[--n];
    *p = 0;
    return p;
}

static char *put_x(char *p, uint32_t v) {  /* 8 hex digits */
    for (int s = 28; s >= 0; s -= 4) *p++ = "0123456789abcdef"[(v >> s) & 15u];
    *p = 0;
    return p;
}

static char *put_u4(char *p, uint32_t v) {
    for (int i = 3; i >= 0; i--) {
        uint32_t d = 1u;
        for (int j = 0; j < i; j++) d *= 10u;
        uint32_t dig = udiv32(v, d);
        v -= dig * d;
        *p++ = (char)('0' + (dig % 10u));
    }
    *p = 0;
    return p;
}

static uint32_t parse_u32(const char *s) {
    uint32_t v = 0u;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_4cc(uint8_t *p, char a, char b, char c, char d) {
    p[0] = (uint8_t)a; p[1] = (uint8_t)b; p[2] = (uint8_t)c; p[3] = (uint8_t)d;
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

static void init_rw_alias(void) {
    g_rw_base = RAM_RW_FALLBACK;
    if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) == 0u) return;
    uint32_t ttbr = api->mmu_l1_table;
    if (!ttbr) return;
    volatile uint32_t *l1 = (volatile uint32_t *)ttbr;
    for (uint32_t mb = 0u; mb < 16u; mb++) {
        uint32_t idx = (RAM_RW_MMU_VA >> 20) + mb;
        l1[idx] = (RAM_BASE + (mb << 20)) | 0x00000C02u; /* Section, AP=3, CB=0 */
    }
    cache_sync_range(ttbr + ((RAM_RW_MMU_VA >> 20) * 4u), 64u);
    g_rw_base = RAM_RW_MMU_VA;
}

static int patch_fw_u32(uint32_t va, uint32_t expect_old, uint32_t newv) {
    if (va < RAM_BASE || va >= RAM_RO_END || (va & 3u)) return 0;
    uint32_t cur = *(const volatile uint32_t *)va;
    if (cur == newv) return 1;
    if (expect_old && cur != expect_old) return 0;
    volatile uint32_t *rw = (volatile uint32_t *)(g_rw_base + (va - RAM_BASE));
    *rw = newv;
    __asm__ volatile("dsb" : : : "memory");
    cache_sync_range(va, 4u);
    if (*(const volatile uint32_t *)(FW_PL310_BASE + 0x000u) != 0u) {
        ((void (*)(void))FW_PL310_CLEAN_INV)();
    }
    return (*(const volatile uint32_t *)va == newv) ? 1 : 0;
}

static void log_append(const char *msg);

/* --- Sensor drive mode control (100% reversible) --- */
/* docs/mjpeg-video.md "Sensor drive modes in still LV": SetupLiveView picks still drive mode 6, which programs the
 * SynchronousSignalDriver with sync entry 0xA (HD 758 clk x 1586 lines = 60 Hz). Modes 0x11/0x12 use the same sensor
 * readout and Bayer window with entries 0xF/0x10 (540 x 1334 = 100 Hz, 540 x 888 = 150 Hz). Pointing entry 0xA at
 * 0xF/0x10 gives 100/150 Hz in still LV by a heap data write: no .text patch, so no I-cache question.
 *
 * Real 3K (mode 0x24 = eDebugLiveViewMode 6, RO=7, 3000x2000 2x2 binned full APS-C, sync entry 0x19):
 * Stock sync[0x19] is {hd=1516, 100, div=2, vd=3174, half=1586, alt=1032}: FUN_409f9b30 writes SG_HD = 1516/2-1 = 757
 * and FUN_409f9d28 writes SG_VD = 3174*2-1 = 6347 (already 14.99 Hz!), while FUN_409fa130 double-counts div=2 into
 * 133.45 ms (7.49 Hz) and FUN_409f9fc0 clamps SHR at 3174 (half the frame!). Normalizing sync[0x19] to div=1 fixes both
 * LV AE and SHR, and trimming the 1122 wasted V-blanking lines (active+OPB = 2052 lines = 4104 XHS ticks) yields:
 *   - 15p: hd=758, vd=6348 (100% stock SG timing, AE/SHR fixed) -> 14.99 fps
 *   - 22p: hd=758, vd=4240 (100% stock XHS=758, +68 lines blanking) -> 22.44 fps
 *   - 24p: hd=708, vd=4248 (-6.6% XHS, +72 lines blanking) -> 23.98 fps Cinema
 *   - 30p: hd=540, vd=4456 (stock HS XHS=540, +176 lines blanking, 2.82/3.76 px/clk) -> 29.97 fps
 * All pure RAM data writes (zero .text patch, zero I-cache risk). */
#define SSD_SYNC_STILL 0x0Au
#define SSD_SYNC_3K    0x19u
typedef struct { uint16_t hd, pulse, div, vd, half, alt; } ssd_sync_entry_t;
static uint32_t g_ssd_slot   = 0u;   /* &ssd->sync[0xA] while redirected */
static uint32_t g_ssd_orig   = 0u;   /* its stock pointer */
static uint32_t g_ssd19_slot = 0u;   /* &ssd->sync[0x19] while redirected for 3K */
static uint32_t g_ssd19_orig = 0u;   /* its stock pointer */
static ssd_sync_entry_t g_sync19_custom;
static uint32_t g_ic_sled    = 0u;   /* I-cache eviction stubs (pool block, never freed) */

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

static int redirect_still_sync(uint32_t src_id, uint32_t hd, uint32_t lines) {
    uint32_t ssd = sync_driver();
    if (!ssd) return 0;
    uint32_t slot = ssd + 0x14u + SSD_SYNC_STILL * 4u;
    uint32_t orig = *(const volatile uint32_t *)slot;
    uint32_t src = *(const volatile uint32_t *)(ssd + 0x14u + src_id * 4u);
    if (!sync_entry_is(orig, 0x2F6u, 0x632u) || !sync_entry_is(src, hd, lines)) return 0;
    g_ssd_slot = slot;
    g_ssd_orig = orig;
    *(volatile uint32_t *)slot = src;
    return 1;
}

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

/* The A9 L1 I-cache (32 KB, 4-way, 32 B lines, index VA[12:5]) is never invalidated for us (USR mode, no firmware
 * SVC), so a patched .text word is only fetched if its line is not cached. Evict it: run 64 `bx lr` stubs at the same
 * VA modulo 8 KB (random replacement leaves the old line with p = 0.75^64). Keeps an 8 KB-aligned sled base so any
 * number of distinct VAs (SelectSensorDriveMode + CreateRecipeSequence) evict their own exact I-cache set. */
static void icache_evict(uint32_t va) {
    if (!g_ic_sled) {
        /* shortcut: the 528 KB block is never freed (code ran there), one per app start; fine for a test app */
        uint32_t raw = (uint32_t)api->alloc(0x2000u * 66u);
        if (!raw) return;
        g_ic_sled = (raw + 0x1FFFu) & ~0x1FFFu;
    }
    uint32_t base = g_ic_sled + (va & 0x1FE0u);
    if (*(const volatile uint32_t *)base != 0xE12FFF1Eu ||
        *(const volatile uint32_t *)(base + 63u * 0x2000u) != 0xE12FFF1Eu) {
        for (uint32_t i = 0u; i < 64u; i++) {
            *(volatile uint32_t *)(base + i * 0x2000u) = 0xE12FFF1Eu; /* bx lr */
            cache_sync_range(base + i * 0x2000u, 4u);
        }
    }
    for (uint32_t i = 0u; i < 64u; i++) ((void (*)(void))(base + i * 0x2000u))();
    __asm__ volatile("dsb\n\tisb" : : : "memory");
}

/* --- eDebugLiveViewMode (preset 3, docs/mjpeg-video.md "True 3K") ---
 * LiveViewDebugService (factory+0x14): +0xF on, +0x10 index (6 -> drive mode 0x24, 3000x2000). Only the shell command
 * `VIEW_Mode m` writes them in the firmware. SetupLiveView reads them once per LV session (drive mode, 6096x4144
 * buffers), so a write while an LV session is set up does nothing until LV is left and entered again. */
#define DEBUG_LV_HINT "3K: leave LV, enter still LV again"
static uint8_t  g_debug_lv_lost;  /* the flag was found cleared and written again (logged once) */
static uint32_t get_gui_mode(void);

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

/* In LV: 1 = the preset needs an eDebugLV drive mode and the sensor runs another one (the flag came after this LV
 * session's SetupLiveView, or the preset was picked in LV): a clip would only crop the stock 2000x800 frame. */
static int debug_lv_not_active(void) {
    const mjpeg_preset_t *pr = &PRESETS[g_preset];
    return pr->use_debug_lv && g_override_sens && sensor_mode_now() != pr->sensor_mode;
}

/* Main loop: the flag must still be there at the next LV entry. Nothing in the firmware clears it [code]; if the KP
 * does, this writes it again and says so in MJPEG.LOG. */
static void debug_lv_keep(void) {
    if (!g_debug_lv_armed) return;
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvs = fac ? *(const volatile uint32_t *)(fac + 0x14u) : 0u;
    if (!ram_ptr(lvs)) return;
    uint32_t on = *(const volatile uint8_t *)(lvs + 0x0Fu), idx = *(const volatile uint32_t *)(lvs + 0x10u);
    if (on == 1u && idx == g_debug_lv_armed - 1u) return;
    *(volatile uint32_t *)(lvs + 0x10u) = g_debug_lv_armed - 1u;
    *(volatile uint8_t *)(lvs + 0x0Fu)  = 1u;
    if (!g_debug_lv_lost) {
        char line[96], *p = put_s(line, "[MJPEG] eDebugLV was reset (on=");
        p = put_u(p, on); p = put_s(p, " idx="); p = put_u(p, idx); p = put_s(p, "), written again\r\n");
        log_append(line);
        g_debug_lv_lost = 1u;
    }
}

static void restore_sensor_mode(void) {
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
    if (g_ssd_slot) {
        *(volatile uint32_t *)g_ssd_slot = g_ssd_orig;
        g_ssd_slot = 0u;
    }
    if (g_ssd19_slot) {
        *(volatile uint32_t *)g_ssd19_slot = g_ssd19_orig;
        g_ssd19_slot = 0u;
    }
    if (g_patched_3k_rot) {
        patch_fw_u32(FW_CREATE_REC_MOV2, g_patched_3k_rot, FW_CREATE_REC_STOCK);
        icache_evict(FW_CREATE_REC_MOV2);
        g_patched_3k_rot = 0u;
    }
    if (g_patched_sensor_word) {
        patch_fw_u32(FW_SELECT_SENSOR_MOV, g_patched_sensor_word, FW_SELECT_STOCK_WORD);
        icache_evict(FW_SELECT_SENSOR_MOV);
        g_patched_sensor_word = 0u;
    }
}

static void apply_preset_sensor_mode(uint32_t pid) {
    restore_sensor_mode();
    if (!g_override_sens || pid == PRESET_BENCH || pid >= N_PRESETS) return;
    const mjpeg_preset_t *pr = &PRESETS[pid];
    if (pr->use_debug_lv) {
        uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)();
        if (fac) {
            uint32_t lvs = *(const volatile uint32_t *)(fac + 0x14u);
            if (lvs) {
                uint32_t live = (uint32_t)lv_session_live();
                *(volatile uint32_t *)(lvs + 0x10u) = (uint32_t)pr->debug_lv_idx;
                *(volatile uint8_t *)(lvs + 0x0Fu)  = 1u;
                g_debug_lv_armed = (uint8_t)(pr->debug_lv_idx + 1u);
                if (g_3k_rot) {
                    if (patch_fw_u32(FW_CREATE_REC_MOV2, FW_CREATE_REC_STOCK, FW_CREATE_REC_ROT)) {
                        icache_evict(FW_CREATE_REC_MOV2);
                        g_patched_3k_rot = FW_CREATE_REC_ROT;
                    }
                }
                /* live=1: SetupLiveView already ran for this LV session; the mode starts at the next LV entry */
                char line[96], *p = put_s(line, "[MJPEG] eDebugLV=");
                p = put_u(p, pr->debug_lv_idx); p = put_s(p, " armed, LV session live="); p = put_u(p, live);
                p = put_s(p, " gui="); p = put_u(p, get_gui_mode());
                if (g_patched_3k_rot) p = put_s(p, " rot4=1");
                p = put_s(p, "\r\n");
                log_append(line);
                g_lvbm_restore_pending = 0u;
                /* Tune sync[0x19] for mode 0x24 unless 3k_mode=stock (1) */
                uint32_t mode = g_3k_mode ? g_3k_mode : (pr->cap_fps_x10 >= 290u ? 30u : pr->cap_fps_x10 >= 240u ? 24u : pr->cap_fps_x10 >= 220u ? 22u : 15u);
                uint32_t hd = 0u, vd = 0u;
                if (mode == 15u)      { hd = 758u; vd = 6348u; }
                else if (mode == 22u) { hd = 758u; vd = 4240u; }
                else if (mode == 24u) { hd = 708u; vd = 4248u; }
                else if (mode == 30u) { hd = 540u; vd = 4456u; }
                if (g_3k_hd >= 450u && g_3k_hd <= 1620u) hd = g_3k_hd;
                if (g_3k_vd >= 4060u && g_3k_vd <= 9000u) vd = g_3k_vd;
                if (hd && vd) {
                    if (redirect_3k_sync(hd, vd))
                        api->printf("[MJPEG] sensor eDebugLV=%u (mode 0x%x) sync 0x19 -> %ux%u (div=1, alt=%u)\n",
                                    (uint32_t)pr->debug_lv_idx, (uint32_t)pr->sensor_mode,
                                    (uint32_t)g_sync19_custom.hd, (uint32_t)g_sync19_custom.vd,
                                    (uint32_t)g_sync19_custom.alt);
                    else
                        api->printf("[MJPEG] sensor eDebugLV=%u (mode 0x%x) sync 0x19 not found\n",
                                    (uint32_t)pr->debug_lv_idx, (uint32_t)pr->sensor_mode);
                } else {
                    api->printf("[MJPEG] sensor eDebugLV=%u (mode 0x%x) sync 0x19 stock\n",
                                (uint32_t)pr->debug_lv_idx, (uint32_t)pr->sensor_mode);
                }
            }
        }
    } else if (pr->sensor_mode == 0x11u || pr->sensor_mode == 0x12u) {
        int hi = pr->sensor_mode == 0x12u;
        if (redirect_still_sync(hi ? 0x10u : 0x0Fu, 0x21Cu, hi ? 0x378u : 0x536u))
            api->printf("[MJPEG] sensor still sync 0xA -> 0x%x (%u Hz)\n", hi ? 0x10u : 0x0Fu, hi ? 150u : 100u);
        else
            api->printf("[MJPEG] sensor sync table not found\n");
    } else if (pr->sensor_mode != 0x06u) {
        uint32_t insn = 0xE3A04000u | (uint32_t)pr->sensor_mode; /* mov r4, #mode */
        if (patch_fw_u32(FW_SELECT_SENSOR_MOV, FW_SELECT_STOCK_WORD, insn)) {
            icache_evict(FW_SELECT_SENSOR_MOV);
            g_patched_sensor_word = insn;
            api->printf("[MJPEG] sensor SelectSensorDriveMode -> 0x%x\n", (uint32_t)pr->sensor_mode);
        }
    }
}

/* LV vsync counter (LiveViewService+0x7E8), 0 without LV */
static uint32_t lv_vsync(void) {
    uint32_t lv = lv_service();
    return ram_ptr(lv) ? *(const volatile uint16_t *)(lv + 0x7E8u) : 0u;
}

/* Block until LiveViewService+0x7E8 changes from last_v via the firmware's VSYNC EventFlag (lv+0x9848 bit 4,
 * TA_WMUL, set in VSYNC ISR FUN_406710D0). Never clears bit 4 (FUN_40671E48 reads it). Returns 1 if WaitOr_2 woke
 * directly on a fresh VSYNC ISR (so ticks_ms() is within <1 ms of the true VSYNC), 0 on stale bit / fallback sleep. */
static int lv_wait_vsync(uint32_t last_v, uint32_t *t_chk_out) {
    uint32_t lv = lv_service();
    if (ram_ptr(lv) && *(const volatile int32_t *)(lv + 0x984Cu) > 0) {
        uint32_t ptn = 0u;
        if (((uint32_t (*)(void *, uint32_t, uint32_t *, int))FW_EFLG_WAIT_OR)((void *)(lv + 0x9848u), 4u, &ptn, 50) &&
            *(const volatile uint16_t *)(lv + 0x7E8u) != last_v) {
            return 1;
        }
        /* Stale bit 4 (our pri-10 task ran before LV task cleared it) or 50 ms timeout: yield 1 ms */
        if (t_chk_out) *t_chk_out = api->ticks_ms();
        api->sleep_ms(1);
        return 0;
    }
    if (t_chk_out) *t_chk_out = api->ticks_ms();
    api->sleep_ms(1);
    return 0;
}

/* One line per LV entry to MJPEG.LOG: what the sensor really runs (drive mode, sync entry, SG timing, VD rate since
 * the sample (t0, v0)). No sleep here: the main loop must keep seeing key edges. */
/* --- LV exposure cap (lv_cap=1, docs/mjpeg-video.md "Why still LV tops out at 50/s") ---
 * With the 100/150 Hz sync redirect, 200 Hz drive mode (sync 0xE..0x11), or 3K mode 0x24 (sync 0x19, SetupAeConfig
 * iVar7=6) the LV AE may integrate over 2-6 frames (SVR >= 1) and the sensor drops VDs.
 * LVA+0x6810 (AE max exposure us, VD x 6 from SetupAeConfig) = one VD (+0x6848). RAM only; SetupAeConfig rewrites it
 * at every LV entry, so leaving LV needs no restore (and the LV factory must not be called outside LV: it crashed QEMU
 * later in rel_mpl).
 * Not the debug object's LV_INTEG_TIME: its master byte D+4 crashed QEMU in rel_mpl (data abort 0x4046C11C). */
static uint32_t g_lv_cap = 0u;              /* MJPEG.INI lv_cap=0|1 */
static uint32_t g_cap_lva, g_cap_lva_orig;  /* the LVA patched and its old max */

static void lv_cap_apply(void) {
    if (!g_lv_cap) return;
    if (!g_ssd_slot && !g_ssd19_slot) {  /* no redirect: high-rate drive modes (0xE..0x11) or stock 3K (0x19) */
        uint32_t ssd = sync_driver();
        uint32_t sid = ssd ? *(const volatile uint8_t *)(ssd + 0x80u) : 0u;
        if ((sid < 0x0Eu || sid > 0x11u) && sid != SSD_SYNC_3K) return;
    }
    uint32_t lv = lv_service(), lva = ram_ptr(lv) ? *(const volatile uint32_t *)(lv + 0xAA4u) : 0u;
    if (!ram_ptr(lva)) return;
    uint32_t vd = *(const volatile uint32_t *)(lva + 0x6848u);
    volatile uint32_t *mx = (volatile uint32_t *)(lva + 0x6810u);
    if (vd < 2000u || vd > 100000u || *mx == vd) return;
    if (g_cap_lva != lva) {  /* first write this LV session: only onto SetupAeConfig's VD x N (N 2..8) */
        uint32_t m = *mx;
        if (m < 2u * vd || m > 8u * vd) return;
        g_cap_lva = lva; g_cap_lva_orig = m;
    }
    *mx = vd;
}

static int in_liveview(void);
static void lv_cap_restore(void) {  /* app exit while in LV */
    uint32_t lva = g_cap_lva, lv = (lva && in_liveview()) ? lv_service() : 0u;
    if (ram_ptr(lv) && *(const volatile uint32_t *)(lv + 0xAA4u) == lva &&
        *(const volatile uint32_t *)(lva + 0x6810u) == *(const volatile uint32_t *)(lva + 0x6848u))
        *(volatile uint32_t *)(lva + 0x6810u) = g_cap_lva_orig;
    g_cap_lva = 0u;
}

static void sensor_diag(uint32_t t0, uint32_t v0) {
    uint32_t lv = lv_service(), ssd = sync_driver();
    if (!ram_ptr(lv) || !ssd) return;
    uint32_t fevd = *(const volatile uint32_t *)(lv + 0xA38u);
    uint32_t sg = *(const volatile uint32_t *)(ssd + 0x90u);
    uint32_t dt = api->ticks_ms() - t0, dv = (*(const volatile uint16_t *)(lv + 0x7E8u) - v0) & 0xFFFFu;
    char line[224], *p = line;
    p = put_s(p, "[MJPEG] sensor mode="); p = put_u(p, *(const volatile uint32_t *)(fevd + 0x20u));
    p = put_s(p, " sync="); p = put_u(p, *(const volatile uint8_t *)(ssd + 0x80u));
    if (ram_ptr(sg)) {
        p = put_s(p, " hd="); p = put_u(p, *(const volatile uint16_t *)(sg + 0x64u) + 1u);
        p = put_s(p, " vd="); p = put_u(p, *(const volatile uint16_t *)(sg + 0x6Au) + 1u);
    }
    p = put_s(p, " hs="); p = put_u(p, *(const volatile uint16_t *)(ssd + 0x94u));
    p = put_s(p, " kind="); p = put_u(p, *(const volatile uint8_t *)(lv + 0x7DBu));
    p = put_s(p, " zoom="); p = put_u(p, *(const volatile uint16_t *)(lv + 0x94B8u));
    p = put_s(p, " vd/s*10="); p = put_u(p, dt ? udiv32(dv * 10000u, dt) : 0u);
    uint32_t dfac = ((uint32_t (*)(void))FW_LV_FACTORY)(), dbg = ram_ptr(dfac) ? *(const volatile uint32_t *)(dfac + 0x14u) : 0u;
    if (ram_ptr(dbg)) {  /* eDebugLV on:index as the firmware has it now */
        p = put_s(p, " dbg="); p = put_u(p, *(const volatile uint8_t *)(dbg + 0x0Fu));
        p = put_s(p, ":"); p = put_u(p, *(const volatile uint32_t *)(dbg + 0x10u));
    }
    p = put_s(p, " f4c="); p = put_u(p, *(const volatile uint8_t *)(lv + 0xF4Cu));
    p = put_s(p, "\r\n");
    log_append(line);
    /* LV AE as sent to the sensor (docs/mjpeg-video.md "Why still LV tops out at 50/s"): SVR >= 1 = integration over
     * several VDs, the sensor then drops VDs. FEVD+0x18/0x1A SVR/SHR; LVA = *(lv+0xAA4): +0x69B0 gain, +0x69B4 time us,
     * +0x69B8 SVR, +0x69BC SHR, +0x6810 max us, +0x6814..0x681C flicker, +0x6848 / +0x6968 VD us */
    static const uint16_t lva_off[] = { 0x69B0u, 0x69B4u, 0x69B8u, 0x69BCu, 0x6810u, 0x6814u, 0x6818u, 0x681Cu,
                                        0x6848u, 0x6968u };
    uint32_t lva = *(const volatile uint32_t *)(lv + 0xAA4u);
    p = put_s(line, "[MJPEG] lvae svr=");
    if (ram_ptr(fevd)) {
        p = put_u(p, *(const volatile uint16_t *)(fevd + 0x18u));
        p = put_s(p, " shr="); p = put_u(p, *(const volatile uint16_t *)(fevd + 0x1Au));
    }
    if (ram_ptr(lva))
        for (uint32_t i = 0u; i < sizeof lva_off / sizeof lva_off[0]; i++) {
            p = put_s(p, i ? "," : " lva=");
            p = put_u(p, *(const volatile uint32_t *)(lva + lva_off[i]));
        }
    p = put_s(p, " lvcap="); p = put_u(p, g_lv_cap); p = put_s(p, g_cap_lva ? " max=vd" : "");
    p = put_s(p, "\r\n");
    log_append(line);
    /* ColorProcess Ch0 output unit (0x20061000: YWCTL +0x204 bank mode bits 8-9, YWBANK +0x210 start bank bits 4-5,
     * bank addresses +0x240..+0x24C) next to the YCC slots lvbm+0x4C..: which slot the ISP really writes */
    uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvbm = fac ? *(const volatile uint32_t *)(fac + 0x1Cu) : 0u;
    p = put_s(line, "[MJPEG] yw ctl="); p = put_x(p, R(0x20061204u));
    p = put_s(p, " bank="); p = put_x(p, R(0x20061210u));
    for (uint32_t i = 0u; i < 4u; i++) { p = put_s(p, i ? "," : " a="); p = put_x(p, R(0x20061240u + 4u * i)); }
    if (ram_ptr(lvbm))
        for (uint32_t i = 0u; i < 4u; i++) {
            p = put_s(p, i ? "," : " slots="); p = put_x(p, *(const volatile uint32_t *)(lvbm + 0x4Cu + 4u * i));
        }
    p = put_s(p, "\r\n");
    log_append(line);
}

/* --- Camera & LiveView inspection --- */
static uint32_t get_gui_mode(void) {
    uint32_t app = *(const volatile uint32_t *)(FW_GUI_FACTORY + 4u);
    if (!app) return 0u;
    uint32_t mgr = *(const volatile uint32_t *)(app + 0xACu);
    if (!mgr) return 0u;
    return ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr);
}

static int in_liveview(void) {
    uint32_t m = get_gui_mode();
    if (m) return m == 3u;
    return (R(LCD_MAIN + TRG) & 3u) == 3u && R(LCD_MAIN + IDT) == 4u;
}

typedef struct {
    uint32_t y_base;
    uint32_t uv_base;
    uint32_t w;
    uint32_t h;
    uint32_t pitch;
    uint32_t ring_idx;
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
                uint32_t ridx = *(const volatile uint32_t *)FW_LVBM_RING_IDX & 3u;
                /* Recipe types 0/3 (still and magnified LV, +0x440 = 1): ColorProcess Ch0 always writes YCC slot 0 (the
                 * firmware's LCD resize reads it, SetupResizeProcessConfig 0x409C8130; KP: the other slots are never
                 * written). Types 1/2/4/5 (remote LV lv+0x7DB bit 1, movie lv+0x959C, drive modes 0x10..0x17:
                 * CreateRecipeSequence / FUN_409D0760) rotate over the slots: the Ch0 start bank YWBANK 0x20061210 bits 4-5
                 * is the slot of the frame being written or the next; once ColorProcess is idle (0x20060004 bits 0-3
                 * clear) the last finished frame is the one before it. The capture loop waits for that idle. */
                uint32_t fevd = *(const volatile uint32_t *)(lv + 0xA38u);
                uint32_t mode = ram_ptr(fevd) ? *(const volatile uint8_t *)(fevd + 0x20u) : 0u;
                uint32_t rot = *(const volatile uint8_t *)(lv + 0x959Cu) || (*(const volatile uint8_t *)(lv + 0x7DBu) & 2u) ||
                               (mode >= 0x10u && mode <= 0x17u) ||
                               (g_patched_3k_rot && *(const volatile uint8_t *)(lv + 0xF4Cu) == 0u);
                uint32_t slot = rot ? ((R(0x20061210u) >> 4) + 3u) & 3u : 0u;
                (void)ridx;
                uint32_t yb = *(const volatile uint32_t *)(lvbm + 0x4Cu + slot * 4u);
                if (yb >= RAM_BASE && yb < 0x80000000u &&
                    sw >= 160u && sw <= 6096u && sh >= 120u && sh <= 4144u &&
                    sp >= sw && sp <= 8192u && uv_off >= sp * sh) {
                    out->y_base     = yb;
                    out->uv_base    = yb + uv_off;
                    out->w          = sw;
                    out->h          = sh;
                    out->pitch      = sp;
                    out->ring_idx   = ridx;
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
        out->ring_idx   = *(const volatile uint32_t *)FW_LVBM_RING_IDX & 3u;
        out->vsync      = api->ticks_ms();
        out->is_fullres = 0u;
        return 1;
    }
    return 0;
}

/* --- Hardware 1-pass JPEG encode (JpegCodecService::EncodeProcess 0x40508AC4) ---
 * EncodeProcess takes the codec mutex, programs the codec and returns; the listener fires when the frame is done.
 * hw_jpeg_submit / hw_jpeg_wait split the two so the caller works while the codec runs. */
static uint32_t g_enc_to, g_enc_ovf, g_enc_bad;  /* failed encodes: no answer in 250 ms, too big/empty, no SOI */
static uint32_t g_pink;  /* frames whose Y samples are all 0xFF: a buffer the ISP never wrote (KP self-check) */
static uint32_t g_cpw_n, g_cpw_sum, g_cpw_max, g_cpw_to;  /* rotating slots: waits for ColorProcess idle (ms), timeouts */
static uint32_t g_k3_seen, g_k3_chk, g_k3_unk, g_k3_late, g_k3_lag_sum, g_k3_lag_max;  /* 3K timed start: VD timed while the codec ran / by a recent read, skipped (time unknown, VD went by), detection lag ms */

static uint32_t hw_jpeg_submit(const lv_frame_src_t *src, uint32_t out_w, uint32_t out_h, uint8_t *dst) {
    if (!dst || !g_eflg_ok || out_w < 64u || out_h < 64u) return 0u;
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
    uint32_t max_jpg = (g_blk_size && g_blk_size < JPG_MAX_BYTES) ? (g_blk_size - 64u) : JPG_MAX_BYTES;
    g_jcs_cfg[6] = max_jpg;
    g_jcs_cfg[8] = g_jpg_q;
    cfg[0x24u] = 0u;    /* full resolution (no 1/2 downscale) */
    cfg[0x25u] = 0u;
    cfg[0x26u] = 2u;    /* 4:2:0 NV12 */
    cfg[0x27u] = 0u;
    cfg[0x28u] = 2u;    /* eCacheFlush = 2: skip full L1 svc #10 */

    g_jcs_done = 0u;
    g_jcs_len  = 0u;
    ((uint32_t (*)(void *, uint32_t))FW_EFLG_CLEAR)(g_eflg, 1u);
    ((uint32_t (*)(uint32_t, const void *, void *))FW_JCS_ENCODE)(jcs, &g_jcs_listener, g_jcs_cfg);
    return jcs;
}

/* The codec's quality word is IJG quality x 10 (EncodeProcess -> FUN_40508888: Annex K tables scaled, 1000 = all 1;
 * above 1000 the same). The firmware's own size model (JpegCodecPipeService, table at 0x41002E44, Q 950 = 10000)
 * sampled: relative JPEG size per Q. The next Q is the one whose modelled size is the current one x target / got,
 * at most 4x either way, half way there (the model is per scene; 900 used to be our ceiling: frames at 1/3 of target). */
static const uint16_t Q_PTS[10] = { 0, 100, 500, 720, 800, 900, 950, 980, 990, 1000 };
static const uint16_t Q_REL[10] = { 50, 1020, 2730, 3740, 4640, 6740, 10000, 14310, 16440, 19030 };
static uint32_t q_rel(uint32_t q) {
    uint32_t i = 1u;
    if (q >= 1000u) return Q_REL[9];
    while (Q_PTS[i] < q) i++;
    return Q_REL[i - 1] + udiv32((Q_REL[i] - Q_REL[i - 1]) * (q - Q_PTS[i - 1]), Q_PTS[i] - Q_PTS[i - 1]);
}
static uint32_t q_for_rel(uint32_t r) {
    uint32_t i = 1u;
    if (r >= Q_REL[9]) return 1000u;
    if (r <= Q_REL[0]) return 0u;
    while (Q_REL[i] < r) i++;
    return Q_PTS[i - 1] + udiv32((Q_PTS[i] - Q_PTS[i - 1]) * (r - Q_REL[i - 1]), Q_REL[i] - Q_REL[i - 1]);
}
static uint32_t q_next(uint32_t q, uint32_t got, uint32_t target) {
    uint32_t k = udiv32(target, (got >> 6) + 1u);  /* target / got x 64 */
    if (k > 256u) k = 256u;
    if (k < 16u) k = 16u;
    uint32_t want = q_for_rel(udiv32(q_rel(q) * k, 64u));
    want = want < 100u ? 100u : want > 1000u ? 1000u : want;
    return want > q ? q + ((want - q + 1u) >> 1) : q - ((q - want + 1u) >> 1);
}

/* Wait for the frame hw_jpeg_submit started; its JPEG byte count, or 0.
 * Only invalidates the first 32 B cache line here to verify SOI (0xFF 0xD8); the caller runs cache_inv_dma() on the
 * full JPEG payload while the NEXT frame encodes in hardware (zero critical-path cache-sync latency!). */
static uint32_t hw_jpeg_wait(uint32_t jcs, const uint8_t *dst, uint32_t target_bytes) {
    uint32_t ptn = 0u;
    ((uint32_t (*)(void *, uint32_t, uint32_t *, int))FW_EFLG_WAIT_OR)(g_eflg, 1u, &ptn, 250);
    ((void (*)(uint32_t))FW_JCS_FINISH)(jcs);

    if (!g_jcs_done) { g_enc_to++; return 0u; }
    uint32_t n = g_jcs_len;
    if (n == 0u || n > JPG_MAX_BYTES) {
        g_enc_ovf++;
        g_jpg_q = (g_jpg_q > 260u) ? (g_jpg_q - 160u) : 100u;
        return 0u;
    }
    cache_inv_dma((uint32_t)dst, 32u);
    /* Verify SOI marker (0xFF 0xD8) */
    if (n < 4u || dst[0] != 0xFFu || dst[1] != 0xD8u) { g_enc_bad++; return 0u; }

    /* Closed-loop adaptive Q for next frame (zero retries) */
    uint32_t hi = target_bytes + (target_bytes >> 3);
    uint32_t lo = (target_bytes > (target_bytes >> 3)) ? (target_bytes - (target_bytes >> 3)) : 4096u;
    if (n > hi || n < lo) g_jpg_q = q_next(g_jpg_q, n, target_bytes);
    return n;
}

static uint32_t hw_jpeg_encode_crop(const lv_frame_src_t *src, uint32_t out_w, uint32_t out_h,
                                    uint32_t target_bytes) {
    uint32_t jcs = hw_jpeg_submit(src, out_w, out_h, g_jpg_buf[0]);
    uint32_t n = jcs ? hw_jpeg_wait(jcs, g_jpg_buf[0], target_bytes) : 0u;
    if (n) cache_inv_dma((uint32_t)g_jpg_buf[0], n);
    return n;
}

/* --- OSD0 compact HUD --- */
static void osd0_show(void) {
    if (!g_osd_fb) return;
    R(LCD_OSD0 + IDT)      = 0u;
    R(LCD_OSD0 + TISIZE)   = (OSD_H << 16) | OSD_W;
    R(LCD_OSD0 + O_ISIZE0) = (OSD_H << 16) | OSD_W;
    R(LCD_OSD0 + O_HGA0)   = OSD_W * 4u;
    R(LCD_OSD0 + O_SA0)    = (uint32_t)g_osd_fb;
    R(LCD_OSD0 + O_AREN)   = 1u;
    R(LCD_OSD0 + TRG)      = 1u;
}

/* Only while OSD0 still shows our buffer: outside LV the firmware's own screens use OSD0 (KP: black status screen) */
static void osd0_hide(void) {
    if (!g_osd_fb || R(LCD_OSD0 + O_SA0) != (uint32_t)g_osd_fb) return;
    R(LCD_OSD0 + O_AREN) = 0u;
    R(LCD_OSD0 + TRG)    = 1u;
}

static void hud_box(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    if (!g_osd_fb) return;
    for (uint32_t j = y; j < y + h && j < OSD_H; j++)
        for (uint32_t i = x; i < x + w && i < OSD_W; i++)
            g_osd_fb[j * OSD_W + i] = c;
}

static void hud_text(uint32_t x, uint32_t y, const char *s, uint32_t c) {
    if (!g_osd_fb) return;
    for (; *s && x + 8u <= OSD_W; s++, x += 8u) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (uint32_t r = 0u; r < 16u; r++)
            for (uint32_t b = 0u; b < 8u; b++)
                if (g[r] & (0x80u >> b)) g_osd_fb[(y + r) * OSD_W + (x + b)] = c;
    }
}

static void hud_draw(int recording, const lv_frame_src_t *src, uint32_t frames, uint32_t fps_x10,
                     uint32_t mbps_x10, uint32_t avg_enc_ms) {
    if (!g_osd_fb) return;
    if (!in_liveview()) { osd0_hide(); return; }  /* lever left LV mid-clip: never draw over the status screen (KP) */
    const mjpeg_preset_t *pr = &PRESETS[g_preset];
    uint32_t bg  = recording ? 0xD0141450u : 0xB8101010u; /* AABBGGRR */
    uint32_t bdr = recording ? 0xFF3030FFu : 0xFF60C0FFu;
    hud_box(HUD_X, HUD_Y, HUD_W, HUD_H, bg);
    hud_box(HUD_X, HUD_Y, HUD_W, 2u, bdr);
    hud_box(HUD_X, HUD_Y + HUD_H - 2u, HUD_W, 2u, bdr);

    char line[64];
    char *p = put_s(line, recording ? "REC MJPEG [" : "MJPEG [");
    p = put_u(p, g_preset);
    p = put_s(p, "] ");
    p = put_s(p, pr->name);
    hud_text(HUD_X + 10u, HUD_Y + 8u, line, recording ? 0xFF5050FFu : 0xFFFFFFFFu);

    p = line;
    if (recording) {
        p = put_s(p, "F:");
        p = put_u(p, frames);
        p = put_s(p, " ");
        p = put_u(p, udiv32(fps_x10, 10u));
        p = put_s(p, ".");
        p = put_u(p, fps_x10 - udiv32(fps_x10, 10u) * 10u);
        p = put_s(p, "fps ");
        p = put_u(p, udiv32(mbps_x10, 10u));
        p = put_s(p, ".");
        p = put_u(p, mbps_x10 - udiv32(mbps_x10, 10u) * 10u);
        p = put_s(p, "MB/s enc:");
        p = put_u(p, avg_enc_ms);
        p = put_s(p, "ms");
    } else if (src && src->w) {
        p = put_s(p, "SRC:");
        p = put_u(p, src->w);
        p = put_s(p, "x");
        p = put_u(p, src->h);
        p = put_s(p, src->is_fullres ? " RAW=REC GREEN=MODE" : " (LCD) RAW=REC");
    } else {
        p = put_s(p, "RAW=REC  GREEN=NEXT PRESET");
    }
    hud_text(HUD_X + 10u, HUD_Y + 28u, line, 0xFFE0E0E0u);

    if (g_status[0]) {
        hud_text(HUD_X + 10u, HUD_Y + 48u, g_status, 0xFF80FF80u);
    }
    api->dcache_clean(g_osd_fb + HUD_Y * OSD_W, HUD_H * OSD_W * 4u);
    osd0_show();
}

/* --- Log helper (appends line to C:\KPHB\MJPEG.LOG) --- */
static void log_append(const char *msg) {
    uint32_t h = 0u;
    if (api->file_open("C:\\KPHB\\MJPEG.LOG", KPHB_O_APPEND, &h) ||
        api->file_open("C:\\KPHB\\MJPEG.LOG", KPHB_O_CREATE, &h)) {
        api->file_write(h, msg, str_len(msg));
        api->file_close(h);
    }
    api->printf("%s", msg);
}

/* --- Standard RIFF/AVI (MJPG) header builder (4096 bytes) --- */
/* n intervals in dt ms -> fps * 1000 (no 64-bit division in this freestanding build) */
static uint32_t fps_x1000(uint32_t n, uint32_t dt_ms) {
    if (!dt_ms) return 0u;
    uint32_t q = udiv32(n * 1000u, dt_ms);
    return q * 1000u + udiv32((n * 1000u - q * dt_ms) * 1000u, dt_ms);
}

static char *put_fps(char *p, uint32_t fx1000) {
    uint32_t c = udiv32(fx1000 + 5u, 10u); /* hundredths */
    p = put_u(p, udiv32(c, 100u));
    p = put_s(p, ".");
    c -= udiv32(c, 100u) * 100u;
    if (c < 10u) p = put_s(p, "0");
    return put_u(p, c);
}

/* Display aspect of the clip (vprp dwFrameAspectRatio), set at REC START; 0 = square pixels */
static uint32_t g_dar_x, g_dar_y;

static uint32_t gcd32(uint32_t a, uint32_t b) {
    while (b) { uint32_t r = a - udiv32(a, b) * b; a = b; b = r; }
    return a;
}

/* Still LV shows the whole 3:2 sensor area in any source size, so a w x h crop of a sw x sh source is
 * (w * 3 * sh) : (h * 2 * sw) on screen (2000x800 -> 3:2). Movie LV: unknown, left square. */
static void set_clip_aspect(const lv_frame_src_t *src, uint32_t w, uint32_t h) {
    g_dar_x = g_dar_y = 0u;
    if (!src->still || !src->is_fullres) return;
    uint32_t x = w * 3u * src->h, y = h * 2u * src->w, g = gcd32(x, y);
    if (!g) return;
    x = udiv32(x, g); y = udiv32(y, g);
    while (x > 0xFFFFu || y > 0xFFFFu) { x >>= 1; y >>= 1; }  /* approximate a ratio that does not reduce */
    if (x && y) { g_dar_x = x; g_dar_y = y; }
}

/* fps_x1000: playback rate (dwRate / dwScale = fps_x1000 / 1000) */
static void build_avi_header(uint8_t *hdr, uint32_t w, uint32_t h, uint32_t fps_x1000,
                             uint32_t total_frames, uint32_t max_frame_bytes,
                             uint32_t movi_data_bytes, uint32_t idx1_bytes) {
    mem_zero(hdr, AVI_HDR_SIZE);
    if (fps_x1000 < 1000u) fps_x1000 = 24000u;
    uint32_t us_per_frame = udiv32(1000000000u, fps_x1000);
    uint32_t max_bps = udiv32(max_frame_bytes, 1000u) * fps_x1000;
    /* File layout:
     *   [0x000..0x00B] RIFF <riff_sz> "AVI "
     *   [0x00C..0x0FF] LIST <hdrl_sz> "hdrl" (avih + strl[strh + strf])
     *   [0x100..0xFF3] JUNK <junk_sz> ...
     *   [0xFF4..0xFFF] LIST <movi_sz> "movi"  -> frame chunks start at 0x1000!
     *   [0x1000..    ] "00dc" chunks (movi_data_bytes)
     *   [end         ] "idx1" <idx1_bytes> ...
     */
    uint32_t movi_list_sz = 4u + movi_data_bytes;
    uint32_t riff_sz = (AVI_HDR_SIZE - 8u) + movi_data_bytes + (idx1_bytes ? (8u + idx1_bytes) : 0u);

    /* RIFF header */
    put_4cc(hdr + 0x00u, 'R', 'I', 'F', 'F');
    put_le32(hdr + 0x04u, riff_sz);
    put_4cc(hdr + 0x08u, 'A', 'V', 'I', ' ');

    /* LIST hdrl (0x0C .. 0x11F)
     * avih: 8 + 56 = 64 B (0x18..0x57)
     * LIST strl: 12 + strh(64) + strf(48) + vprp(76) = 200 B (0x58..0x11F)
     * hdrl total after LIST+size: 4 + 64 + 200 = 268 B (0x14..0x11F) */
    put_4cc(hdr + 0x0Cu, 'L', 'I', 'S', 'T');
    put_le32(hdr + 0x10u, 268u);
    put_4cc(hdr + 0x14u, 'h', 'd', 'r', 'l');

    /* avih (0x18, 56 bytes payload) */
    put_4cc(hdr + 0x18u, 'a', 'v', 'i', 'h');
    put_le32(hdr + 0x1Cu, 56u);
    put_le32(hdr + 0x20u, us_per_frame);
    put_le32(hdr + 0x24u, max_bps);
    put_le32(hdr + 0x28u, 0u);
    put_le32(hdr + 0x2Cu, 0x00000010u); /* AVIF_HASINDEX */
    put_le32(hdr + 0x30u, total_frames);
    put_le32(hdr + 0x34u, 0u);
    put_le32(hdr + 0x38u, 1u);          /* dwStreams = 1 (video) */
    put_le32(hdr + 0x3Cu, max_frame_bytes);
    put_le32(hdr + 0x40u, w);
    put_le32(hdr + 0x44u, h);

    /* LIST strl (0x58, size = 4 + 64 + 48 + 76 = 192) */
    put_4cc(hdr + 0x58u, 'L', 'I', 'S', 'T');
    put_le32(hdr + 0x5Cu, 192u);
    put_4cc(hdr + 0x60u, 's', 't', 'r', 'l');

    /* strh (0x64, 56 bytes payload) */
    put_4cc(hdr + 0x64u, 's', 't', 'r', 'h');
    put_le32(hdr + 0x68u, 56u);
    put_4cc(hdr + 0x6Cu, 'v', 'i', 'd', 's');
    put_4cc(hdr + 0x70u, 'M', 'J', 'P', 'G');
    put_le32(hdr + 0x74u, 0u);
    put_le32(hdr + 0x78u, 0u);
    put_le32(hdr + 0x7Cu, 0u);
    put_le32(hdr + 0x80u, 1000u);       /* dwScale */
    put_le32(hdr + 0x84u, fps_x1000);   /* dwRate */
    put_le32(hdr + 0x88u, 0u);
    put_le32(hdr + 0x8Cu, total_frames);
    put_le32(hdr + 0x90u, max_frame_bytes);
    put_le32(hdr + 0x94u, 0xFFFFFFFFu); /* default quality */
    put_le32(hdr + 0x98u, 0u);
    put_le16(hdr + 0x9Cu, 0u);
    put_le16(hdr + 0x9Eu, 0u);
    put_le16(hdr + 0xA0u, (uint16_t)w);
    put_le16(hdr + 0xA2u, (uint16_t)h);

    /* strf (0xA4, 40 bytes BITMAPINFOHEADER) */
    put_4cc(hdr + 0xA4u, 's', 't', 'r', 'f');
    put_le32(hdr + 0xA8u, 40u);
    put_le32(hdr + 0xACu, 40u);         /* biSize */
    put_le32(hdr + 0xB0u, w);
    put_le32(hdr + 0xB4u, h);
    put_le16(hdr + 0xB8u, 1u);          /* biPlanes */
    put_le16(hdr + 0xBAu, 24u);         /* biBitCount */
    put_4cc(hdr + 0xBCu, 'M', 'J', 'P', 'G');
    put_le32(hdr + 0xC0u, w * h * 3u);  /* biSizeImage */

    /* vprp (0xD4, OpenDML video properties, 68 B payload): the display aspect, read by ffmpeg/VLC and Studio */
    {
        uint32_t ax = g_dar_x, ay = g_dar_y, g = gcd32(w, h);
        if (!ax || !ay) { ax = g ? udiv32(w, g) : w; ay = g ? udiv32(h, g) : h; }
        while (ax > 0xFFFFu || ay > 0xFFFFu) { ax >>= 1; ay >>= 1; }
        put_4cc(hdr + 0xD4u, 'v', 'p', 'r', 'p');
        put_le32(hdr + 0xD8u, 68u);
        put_le32(hdr + 0xE4u, udiv32(fps_x1000 + 500u, 1000u)); /* dwVerticalRefreshRate (format/standard 0: unknown) */
        put_le32(hdr + 0xE8u, w);                               /* dwHTotalInT */
        put_le32(hdr + 0xECu, h);                               /* dwVTotalInLines */
        put_le32(hdr + 0xF0u, (ax << 16) | ay);                 /* dwFrameAspectRatio: x in the high word */
        put_le32(hdr + 0xF4u, w);                               /* dwFrameWidthInPixels */
        put_le32(hdr + 0xF8u, h);                               /* dwFrameHeightInLines */
        put_le32(hdr + 0xFCu, 1u);                              /* nbFieldPerFrame */
        put_le32(hdr + 0x100u, h);                              /* field: CompressedBMHeight, Width, ValidBMHeight, Width */
        put_le32(hdr + 0x104u, w);
        put_le32(hdr + 0x108u, h);
        put_le32(hdr + 0x10Cu, w);                              /* offsets 0x110..0x11F stay 0 */
    }

    /* JUNK chunk from 0x120 to 0xFF3 -> payload = 0xFF4 - 0x128 */
    put_4cc(hdr + 0x120u, 'J', 'U', 'N', 'K');
    put_le32(hdr + 0x124u, 0x0FF4u - 0x0128u);

    /* LIST movi header at 0xFF4..0xFFF */
    put_4cc(hdr + 0xFF4u, 'L', 'I', 'S', 'T');
    put_le32(hdr + 0xFF8u, movi_list_sz);
    put_4cc(hdr + 0xFFCu, 'm', 'o', 'v', 'i');
}

static void next_avi_path(char *dst) {
    api->file_mkdir("C:\\KPHB\\MJPEG");
    for (uint32_t seq = 1u; seq < 9999u; seq++) {
        char *p = put_s(dst, "C:\\KPHB\\MJPEG\\MJP_");
        p = put_u4(p, seq);
        put_s(p, ".AVI");
        uint32_t h = 0u;
        if (!api->file_open(dst, KPHB_O_RDONLY, &h)) return;
        api->file_close(h);
    }
    put_s(dst, "C:\\KPHB\\MJPEG\\MJP_9999.AVI");
}

/* --- Built-in Hardware JPEG & SD Write Benchmark --- */
static void run_hw_benchmark(void) {
    static const struct { uint16_t w, h, kb; } CASES[] = {
        {  640u,  368u,  38u },
        {  848u,  480u,  55u },
        {  960u,  544u,  75u },
        { 1280u,  720u, 110u },
        { 1920u,  800u, 180u },
        { 1920u, 1088u, 220u },
        { 2000u, 1120u, 320u },
        { 2560u, 1088u, 360u },
        { 2992u, 1680u, 480u },
        { 2992u, 2000u, 560u },
    };
    lv_frame_src_t src;
    if (!get_lv_frame_src(&src)) {
        put_s(g_status, "BENCH: enter Live View first");
        return;
    }

    char line[160];
    char *p = put_s(line, "[MJPEG BENCH] src=");
    p = put_u(p, src.w); p = put_s(p, "x"); p = put_u(p, src.h);
    p = put_s(p, " pitch="); p = put_u(p, src.pitch);
    p = put_s(p, src.is_fullres ? " (ColorProcess)\r\n" : " (LCD_MAIN)\r\n");
    log_append(line);

    uint32_t best_w = 0u, best_h = 0u, best_ms10 = 0u;
    for (uint32_t c = 0u; c < sizeof(CASES) / sizeof(CASES[0]); c++) {
        if (CASES[c].w > src.w || CASES[c].h > src.h) continue;
        g_jpg_q = ((uint32_t)CASES[c].w * (uint32_t)CASES[c].h >= 4000000u) ? 820u : 900u;
        uint32_t t0 = api->ticks_ms();
        uint32_t ok = 0u, bytes_sum = 0u;
        for (uint32_t i = 0u; i < 6u; i++) {
            uint32_t n = hw_jpeg_encode_crop(&src, CASES[c].w, CASES[c].h, (uint32_t)CASES[c].kb * 1024u);
            if (n) { ok++; bytes_sum += n; }
        }
        uint32_t dt = api->ticks_ms() - t0;
        if (!ok) continue;
        uint32_t ms10 = udiv32(dt * 10u, ok);
        uint32_t avg_kb = udiv32(bytes_sum, ok * 1024u);
        uint32_t max_fps = dt ? udiv32(ok * 1000u, dt) : 999u;
        best_w = CASES[c].w; best_h = CASES[c].h; best_ms10 = ms10;

        p = put_s(line, "  JPEG ");
        p = put_u(p, CASES[c].w); p = put_s(p, "x"); p = put_u(p, CASES[c].h);
        p = put_s(p, ": ");
        p = put_u(p, udiv32(ms10, 10u)); p = put_s(p, "."); p = put_u(p, ms10 - udiv32(ms10, 10u) * 10u);
        p = put_s(p, " ms/f (max "); p = put_u(p, max_fps);
        p = put_s(p, " fps), "); p = put_u(p, avg_kb); p = put_s(p, " KB\r\n");
        log_append(line);
    }

    /* Sequential SD write benchmark: 8 MiB in 512 KiB chunks */
    api->file_mkdir("C:\\KPHB\\MJPEG");
    const char *tmp = "C:\\KPHB\\MJPEG\\BENCH.TMP";
    api->file_delete(tmp);
    uint32_t h = 0u, sd_mbps_x10 = 0u, max_stall = 0u;
    if (g_wbuf && api->file_open(tmp, KPHB_O_CREATE, &h)) {
        uint32_t chunk = 512u * 1024u;
        uint32_t total = 0u;
        uint32_t t0 = api->ticks_ms();
        for (uint32_t i = 0u; i < 16u; i++) {
            uint32_t ct0 = api->ticks_ms();
            if (!api->file_write(h, g_wbuf, chunk)) break;
            uint32_t cdt = api->ticks_ms() - ct0;
            if (cdt > max_stall) max_stall = cdt;
            total += chunk;
        }
        api->file_close(h);
        uint32_t dt = api->ticks_ms() - t0;
        api->file_delete(tmp);
        if (dt > 0u) sd_mbps_x10 = udiv32(udiv32(total, 1024u) * 10u, dt); /* KB/ms ~= MB/s */
        p = put_s(line, "  SD write: ");
        p = put_u(p, udiv32(sd_mbps_x10, 10u)); p = put_s(p, ".");
        p = put_u(p, sd_mbps_x10 - udiv32(sd_mbps_x10, 10u) * 10u);
        p = put_s(p, " MB/s ("); p = put_u(p, udiv32(total, 1024u * 1024u));
        p = put_s(p, " MB in "); p = put_u(p, dt);
        p = put_s(p, " ms, max stall "); p = put_u(p, max_stall); p = put_s(p, " ms)\r\n");
        log_append(line);
    }

    p = put_s(g_status, "BENCH ");
    p = put_u(p, best_w); p = put_s(p, "x"); p = put_u(p, best_h);
    p = put_s(p, " "); p = put_u(p, udiv32(best_ms10, 10u)); p = put_s(p, "ms SD:");
    p = put_u(p, udiv32(sd_mbps_x10, 10u)); p = put_s(p, ".");
    p = put_u(p, sd_mbps_x10 - udiv32(sd_mbps_x10, 10u) * 10u);
    put_s(p, "MB/s");
}

#define POOL_MARGIN (64u * 1024u * 1024u)  /* IMAGE pool left free by a burst (a still capture takes ~57 MB) */
#define BURST_MIN   (8u * 1024u * 1024u)

/* IMAGE pool (api->alloc's): free bytes in total and the largest free block */
static void pool_info(uint32_t *free_total, uint32_t *largest) {
    *free_total = *largest = 0u;
    uint32_t mgr = ((uint32_t (*)(void))FW_GET_MEMPOOL)();
    if (mgr) ((int (*)(uint32_t, int, uint32_t *, uint32_t *))FW_MEMPOOL_REF)(mgr, 0, free_total, largest);
}

/* --- Card writer task fed by a ring of large blocks: capture never waits for the card --- */
#define RING_BLKS      8u              /* power of 2 (32 MiB / 8 = 4 MiB blocks: 7 blocks cushion while 1 writes) */
#define WR_CHUNK_BYTES (1u << 20)      /* 1 MiB chunks (>= fw 0x40a28514 1 MiB fast L2-way-clean threshold) */
#define WR_STACK       0x2000u
#define WR_PRI         15              /* above the GUI (16), so a busy GUI does not starve the card */
#define CAP_PRI        10              /* recording loop: it sleeps in the codec and frame waits */

typedef struct { uint32_t tskatr, exinf, task, itskpri, stksz, stk; } t_ctsk_t;

static uint8_t *g_ring;                /* RING_BLKS blocks of g_blk_size bytes */
static volatile uint32_t g_blk_len[RING_BLKS];
static volatile uint32_t g_ring_head, g_ring_tail;  /* blocks handed to the writer / written by it */
static volatile uint32_t g_wr_fh, g_wr_run, g_wr_err, g_wr_alive, g_wr_max_ms;
static int   g_wr_tid;
static void *g_wr_stk;

static void writer_task(uint32_t exinf) {
    (void)exinf;
    while (g_wr_run || g_ring_tail != g_ring_head) {
        if (g_ring_tail == g_ring_head) { api->sleep_ms(2u); continue; }
        __asm__ volatile("dmb" : : : "memory");
        uint32_t i = g_ring_tail & (RING_BLKS - 1u);
        if (!g_wr_err) {
            const uint8_t *base = g_ring + i * g_blk_size;
            uint32_t rem = g_blk_len[i], off = 0u;
            uint32_t t0 = api->ticks_ms();
            /* Slice into [1 MiB, 2 MiB) writes: every full-block write stays >= 1 MiB (fw 0x40a28514 uses 8-way PL310
             * clean instead of IRQ-disabled per-line range clean), while yielding 1 ms between slices so SD DMA never
             * saturates the DDR bus across multiple 3K frame periods. */
            while (rem > 0u && !g_wr_err) {
                uint32_t n = (rem >= 2u * WR_CHUNK_BYTES) ? WR_CHUNK_BYTES : rem;
                if (!api->file_write(g_wr_fh, base + off, n)) g_wr_err = 1u;
                off += n;
                rem -= n;
                if (rem > 0u && g_wr_run) api->sleep_ms(1u);
            }
            uint32_t dt = api->ticks_ms() - t0;
            if (dt > g_wr_max_ms) g_wr_max_ms = dt;
        }
        __asm__ volatile("dmb" : : : "memory");
        g_ring_tail++;
    }
    g_wr_alive = 0u;
    ((void (*)(void))FW_EXT_TSK)();
}

static int writer_start(uint32_t fh) {
    g_wr_stk = api->alloc(WR_STACK);
    if (!g_wr_stk) return 0;
    g_ring_head = g_ring_tail = 0u;
    g_wr_fh = fh; g_wr_err = 0u; g_wr_max_ms = 0u; g_wr_run = 1u; g_wr_alive = 1u;
    static t_ctsk_t c;
    c.tskatr  = 2u;  /* TA_ACT */
    c.exinf   = 0u;
    c.task    = (uint32_t)writer_task;
    c.itskpri = WR_PRI;
    c.stksz   = WR_STACK;
    c.stk     = (uint32_t)g_wr_stk;
    g_wr_tid = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&c);
    if (g_wr_tid > 0) return 1;
    api->free(g_wr_stk);
    g_wr_stk = (void *)0;
    g_wr_alive = 0u;
    return 0;
}

/* Let the writer drain the ring, then delete its task. */
static void writer_stop(void) {
    g_wr_run = 0u;
    while (g_wr_alive) api->sleep_ms(5u);
    api->sleep_ms(2u);  /* it is in ext_tsk by now; let it go dormant */
    if (((int (*)(int))FW_DEL_TSK)(g_wr_tid) == 0) api->free(g_wr_stk);  /* else leak it, never free a live stack */
    g_wr_stk = (void *)0;
    g_wr_tid = 0;
}

static void ring_submit(uint32_t len) {
    g_blk_len[g_ring_head & (RING_BLKS - 1u)] = len;
    __asm__ volatile("dmb" : : : "memory");
    g_ring_head++;
}

/* Clip being recorded: movi chunks go into the ring block at cur (0 = all blocks with the writer) */
typedef struct {
    uint8_t *cur;
    uint32_t pos, movi_bytes, frames, max_frame, t_first, t_last, dropped;
    uint32_t burst;  /* 1: one block (g_ring, g_blk_size) filled in RAM, no writer; full = stop */
} rec_t;
static rec_t g_rec;

/* Append one JPEG (captured at t_cap ms) as a 00dc chunk. 0 = the clip is full, stop. */
static int store_frame(const uint8_t *jpg, uint32_t n, uint32_t t_cap) {
    rec_t *r = &g_rec;
    uint32_t pad = n & 1u, chunk = 8u + n + pad;
    if (r->frames >= MAX_FRAMES ||
        AVI_HDR_SIZE + r->movi_bytes + chunk + (r->frames + 1u) * 16u + 8u >= MAX_AVI_BYTES) return 0;
    if (r->cur && r->pos + chunk > g_blk_size) {  /* hand the full block to the writer */
        if (r->burst) return 0;
        ring_submit(r->pos);
        r->cur = (uint8_t *)0;
    }
    if (!r->cur) {
        if (g_ring_head - g_ring_tail >= RING_BLKS) { r->dropped++; return 1; }
        r->cur = g_ring + (g_ring_head & (RING_BLKS - 1u)) * g_blk_size;
        r->pos = 0u;
    }
    /* idx1 entry: offset from the "movi" FourCC at 0xFFC, so the first chunk is at +4 */
    g_idx_off[r->frames] = 4u + r->movi_bytes;
    g_idx_len[r->frames] = n;
    uint8_t *d = r->cur + r->pos;
    put_4cc(d, '0', '0', 'd', 'c');
    put_le32(d + 4u, n);
    mem_copy(d + 8u, jpg, n);
    if (pad) d[8u + n] = 0u;
    r->pos        += chunk;
    r->movi_bytes += chunk;
    if (n > r->max_frame) r->max_frame = n;
    if (!r->frames) r->t_first = t_cap;
    r->t_last = t_cap;
    r->frames++;
    return 1;
}

/* Five Y words (centre, quadrant centres) all 0xFFFFFFFF = an unwritten LV buffer; lines invalidated first */
static int y_unwritten(const lv_frame_src_t *s) {
    static const uint8_t fx[5] = { 2, 1, 3, 1, 3 }, fy[5] = { 2, 1, 1, 3, 3 };  /* quarters of w and h */
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t a = (s->y_base + (s->h * fy[i] >> 2) * s->pitch + (s->w * fx[i] >> 2)) & ~3u;
        cache_inv_dma(a, 4u);
        if (*(const volatile uint32_t *)a != 0xFFFFFFFFu) return 0;
    }
    return 1;
}

/* --- Main MJPEG AVI recording session --- */
static void record_avi_session(void) {
    const mjpeg_preset_t *pr = &PRESETS[g_preset];
    lv_frame_src_t src;
    if (!get_lv_frame_src(&src)) {
        put_s(g_status, "ERR: no LV frame buffer");
        return;
    }

    uint32_t out_w = (pr->out_w <= src.w ? pr->out_w : src.w) & ~15u;
    uint32_t out_h = (pr->out_h <= src.h ? pr->out_h : src.h) & ~15u;
    if (out_w < 64u || out_h < 64u) {
        put_s(g_status, "ERR: invalid dimensions");
        return;
    }
    uint32_t target_bytes = udiv32((uint32_t)pr->target_kb * 1024u * g_quality_pct, 100u);
    if (target_bytes < 16384u) target_bytes = 16384u;
    if (target_bytes > JPG_MAX_BYTES - 32768u) target_bytes = JPG_MAX_BYTES - 32768u;

    uint32_t burst = (pr->is_slowmo && g_burst_s) ? 1u : 0u;
    uint32_t pool_free0 = 0u, pool_big0 = 0u;
    pool_info(&pool_free0, &pool_big0);
    g_ring = (uint8_t *)0;
    if (burst) {
        /* One RAM block for burst_s seconds at the preset's rate with 50% size headroom, at most the pool's
         * largest free block minus POOL_MARGIN (left for the camera's own shots) */
        uint32_t want = g_burst_s * udiv32(pr->cap_fps_x10, 10u) * (target_bytes + (target_bytes >> 1) + 16u);
        uint32_t room = pool_big0 > POOL_MARGIN ? pool_big0 - POOL_MARGIN : 0u;  /* free >= largest: >= margin stays */
        if (want > room) want = room;
        want &= ~0xFFFFu;
        if (want >= BURST_MIN) g_ring = (uint8_t *)api->alloc(want);
        g_blk_size = want;
        if (!g_ring) {
            char *p = put_s(g_status, "BURST: no RAM, pool max ");
            p = put_u(p, pool_big0 >> 20);
            put_s(p, " MB");
            return;
        }
    } else {
        uint32_t min_bs = (out_w * out_h >= 4000000u) ? JPG_MAX_BYTES : (1u << 20);
        uint32_t bs = udiv32(g_ring_mb << 20, RING_BLKS);
        if (bs < min_bs) bs = min_bs;
        for (; !g_ring && bs >= min_bs; bs >>= 1) {
            g_ring = (uint8_t *)api->alloc(bs * RING_BLKS);
            g_blk_size = bs;
        }
        if (!g_ring) {
            put_s(g_status, "ERR: no RAM for the ring");
            return;
        }
    }

    char path[48];
    next_avi_path(path);
    uint32_t fh = 0u;
    if (!api->file_open(path, KPHB_O_CREATE, &fh)) {
        api->free(g_ring);
        put_s(g_status, "ERR: cannot create AVI");
        return;
    }

    /* Target rate until the clip ends; then the measured one (slow-mo: slowmo_out_fps unless 0) */
    uint32_t play_x1000 = (uint32_t)pr->play_fps * 1000u;

    /* Write placeholder 4096-byte RIFF/AVI header */
    set_clip_aspect(&src, out_w, out_h);
    build_avi_header(g_avi_hdr, out_w, out_h, play_x1000, 0u, target_bytes, 0u, 0u);
    g_ring_head = g_ring_tail = 0u;
    g_wr_err = 0u;
    g_wr_max_ms = 0u;
    if (!api->file_write(fh, g_avi_hdr, AVI_HDR_SIZE) || (!burst && !writer_start(fh))) {
        api->file_close(fh);
        api->free(g_ring);
        put_s(g_status, "ERR: AVI header / writer task");
        return;
    }

    g_jpg_q = (out_w * out_h >= 4000000u) ? 820u : 900u;
    rec_t *r = &g_rec;
    mem_zero(r, sizeof(*r));
    r->cur = g_ring;
    r->burst = burst;
    g_enc_to = g_enc_ovf = g_enc_bad = g_pink = 0u;
    g_cpw_n = g_cpw_sum = g_cpw_max = g_cpw_to = 0u;
    g_k3_seen = g_k3_chk = g_k3_unk = g_k3_late = g_k3_lag_sum = g_k3_lag_max = 0u;
    uint32_t missed = 0u;               /* sensor frames that came and went between two encodes */
    uint32_t enc_n = 0u, enc_ms_sum = 0u, enc_max = 0u, sub_ms_sum = 0u, ci_ms_sum = 0u;
    uint32_t pend_n = 0u, pend_t = 0u;  /* encoded frame waiting to be stored (in g_jpg_buf[pend_k]) */
    uint32_t pend_v = 0u, dups = 0u;     /* its VD; 3K: copies written for VDs no encode caught (constant frame rate) */
    uint32_t k = 0u, pend_k = 0u;
    uint32_t last_vsync = 0xFFFFFFFFu;
    const uint32_t full0 = src.is_fullres;  /* the source kind the clip started on */
    /* 3K (mode 0x24, 1-slot still LV): ColorProcess writes slot 0 line by line through almost the whole frame (24p:
     * ~40 of 41.7 ms), so it is never idle; timed start at VD + (last row read) x (row time) - 8 ms keeps the codec
     * behind the write and done before the next frame's write reaches it. When 4-slot rotating 3K (3k_rot=1, src.rot=1)
     * is active, k3_d = 0 and the codec starts immediately on the completed slot (YWBANK - 1) & 3! */
    /* t_chk: last ms the counter read unchanged; t_vd_us: the VD time used, us since t_start */
    uint32_t k3_d = 0u, k3_per_us = 0u, k3_have = 0u, t_vd_us = 0u, t_chk = 0u, seen_v = 0xFFFFFFFFu, seen_t = 0u;
    if (pr->use_debug_lv && src.still && !src.rot) {
        uint32_t hd = g_ssd19_slot ? g_sync19_custom.hd : 758u, vd = g_ssd19_slot ? g_sync19_custom.vd : 6348u;
        k3_per_us = udiv32(hd * vd * 200u, 14423u);  /* frame period: hd x vd / 72.115 MHz */
        uint32_t rows = (((src.h - out_h) >> 1) & ~1u) + out_h;
        uint32_t ms = udiv32(rows * 2u * hd, 72115u);  /* time to write the last row read: rows x 2 XHS x hd / 72.115 MHz */
        k3_d = ms > 20u ? ms - 8u : 12u;
        if (k3_d > 40u) k3_d = 40u;
        char line[96], *q = put_s(line, "[MJPEG] 3K timed start: VD + ");
        q = put_u(q, k3_d); q = put_s(q, " ms (rows "); q = put_u(q, rows); q = put_s(q, ", hd "); q = put_u(q, hd);
        put_s(q, ")\r\n");
        log_append(line);
    }
    uint32_t t_start = api->ticks_ms();
    t_chk = t_start;
    uint32_t t_hud = t_start;
    uint32_t t_lv = t_start;
    uint32_t raw_was_down = 1u; /* wait for RAW release before allowing RAW stop */
    short pri0 = 20;
    ((int (*)(int, short *))FW_GET_PRI)(0, &pri0);
    ((int (*)(int, int))FW_CHG_PRI)(0, CAP_PRI);

    {
        uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvbm = fac ? *(const volatile uint32_t *)(fac + 0x1Cu) : 0u;
        const volatile uint32_t *sl = (const volatile uint32_t *)(lvbm + 0x4Cu);
        if (lvbm) api->printf("[MJPEG] buf 0x%08x+%u, LV slots 0x%08x 0x%08x 0x%08x 0x%08x (+%u)\n",
                              (uint32_t)g_ring, burst ? g_blk_size : g_blk_size * RING_BLKS, sl[0], sl[1], sl[2], sl[3],
                              src.uv_base - src.y_base + src.pitch * (src.h >> 1));
    }
    put_s(g_status, path + 14); /* "MJP_NNNN.AVI" */
    hud_draw(1, &src, 0u, 0u, 0u, 0u);
    api->printf("[MJPEG] REC START %s %ux%u (src %ux%u rot %u) preset=%u (%s) target=%uKB %s=%ux%uKB pool free=%u max=%u\n",
                path, out_w, out_h, src.w, src.h, src.rot, g_preset, pr->name, target_bytes >> 10, burst ? "burst" : "ring",
                burst ? 1u : RING_BLKS, g_blk_size >> 10, pool_free0, pool_big0);

    const char *why = "app";            /* why the clip ended (log) */
    while (!api->stop_requested()) {
        if (g_wr_err) { why = "card"; break; }
        /* Stop on fresh RAW press, on the shutter button, or when live view ends */
        uint32_t raw_down = api->key_is_down(KPHB_KEY_RAW);
        if (!raw_down) raw_was_down = 0u;
        else if (!raw_was_down && (r->frames || pend_n)) { why = "raw"; break; }
        if (api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR)) { why = "shutter"; break; }
        uint32_t now0 = api->ticks_ms();
        if (now0 - t_lv >= 50u) {
            if (!in_liveview()) { why = "lv"; break; }
            t_lv = now0;
        }
        if (burst && r->frames && now0 - r->t_first >= g_burst_s * 1000u) { why = "time"; break; }

        /* KP: after the lever ends LV the source falls back to the LCD plane, whose "vsync" is the ms tick; at prio 10
         * that encoded junk at ~500 fps and starved the GUI until the burst was full */
        if (!get_lv_frame_src(&src) || src.is_fullres != full0 || src.w < out_w || src.h < out_h) { why = "src"; break; }
        if (src.vsync == last_vsync) {  /* a ring index change is a recipe handout, not a frame */
            if (src.is_fullres) {
                if (lv_wait_vsync(last_vsync, &t_chk) && k3_d) {
                    uint32_t vnow = lv_vsync();
                    if (vnow != last_vsync) { seen_v = vnow; seen_t = api->ticks_ms(); }
                }
            } else {
                t_chk = api->ticks_ms();
                api->sleep_ms(1);
            }
            continue;
        }
        if (src.is_fullres && last_vsync != 0xFFFFFFFFu) {
            uint32_t d = (src.vsync - last_vsync) & 0xFFFFu;
            if (d > 1u && d < 0x8000u) missed += d - 1u;  /* a backward step is a counter reset, not 65k frames */
        }
        uint32_t first = last_vsync == 0xFFFFFFFFu, dv = (src.vsync - last_vsync) & 0xFFFFu;
        last_vsync = src.vsync;
        if (k3_d) {
            uint32_t now = api->ticks_ms();
            uint32_t now_us = (now - t_start) * 1000u, lo_us = (t_chk - t_start) * 1000u;
            if (seen_v == src.vsync && dv == 1u) { t_vd_us = (seen_t - t_start) * 1000u; g_k3_seen++; } /* exact ISR or watch */
            else if (k3_have || (!first && now - t_chk <= 8u)) {
                uint32_t pred = k3_have ? t_vd_us + dv * k3_per_us : now_us;
                t_vd_us = pred < lo_us ? lo_us : (pred > now_us ? now_us : pred);
                g_k3_chk++;
            } else { seen_v = 0xFFFFFFFFu; g_k3_unk++; continue; }              /* first VD, time unknown: next one */
            k3_have = 1u;
            seen_v = 0xFFFFFFFFu;
            uint32_t lag = (now_us > t_vd_us) ? udiv32(now_us - t_vd_us, 1000u) : 0u;
            g_k3_lag_sum += lag; if (lag > g_k3_lag_max) g_k3_lag_max = lag;
            uint32_t tgt_ms = t_start + udiv32(t_vd_us + k3_d * 1000u + 500u, 1000u);
            while ((int32_t)(tgt_ms - api->ticks_ms()) > 0) {
                uint32_t dms = tgt_ms - api->ticks_ms();
                api->sleep_ms(dms > 10u ? 10u : dms);
            }
            if (!get_lv_frame_src(&src) || src.is_fullres != full0 || src.w < out_w || src.h < out_h) { why = "src"; break; }
            if (src.vsync != last_vsync) { g_k3_late++; continue; }             /* a VD went by meanwhile: too late */
        } else if (src.is_fullres) {  /* wait (bounded) for ColorProcess idle: rotating slots then take the slot before the bank;
            * still LV's only slot 0 is rewritten every frame, and encoding from the VD on tore the frame where the codec
            * overtook ColorProcess (KP MJP_0048: seam at 48% height). After idle the codec (~7 ms) stays ahead of the next write. */
            uint32_t tw = api->ticks_ms(), lim = src.rot ? 12u : 40u;
            while ((R(0x20060004u) & 0xFu) && api->ticks_ms() - tw < lim) {
                if (!src.rot || pr->use_debug_lv) api->sleep_ms(1);
            }
            uint32_t dw = api->ticks_ms() - tw;
            g_cpw_n++; g_cpw_sum += dw; if (dw > g_cpw_max) g_cpw_max = dw;
            if (R(0x20060004u) & 0xFu) g_cpw_to++;
            if (!get_lv_frame_src(&src) || src.is_fullres != full0 || src.w < out_w || src.h < out_h) { why = "src"; break; }
        }
        if (src.is_fullres && (enc_n < 8u || !(enc_n & 63u)) && y_unwritten(&src)) g_pink++;

        uint32_t te0 = api->ticks_ms();
        uint32_t jcs = hw_jpeg_submit(&src, out_w, out_h, g_jpg_buf[k]);
        sub_ms_sum += api->ticks_ms() - te0;  /* codec mutex wait + setup */

        /* While the codec runs in HW: invalidate & store the previous frame (0 ms critical-path cache sync!) and HUD */
        int full = 0;
        if (pend_n) {
            uint32_t tci = api->ticks_ms();
            cache_inv_dma((uint32_t)g_jpg_buf[pend_k], pend_n);
            ci_ms_sum += api->ticks_ms() - tci;
            full = !store_frame(g_jpg_buf[pend_k], pend_n, pend_t);
            /* 3K: the VDs between that frame and this one got no encode (stalls up to ~85 ms on the KP); an empty
             * 00dc chunk per VD (AVI's "repeat the last frame") keeps the clip at the sensor's constant 23.976. Full
             * copies (KP 9e65c5b) filled the card writer: 474 copies, 323 frames dropped. */
            uint32_t gap = k3_d ? ((last_vsync - pend_v - 1u) & 0xFFFFu) : 0u;
            for (uint32_t i = 0u; i < gap && i < 24u && !full; i++, dups++) full = !store_frame(g_jpg_buf[pend_k], 0u, pend_t);
            pend_n = 0u;
        }
        uint32_t now = api->ticks_ms();
        if (now - t_hud >= 500u) {
            uint32_t dt = (now > t_start) ? (now - t_start) : 1u;
            if (pr->cap_fps_x10 >= 1000u || pr->use_debug_lv) {  /* 100+ fps & 3K: LV AE integrating over N frames (SVR) divides the rate */
                uint32_t lvs = lv_service(), fe = ram_ptr(lvs) ? *(const volatile uint32_t *)(lvs + 0xA38u) : 0u;
                uint32_t svr = ram_ptr(fe) ? *(const volatile uint16_t *)(fe + 0x18u) : 0u;
                char *q = put_s(g_status, path + 14);
                if (svr && svr < 10u) { q = put_s(q, "  AE "); q = put_u(q, svr + 1u); put_s(q, " frames: more light/lv_cap=1"); }
            }
            hud_draw(1, &src, r->frames, udiv32(r->frames * 10000u, dt),
                     udiv32(udiv32(r->movi_bytes, 1024u) * 10u, dt), enc_n ? udiv32(enc_ms_sum, enc_n) : 0u);
            t_hud = now;
        }

        if (k3_d && jcs) {  /* check VD edge right before blocking on g_eflg (zero sleep_ms(1) polling jitter!) */
            uint32_t v = lv_vsync();
            if (v == last_vsync) t_chk = api->ticks_ms();
            else if (seen_v == 0xFFFFFFFFu) { seen_v = v; seen_t = api->ticks_ms(); }
        }
        uint32_t jlen = jcs ? hw_jpeg_wait(jcs, g_jpg_buf[k], target_bytes) : 0u;
        if (k3_d && lv_vsync() == last_vsync) t_chk = api->ticks_ms();
        uint32_t te = api->ticks_ms() - te0;
        enc_n++;
        enc_ms_sum += te;
        if (te > enc_max) enc_max = te;
        if (jlen) {
            pend_n = jlen; pend_t = te0; pend_k = k; pend_v = last_vsync;
            k ^= 1u;
        }
        if (full) { why = "full"; break; }
        if (g_max_frames && r->frames + (pend_n ? 1u : 0u) >= g_max_frames) { why = "max"; break; }
    }
    if (pend_n) {
        cache_inv_dma((uint32_t)g_jpg_buf[pend_k], pend_n);
        if (!store_frame(g_jpg_buf[pend_k], pend_n, pend_t)) why = "full";
    }
    uint32_t frames = r->frames, movi_bytes = r->movi_bytes, max_frame_sz = r->max_frame;
    uint32_t t_first = r->t_first, t_last = r->t_last, dropped = r->dropped;

    ((int (*)(int, int))FW_CHG_PRI)(0, pri0);
    if (burst) {
        /* RAM -> card in 4 MB pieces, with the progress on the HUD */
        for (uint32_t off = 0u; off < r->pos && !g_wr_err;) {
            uint32_t n = r->pos - off;
            if (n > (4u << 20)) n = 4u << 20;
            char *p = put_s(g_status, "BURST -> card ");
            p = put_u(p, udiv32(udiv32(off, 1024u) * 100u, udiv32(r->pos, 1024u) + 1u));
            put_s(p, "%");
            hud_draw(1, &src, frames, 0u, 0u, 0u);
            uint32_t t0 = api->ticks_ms();
            if (!api->file_write(fh, g_ring + off, n)) g_wr_err = 1u;
            if (api->ticks_ms() - t0 > g_wr_max_ms) g_wr_max_ms = api->ticks_ms() - t0;
            off += n;
        }
    } else {
        /* Hand over the last block and wait for the card */
        if (r->cur && r->pos) ring_submit(r->pos);
        put_s(g_status, "Writing...");
        hud_draw(1, &src, frames, 0u, 0u, 0u);
        writer_stop();
    }
    api->free(g_ring);
    g_ring = (uint8_t *)0;
    g_blk_size = 0u;
    uint32_t pool_free1 = 0u, pool_big1 = 0u;
    pool_info(&pool_free1, &pool_big1);
    {
        char m[96];
        char *q = put_s(m, "[MJPEG] buffer freed: pool free ");
        q = put_u(q, pool_free0); q = put_s(q, " -> "); q = put_u(q, pool_free1);
        q = put_s(q, " (max "); q = put_u(q, pool_big1); put_s(q, ")\r\n");
        log_append(m);
    }

    /* Append idx1 chunk (16 bytes per frame) */
    uint32_t idx1_bytes = frames * 16u;
    if (frames > 0u) {
        uint8_t idx_hdr[8];
        put_4cc(idx_hdr, 'i', 'd', 'x', '1');
        put_le32(idx_hdr + 4u, idx1_bytes);
        api->file_write(fh, idx_hdr, 8u);
        uint32_t ipos = 0u;
        for (uint32_t i = 0u; i < frames; i++) {
            if (ipos + 16u > WRITE_BUF_SIZE) {
                api->file_write(fh, g_wbuf, ipos);
                ipos = 0u;
            }
            put_4cc(g_wbuf + ipos + 0u, '0', '0', 'd', 'c');
            put_le32(g_wbuf + ipos + 4u, 0x00000010u); /* AVIIF_KEYFRAME */
            put_le32(g_wbuf + ipos + 8u, g_idx_off[i]);
            put_le32(g_wbuf + ipos + 12u, g_idx_len[i]);
            ipos += 16u;
        }
        if (ipos > 0u) api->file_write(fh, g_wbuf, ipos);
    }

    /* Finalize RIFF/AVI header at offset 0 */
    uint32_t cap_ms = (frames >= 2u && t_last != t_first) ? t_last - t_first : 1u;  /* capture span, not the card flush */
    uint32_t cap_x1000 = (frames >= 2u) ? fps_x1000(frames - 1u, t_last - t_first) : 0u;
    if (cap_x1000 >= 1000u && !(pr->is_slowmo && g_slowmo_fps)) play_x1000 = cap_x1000;
    else if (pr->is_slowmo && g_slowmo_fps) play_x1000 = g_slowmo_fps * 1000u;
    build_avi_header(g_avi_hdr, out_w, out_h, play_x1000, frames, max_frame_sz, movi_bytes, idx1_bytes);
    api->file_seek(fh, 0, KPHB_SEEK_SET);
    api->file_write(fh, g_avi_hdr, AVI_HDR_SIZE);
    api->file_close(fh);

    uint32_t mbps_x10 = udiv32(udiv32(movi_bytes, 1024u) * 10u, cap_ms);
    uint32_t avg_enc = enc_n ? udiv32(enc_ms_sum, enc_n) : 0u;

    char line[336];  /* the SAVED line reaches ~300 with the ci= and k3= fields */
    char *p = put_s(line, "[MJPEG] SAVED ");
    p = put_s(p, path);
    p = put_s(p, " "); p = put_u(p, out_w); p = put_s(p, "x"); p = put_u(p, out_h);
    p = put_s(p, " f="); p = put_u(p, frames);
    p = put_s(p, " cap="); p = put_fps(p, cap_x1000);
    p = put_s(p, "fps play="); p = put_fps(p, play_x1000);
    p = put_s(p, "fps "); p = put_u(p, udiv32(mbps_x10, 10u)); p = put_s(p, ".");
    p = put_u(p, mbps_x10 - udiv32(mbps_x10, 10u) * 10u);
    p = put_s(p, "MB/s enc="); p = put_u(p, avg_enc);
    p = put_s(p, "ms max="); p = put_u(p, enc_max);
    p = put_s(p, " sub="); p = put_u(p, enc_n ? udiv32(sub_ms_sum, enc_n) : 0u);
    p = put_s(p, " ci="); p = put_u(p, enc_n ? udiv32(ci_ms_sum, enc_n) : 0u);
    p = put_s(p, " fail="); p = put_u(p, g_enc_to); p = put_s(p, "/"); p = put_u(p, g_enc_ovf);
    p = put_s(p, "/"); p = put_u(p, g_enc_bad);
    p = put_s(p, " pink="); p = put_u(p, g_pink);
    if (g_cpw_n) {  /* rotating slots: ColorProcess idle wait avg/max ms and timeouts */
        p = put_s(p, " cpw="); p = put_u(p, udiv32(g_cpw_sum, g_cpw_n)); p = put_s(p, "/"); p = put_u(p, g_cpw_max);
        p = put_s(p, "/to"); p = put_u(p, g_cpw_to);
    }
    if (g_k3_seen + g_k3_chk + g_k3_unk) {  /* 3K timed start: VDs timed (codec watch / recent read), skipped, lag */
        p = put_s(p, " k3="); p = put_u(p, g_k3_seen); p = put_s(p, "/"); p = put_u(p, g_k3_chk);
        p = put_s(p, "/unk"); p = put_u(p, g_k3_unk); p = put_s(p, "/late"); p = put_u(p, g_k3_late);
        p = put_s(p, "/lag"); p = put_u(p, udiv32(g_k3_lag_sum, g_k3_seen + g_k3_chk + 1u)); p = put_s(p, ":"); p = put_u(p, g_k3_lag_max);
        p = put_s(p, " dup="); p = put_u(p, dups);
    }
    p = put_s(p, " drop="); p = put_u(p, dropped);
    p = put_s(p, " miss="); p = put_u(p, missed);
    p = put_s(p, burst ? " burst" : " blk="); if (!burst) p = put_u(p, g_ring_head);
    p = put_s(p, " wmax="); p = put_u(p, g_wr_max_ms);
    p = put_s(p, "ms stop="); p = put_s(p, why);
    p = put_s(p, g_wr_err ? " WRITE ERROR\r\n" : "\r\n");
    log_append(line);

    p = put_s(g_status, "OK ");
    p = put_s(p, path + 14);
    p = put_s(p, " "); p = put_u(p, frames); p = put_s(p, "f ");
    p = put_fps(p, cap_x1000);
    put_s(p, "fps");

    /* Wait for RAW release before returning to idle */
    while (api->key_is_down(KPHB_KEY_RAW) && !api->stop_requested()) api->sleep_ms(20);
}

/* --- Load optional C:\KPHB\MJPEG.INI --- */
static void load_config(void) {
    static char buf[512];
    uint32_t h = 0u, sz = 0u;
    if (!api->file_open("C:\\KPHB\\MJPEG.INI", KPHB_O_RDONLY, &h)) return;
    if (!api->file_size(h, &sz) || sz == 0u || sz >= sizeof(buf)) { api->file_close(h); return; }
    if (!api->file_read(h, buf, sz)) sz = 0u;
    api->file_close(h);
    buf[sz] = 0;

    for (char *p = buf; *p;) {
        char *end = p;
        while (*end && *end != '\n' && *end != '\r') end++;
        char save = *end;
        *end = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            char *eq = p;
            while (*eq && *eq != '=') eq++;
            if (*eq == '=') {
                *eq = 0;
                char *val = eq + 1;
                if (str_eq(p, "preset")) {
                    if (str_eq(val, "bench")) g_preset = PRESET_BENCH;
                    else {
                        uint32_t v = parse_u32(val);
                        if (v < N_PRESETS) g_preset = v;
                    }
                } else if (str_eq(p, "quality_pct")) {
                    uint32_t v = parse_u32(val);
                    if (v >= 50u && v <= 150u) g_quality_pct = v;
                } else if (str_eq(p, "slowmo_out_fps")) {
                    uint32_t v = parse_u32(val);
                    if (v == 0u || v == 24u || v == 25u || v == 30u) g_slowmo_fps = v;
                } else if (str_eq(p, "max_frames")) {
                    g_max_frames = parse_u32(val);
                } else if (str_eq(p, "burst_s")) {
                    uint32_t v = parse_u32(val);
                    if (v <= 60u) g_burst_s = v;
                } else if (str_eq(p, "lv_cap")) {
                    uint32_t v = parse_u32(val);
                    if (v <= 1u) g_lv_cap = v;
                } else if (str_eq(p, "ring_mb")) {
                    uint32_t v = parse_u32(val);
                    if (v >= 8u && v <= 256u) g_ring_mb = v;
                } else if (str_eq(p, "3k_mode")) {
                    if (str_eq(val, "stock")) g_3k_mode = 1u;
                    else {
                        uint32_t v = parse_u32(val);
                        if (v == 0u || v == 15u || v == 22u || v == 24u || v == 30u) g_3k_mode = v;
                    }
                } else if (str_eq(p, "3k_hd")) {
                    uint32_t v = parse_u32(val);
                    if (v == 0u || (v >= 450u && v <= 1620u)) g_3k_hd = v;
                } else if (str_eq(p, "3k_vd")) {
                    uint32_t v = parse_u32(val);
                    if (v == 0u || (v >= 4060u && v <= 9000u)) g_3k_vd = v;
                } else if (str_eq(p, "3k_rot")) {
                    g_3k_rot = parse_u32(val) ? 1u : 0u;
                } else if (str_eq(p, "override_sensor")) {
                    g_override_sens = parse_u32(val) ? 1u : 0u;
                }
            }
        }
        p = save ? end + 1 : end;
    }
}

void app_main(const kphb_api_t *a) {
    api = a;
    g_status[0] = 0;
    load_config();
    init_rw_alias();

    /* Allocate DMA & staging buffers from Pool 0 */
    g_jpg_raw = (uint8_t *)api->alloc(2u * JPG_MAX_BYTES + 64u);
    g_wbuf    = (uint8_t *)api->alloc(WRITE_BUF_SIZE);
    g_idx_off = (uint32_t *)api->alloc(MAX_FRAMES * 4u);
    g_idx_len = (uint32_t *)api->alloc(MAX_FRAMES * 4u);
    g_osd_fb  = (uint32_t *)api->alloc(OSD_W * OSD_H * 4u);
    if (!g_jpg_raw || !g_wbuf || !g_idx_off || !g_idx_len || !g_osd_fb) {
        api->printf("[MJPEG] Pool 0 alloc failed\n");
        goto cleanup;
    }
    g_jpg_buf[0] = (uint8_t *)(((uint32_t)g_jpg_raw + 63u) & ~63u);
    g_jpg_buf[1] = g_jpg_buf[0] + JPG_MAX_BYTES;
    cache_sync_range((uint32_t)g_jpg_buf[0], 2u * JPG_MAX_BYTES);
    mem_zero(g_osd_fb, OSD_W * OSD_H * 4u);

    mem_zero(g_eflg, sizeof(g_eflg));
    g_eflg[2] = (uint32_t)"KphbMjp";
    if (((int (*)(void *, uint32_t))FW_EFLG_CREATE)(g_eflg, 0u) > 0) g_eflg_ok = 1;

    apply_preset_sensor_mode(g_preset);
    api->printf("[MJPEG] started preset=%u (%s) q=%u%% slowmo=%u max_f=%u sens_ovr=%u\n",
                g_preset, PRESETS[g_preset].name, g_quality_pct, g_slowmo_fps, g_max_frames, g_override_sens);

    int osd_on = 0;
    uint32_t green_was = 0u, raw_was = 0u, sensor_pending = 0u;
    uint32_t last_hud = 0u;

    uint32_t lv_since = 0u;   /* ticks of LV entry, 0 = not in LV, 1 = diag done */
    uint32_t diag_t0 = 0u, diag_v0 = 0u;  /* vsync sample 1.5 s after LV entry; the diag line 1 s later */
    while (!api->stop_requested()) {
        int lv = in_liveview();
        debug_lv_keep();
        if (!lv) {
            lv_since = 0u;
            g_cap_lva = 0u;  /* SetupAeConfig rewrites the max at the next LV entry */
            if (osd_on) { osd0_hide(); osd_on = 0; }
            /* Allow GREEN alone on status screen to cycle preset before entering LV */
            if (sensor_pending) {   /* a preset picked in LV: the sensor switch waits for LV to end */
                apply_preset_sensor_mode(g_preset);
                sensor_pending = 0u;
            }
            lvbm_restore_if_idle();
            uint32_t g_down = api->key_is_down(KPHB_KEY_GREEN) && !api->key_is_down(KPHB_KEY_INFO);
            if (g_down && !green_was) {
                g_preset = (g_preset + 1u) % N_PRESETS;
                apply_preset_sensor_mode(g_preset);
                api->printf("[MJPEG] preset -> %u (%s)\n", g_preset, PRESETS[g_preset].name);
            }
            green_was = g_down;
            raw_was = api->key_is_down(KPHB_KEY_RAW);
            api->sleep_ms(50);
            continue;
        }

        lv_cap_apply();  /* per LV pass: the LV factory call(s) and a compare once applied */
        if (!lv_since) { lv_since = api->ticks_ms() | 2u; diag_t0 = 0u; }
        else if (lv_since != 1u) {
            uint32_t now_d = api->ticks_ms();
            if (!diag_t0 && now_d - lv_since >= 1500u) { diag_t0 = now_d | 1u; diag_v0 = lv_vsync(); }
            else if (diag_t0 && now_d - diag_t0 >= 1000u) { sensor_diag(diag_t0, diag_v0); lv_since = 1u; }
        }

        lv_frame_src_t src;
        int has_src = get_lv_frame_src(&src);

        uint32_t g_down = api->key_is_down(KPHB_KEY_GREEN) && !api->key_is_down(KPHB_KEY_INFO);
        if (g_down && !green_was) {
            g_preset = (g_preset + 1u) % N_PRESETS;
            sensor_pending = 1u;   /* never retime the sensor under a running LV (it stalled the app in QEMU) */
            api->printf("[MJPEG] preset -> %u (%s)\n", g_preset, PRESETS[g_preset].name);
            put_s(g_status, "Re-enter LV for sensor mode");
            hud_draw(0, has_src ? &src : (lv_frame_src_t *)0, 0u, 0u, 0u, 0u);
            osd_on = 1;
            last_hud = api->ticks_ms();
        }
        green_was = g_down;

        uint32_t r_down = api->key_is_down(KPHB_KEY_RAW) && !api->key_is_down(KPHB_KEY_GREEN);
        if (r_down && !raw_was) {
            if (g_preset == PRESET_BENCH) {
                put_s(g_status, "Running HW Bench...");
                hud_draw(1, has_src ? &src : (lv_frame_src_t *)0, 0u, 0u, 0u, 0u);
                run_hw_benchmark();
            } else if (debug_lv_not_active()) {  /* no clip that only crops the stock frame (KP: a "3K" of 2000x800) */
                put_s(g_status, DEBUG_LV_HINT);
                api->printf("[MJPEG] REC refused: sensor mode %u, preset %u needs %u: leave LV and enter it again\n",
                            sensor_mode_now(), g_preset, (uint32_t)PRESETS[g_preset].sensor_mode);
            } else {
                record_avi_session();
            }
            get_lv_frame_src(&src);
            hud_draw(0, &src, 0u, 0u, 0u, 0u);
            osd_on = 1;
            last_hud = api->ticks_ms();
        }
        raw_was = r_down;

        uint32_t now = api->ticks_ms();
        if (!osd_on || (now - last_hud >= 500u)) {
            if (debug_lv_not_active()) put_s(g_status, DEBUG_LV_HINT);
            else if (str_eq(g_status, DEBUG_LV_HINT)) g_status[0] = 0;
            hud_draw(0, has_src ? &src : (lv_frame_src_t *)0, 0u, 0u, 0u, 0u);
            osd_on = 1;
            last_hud = now;
        }
        api->sleep_ms(20);
    }

cleanup:
    osd0_hide();
    lv_cap_restore();
    restore_sensor_mode();
    if (g_osd_fb)  api->free(g_osd_fb);
    if (g_idx_len) api->free(g_idx_len);
    if (g_idx_off) api->free(g_idx_off);
    if (g_wbuf)    api->free(g_wbuf);
    if (g_jpg_raw) api->free(g_jpg_raw);
    api->printf("[MJPEG] stopped\n");
}
