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
 *   - GREEN (alone, also on the status screen): list of presets and quality; the choice goes into MJPEG.INI
 *     (re-enter LV for a new sensor drive mode)
 *   - RAW / Fx1:     start / stop MJPEG AVI recording (or run HW Bench)
 *
 * Optional C:\KPHB\MJPEG.INI:
 *   preset=0..12           (or preset=bench)
 *   quality_pct=50..150    (scales target KB/frame, default 100)
 *   slowmo_out_fps=0|24|30 (AVI playback fps for slow-mo presets 6..9; default 24)
 *   max_frames=N           (auto-stop after N encoded frames; 0 = manual stop)
 *   override_sensor=1|0    (apply preset sensor drive mode on next LV entry; default 1)
 *   burst_s=0..60          (slow-mo presets 6..9: record N s into RAM, then write the AVI; 0 = stream; default 3)
 *   prerec_s=0..30         (pre-record, every preset: RAW arms a loop in RAM, the next RAW writes the last N s; default 0)
 *   prerec_go=0|1          (with prerec_s: that RAW goes on recording after the N s, one more RAW ends the clip; default 0)
 *   motion=0..9            (with prerec_s: a movement ends the clip after a third of the N s, so it shows what came before
 *                           too, and the next one is armed; 1..9 = sensitivity as in MOTION.INI, 0 = off, default)
 *   ring_mb=8..256         (RAM between the capture and the card writer task, 4 blocks; default 32)
 *   lv_cap=0|1             (LV AE exposure of at most one frame, so dim light does not divide the rate; default 1)
 *   sound=0|1              (48 kHz stereo sound from the camera's microphone, except in slow motion; default 1)
 *   3k_mode=0|stock|15|22|24|30 (3K sync 0x19 tier: 0=preset default, stock=untouched, 15=AE-fixed 758x6348,
 *                                22=stock XHS 758x4240, 24=708x4248 Cinema, 30=540x4456 HS)
 *   3k_hd=450..1620        (optional custom XHS clocks for 3K sync 0x19; 0=from 3k_mode)
 *   3k_vd=4060..9000       (optional custom VD XHS ticks for 3K sync 0x19; 0=from 3k_mode)
 *   3k_rot=0|1             (3K 4-slot rotating Ch0 via CreateRecipeSequence type 2; 0=1-slot RAM-only default,
 *                           1=4-slot rotating, no timed start)
 */
#include <stdint.h>
#include "kphb_api.h"
#include "font8x16.h"

/* --- Firmware 1.31 verified addresses --- */
#define FW_LV_FACTORY        0x4054C470u  /* LiveViewServiceFactory* (): +0x14 LVState*, +0x18 LVService* */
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

/* AudioService record side (docs/mjpeg-video.md "Sound") */
#define FW_AUDIO_GET         0x408D63D8u  /* holder; AudioService* at +4 */
#define FW_AU_REC_CLEAR      0x406E4708u  /* (svc): empty the record queue */
#define FW_AU_REC_QUEUE      0x406E4700u  /* (svc, desc *): append a buffer to it */
#define FW_AU_REC_START      0x406E4720u  /* (svc): only from idle (svc+0x3E == 1) */
#define FW_AU_REC_STOP       0x406E4750u  /* (svc): idle once the buffer being filled is full */
#define FW_AU_REC_IDLE       0x406E5434u  /* (svc): what the service itself does last: input off, state 1 */
#define FW_AU_MON_START      0x406E478Cu  /* (svc): the movie standby's level meter; only from idle */
#define FW_AU_MON_STOP       0x406E47BCu  /* (svc) */
#define FW_AU_REC_LEVEL      0x406E3C04u  /* (svc, level) */
#define FW_SETTINGS          0x4070A264u  /* settings object */
#define FW_SET_REC_LEVEL     0x40712D30u  /* (settings): the movie menu's sound level, 0 = off */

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
#define AUD_CHUNK_MAX   0x7000u               /* PCM bytes per frame at most: 149 ms, under cache_inv_dma's 32 KB step */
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
static uint16_t *g_idx_aud = (uint16_t *)0;  /* PCM bytes of the 01wb chunk right before frame i (one more: after the last) */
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
static uint32_t g_prerec_s      = 0u;     /* > 0: loop in RAM, the stop writes the last N s */
static uint32_t g_prerec_go     = 0u;     /* 1: RAW writes them and goes on recording, not with motion */
static uint32_t g_motion        = 0u;     /* pre-record: sensitivity 1..9, a movement triggers the clip */
static uint32_t g_sound         = 1u;     /* 48 kHz stereo sound track, not in slow motion */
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
/* --- LV exposure cap (lv_cap=0 turns it off, docs/mjpeg-video.md "Exposure cap") ---
 * The LV AE (FUN_409ACD64 and the other program functions) integrates over at most *(LVA+0x6974) sensor frames:
 * SetupAeConfig 0x4069BA28 writes 6 for drive mode 6 and 0x18..0x24 (still LV, 3K), 2 for 0x10/0x11, 4 for 0x12/0x13
 * and 1 for the movie modes 1..5. Over 1 the sensor delivers every 2nd..6th frame in dim light (KP: 100 Hz -> 50/s).
 * The app uses the movie modes' 1. RAM only; SetupAeConfig rewrites it at every LV entry, so leaving LV needs no
 * restore (and the LV factory must not be called outside LV: it crashed QEMU later in rel_mpl). */
#define LVA_MAX_VD 0x6974u
static uint32_t g_lv_cap = 1u;              /* MJPEG.INI lv_cap=0|1 */
static uint32_t g_cap_lva, g_cap_lva_orig;  /* the LVA patched and its old limit */

static uint32_t lv_ae(void) {
    uint32_t lv = lv_service(), lva = ram_ptr(lv) ? *(const volatile uint32_t *)(lv + 0xAA4u) : 0u;
    return ram_ptr(lva) ? lva : 0u;
}

static void lv_cap_apply(void) {
    if (!g_lv_cap || !g_override_sens || g_preset == PRESET_BENCH) return;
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

static void sensor_diag(uint32_t t0, uint32_t v0) {
    uint32_t lv = lv_service(), ssd = sync_driver();
    if (!ram_ptr(lv) || !ssd) return;
    uint32_t fevd = *(const volatile uint32_t *)(lv + 0xA38u);
    uint32_t hd, vd;
    uint32_t dt = api->ticks_ms() - t0, dv = (*(const volatile uint16_t *)(lv + 0x7E8u) - v0) & 0xFFFFu;
    char line[224], *p = line;
    p = put_s(p, "[MJPEG] sensor mode="); p = put_u(p, *(const volatile uint32_t *)(fevd + 0x20u));
    p = put_s(p, " sync="); p = put_u(p, *(const volatile uint8_t *)(ssd + 0x80u));
    if (sg_timing(&hd, &vd)) {
        p = put_s(p, " hd="); p = put_u(p, hd);
        p = put_s(p, " vd="); p = put_u(p, vd);
    }
    p = put_s(p, " hs="); p = put_u(p, *(const volatile uint16_t *)(ssd + 0x94u));
    p = put_s(p, " kind="); p = put_u(p, *(const volatile uint8_t *)(lv + 0x7DBu));
    p = put_s(p, " zoom="); p = put_u(p, *(const volatile uint16_t *)(lv + 0x94B8u));
    p = put_s(p, " vd/s*10="); p = put_u(p, dt && dv < 0x8000u ? udiv32(dv * 10000u, dt) : 0u);  /* 0: counter restarted */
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
     * +0x69B8 SVR, +0x69BC SHR, +0x6810 max us, +0x6814..0x681C flicker, +0x6848 / +0x6968 VD us; last: max frames */
    static const uint16_t lva_off[] = { 0x69B0u, 0x69B4u, 0x69B8u, 0x69BCu, 0x6810u, 0x6814u, 0x6818u, 0x681Cu,
                                        0x6848u, 0x6968u, LVA_MAX_VD };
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
    p = put_s(p, " lvcap="); p = put_u(p, g_lv_cap); p = put_s(p, g_cap_lva ? " max=1vd" : "");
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
 * EncodeProcess takes the codec mutex, programs the codec and returns; the listener fires when the frame is done.
 * hw_jpeg_submit / hw_jpeg_wait split the two so the caller works while the codec runs. */
static uint32_t g_enc_to, g_enc_ovf, g_enc_bad;  /* failed encodes: no answer in 250 ms, too big/empty, no SOI */
static uint32_t g_pink;  /* frames whose Y samples are all 0xFF: a buffer the ISP never wrote (KP self-check) */
static uint32_t g_cpw_n, g_cpw_sum, g_cpw_max, g_cpw_to;  /* waits for a finished slot (ms), timeouts */
static uint32_t g_k3_seen, g_k3_chk, g_k3_unk, g_k3_late, g_k3_lag_sum, g_k3_lag_max;  /* timed start: VD timed while the codec ran / by a recent read, skipped (time unknown, VD went by), detection lag ms */
static uint32_t g_aud_on;  /* the clip being recorded has a sound track */
static uint32_t g_vd_rst;  /* LV frame drops: the LV task missed a VSYNC and restarted the counter */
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
    uint32_t max_jpg = (g_blk_size && g_blk_size < JPG_MAX_BYTES) ? (g_blk_size - 4096u - (g_aud_on ? AUD_CHUNK_MAX : 0u)) : JPG_MAX_BYTES;  /* + chunk headers, MAX_GAP, sound */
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

static void hud_text(uint32_t x, uint32_t y, const char *s, uint32_t c, uint32_t sc) {  /* sc: 1 = 8x16, 2 = 16x32 */
    if (!g_osd_fb) return;
    for (; *s && x + 8u * sc <= OSD_W; s++, x += 8u * sc) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32u || ch > 126u) ch = '?';
        const unsigned char *g = g_font8x16[ch - 32u];
        for (uint32_t r = 0u; r < 16u; r++)
            for (uint32_t b = 0u; b < 8u; b++)
                if (g[r] & (0x80u >> b)) hud_box(x + b * sc, y + r * sc, sc, sc, c);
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
    hud_text(HUD_X + 10u, HUD_Y + 8u, line, recording ? 0xFF5050FFu : 0xFFFFFFFFu, 1u);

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
        p = put_s(p, src->is_fullres ? " RAW=REC GREEN=LIST" : " (LCD) RAW=REC");
    } else {
        p = put_s(p, "RAW=REC  GREEN=PRESET LIST");
    }
    hud_text(HUD_X + 10u, HUD_Y + 28u, line, 0xFFE0E0E0u, 1u);

    if (g_status[0]) {
        hud_text(HUD_X + 10u, HUD_Y + 48u, g_status, 0xFF80FF80u, 1u);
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
                             uint32_t movi_data_bytes, uint32_t idx1_bytes, int sound, uint32_t snd_bytes) {
    mem_zero(hdr, AVI_HDR_SIZE);
    if (fps_x1000 < 1000u) fps_x1000 = 24000u;
    uint32_t us_per_frame = udiv32(1000000000u, fps_x1000);
    uint32_t max_bps = udiv32(max_frame_bytes, 1000u) * fps_x1000 + (sound ? 192000u : 0u);
    /* File layout:
     *   [0x000..0x00B] RIFF <riff_sz> "AVI "
     *   [0x00C..0x11F] LIST <hdrl_sz> "hdrl" (avih + strl[strh + strf + vprp]), with sound to 0x183 (+ strl[strh + strf])
     *   [       0xFF3] JUNK <junk_sz> ...
     *   [0xFF4..0xFFF] LIST <movi_sz> "movi"  -> frame chunks start at 0x1000!
     *   [0x1000..    ] "00dc" and "01wb" chunks (movi_data_bytes)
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
    put_le32(hdr + 0x10u, sound ? 368u : 268u);
    put_4cc(hdr + 0x14u, 'h', 'd', 'r', 'l');

    /* avih (0x18, 56 bytes payload) */
    put_4cc(hdr + 0x18u, 'a', 'v', 'i', 'h');
    put_le32(hdr + 0x1Cu, 56u);
    put_le32(hdr + 0x20u, us_per_frame);
    put_le32(hdr + 0x24u, max_bps);
    put_le32(hdr + 0x28u, 0u);
    put_le32(hdr + 0x2Cu, sound ? 0x00000110u : 0x00000010u); /* AVIF_HASINDEX (| AVIF_ISINTERLEAVED) */
    put_le32(hdr + 0x30u, total_frames);
    put_le32(hdr + 0x34u, 0u);
    put_le32(hdr + 0x38u, sound ? 2u : 1u); /* dwStreams */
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

    uint8_t *j = hdr + 0x120u;
    if (sound) {  /* LIST strl: strh (56 B) + strf (PCMWAVEFORMAT, 16 B) */
        put_4cc(j, 'L', 'I', 'S', 'T');
        put_le32(j + 0x04u, 92u);
        put_4cc(j + 0x08u, 's', 't', 'r', 'l');
        put_4cc(j + 0x0Cu, 's', 't', 'r', 'h');
        put_le32(j + 0x10u, 56u);
        put_4cc(j + 0x14u, 'a', 'u', 'd', 's');
        put_le32(j + 0x28u, 1u);                 /* dwScale */
        put_le32(j + 0x2Cu, 48000u);             /* dwRate */
        put_le32(j + 0x34u, snd_bytes >> 2);     /* dwLength */
        put_le32(j + 0x38u, AUD_CHUNK_MAX);      /* dwSuggestedBufferSize */
        put_le32(j + 0x3Cu, 0xFFFFFFFFu);
        put_le32(j + 0x40u, 4u);                 /* dwSampleSize */
        put_4cc(j + 0x4Cu, 's', 't', 'r', 'f');
        put_le32(j + 0x50u, 16u);
        put_le16(j + 0x54u, 1u);                 /* WAVE_FORMAT_PCM */
        put_le16(j + 0x56u, 2u);
        put_le32(j + 0x58u, 48000u);
        put_le32(j + 0x5Cu, 192000u);
        put_le16(j + 0x60u, 4u);
        put_le16(j + 0x62u, 16u);
        j += 0x64u;
    }

    /* JUNK chunk up to 0xFF3 */
    put_4cc(j, 'J', 'U', 'N', 'K');
    put_le32(j + 4u, (uint32_t)(hdr + 0x0FF4u - (j + 8u)));

    /* LIST movi header at 0xFF4..0xFFF */
    put_4cc(hdr + 0xFF4u, 'L', 'I', 'S', 'T');
    put_le32(hdr + 0xFF8u, movi_list_sz);
    put_4cc(hdr + 0xFFCu, 'm', 'o', 'v', 'i');
}

static int next_avi_path(char *dst) {  /* 0 = all 9999 names are taken */
    api->file_mkdir("C:\\KPHB\\MJPEG");
    for (uint32_t seq = 1u; seq <= 9999u; seq++) {
        char *p = put_s(dst, "C:\\KPHB\\MJPEG\\MJP_");
        p = put_u4(p, seq);
        put_s(p, ".AVI");
        uint32_t h = 0u;
        if (!api->file_open(dst, KPHB_O_RDONLY, &h)) return 1;
        api->file_close(h);
    }
    return 0;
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
/* Recording loop: above LiveViewSvc (9), which busy-polls ColorProcess for up to a whole frame when it is late
 * (FUN_40671D60; KP: encodes of 17 + 41 ms at 24p). So this loop must never spin: every wait sleeps. */
#define CAP_PRI        8

typedef struct { uint32_t tskatr, exinf, task, itskpri, stksz, stk; } t_ctsk_t;

static uint8_t *g_ring;                /* RING_BLKS blocks of g_blk_size bytes */
static volatile uint32_t g_blk_len[RING_BLKS];
static volatile uint32_t g_ring_head, g_ring_tail;  /* blocks handed to the writer / written by it */
static volatile uint32_t g_wr_fh, g_wr_run, g_wr_err, g_wr_alive, g_wr_max_ms;
static volatile uint32_t g_wr_done;    /* movi bytes on the card */
static int   g_wr_tid;
static void *g_wr_stk;

/* Pre-record that goes on: the RAM block stays one ring of bytes. The writer empties it from the oldest byte while the
 * recording loop, whose priority is higher, fills it behind the newest. sub and done count movi bytes, so full and empty differ. */
#define GO_NONE 0xFFFFFFFFu
static uint32_t g_go;                                      /* the writer task works on that ring */
static volatile uint32_t g_go_sub, g_go_rd, g_go_wrap;     /* bytes put in; the next one to write; where the lap ends, if it did */

/* Writes one piece; 0 = nothing to do now */
static int go_write(void) {
    uint32_t n = g_go_sub - g_wr_done;
    __asm__ volatile("dmb" : : : "memory");
    uint32_t end = g_go_wrap, rd = g_go_rd;
    if (!n || g_wr_err) return 0;
    if (rd == end) {
        g_go_rd = 0u;       /* in this order: go_room takes rd < pos for "no lap end" */
        __asm__ volatile("dmb" : : : "memory");
        g_go_wrap = GO_NONE;
        return 1;
    }
    if (n >= end - rd) n = end - rd;
    else if (n < WR_CHUNK_BYTES && g_wr_run) return 0;     /* a whole piece soon */
    if (n >= 2u * WR_CHUNK_BYTES) n = WR_CHUNK_BYTES;
    uint32_t t0 = api->ticks_ms();
    if (!api->file_write(g_wr_fh, g_ring + rd, n)) { g_wr_err = 1u; return 0; }
    t0 = api->ticks_ms() - t0;
    if (t0 > g_wr_max_ms) g_wr_max_ms = t0;
    g_wr_done += n;
    __asm__ volatile("dmb" : : : "memory");
    g_go_rd = rd + n;
    return 1;
}

static void writer_task(uint32_t exinf) {
    (void)exinf;
    while (g_go && (g_wr_run || (!g_wr_err && g_go_sub != g_wr_done))) api->sleep_ms(go_write() ? 1u : 2u);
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
                else g_wr_done += n;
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

/* --- Sound: the firmware's AudioService records into a ring of ours (docs/mjpeg-video.md "Sound") ---
 * The calls the stock movie (MovieService) and the firmware's own WAV test recorder (AudioDebug 0x409484B8) use: a queue
 * of buffers, a listener told of each full one. The listener only puts the buffer back at the end of the queue, so the
 * DMA goes round the ring on its own and the recording loop never waits for it: it reads how far the driver is
 * (drv+0x68, moved by the DMA interrupt every 30 ms chunk) and copies what is there. */
#define AUD_STEP     0x1680u               /* one DMA chunk: 30 ms */
#define AUD_STEP_FR  1440u
#define AUD_BUF      0xB400u               /* 8 chunks: the service has 240 ms to queue the next buffer */
#define AUD_BUFS     8u
#define AUD_RING     (AUD_BUFS * AUD_BUF)  /* 1.92 s */
#define AUD_RING_FR  (AUD_RING / 4u)
typedef struct { uint32_t addr, bytes, r8, swap, tag, samples, r18; } au_desc_t;
static au_desc_t g_aud_desc[AUD_BUFS];
static uint32_t  g_aud_svc, g_aud_drv, g_aud_old_listener;
static uint8_t  *g_aud_raw;                /* pool block, 0 = the input is not ours */
static uint8_t  *g_aud_ring;
static volatile uint32_t g_aud_requeue, g_aud_full;  /* listener: put buffers back / buffers filled so far */
static volatile uint8_t  g_aud_ended;      /* listener: the recording has stopped, no more calls */
static uint32_t g_aud_dead;                /* no chunk for 200 ms: silence for the rest of the clip */
static uint32_t g_aud_at, g_aud_got, g_aud_tgot;  /* chunk being filled, chunks complete, ms of the last one */
static uint32_t g_aud_t0, g_aud_win, g_aud_win_n; /* ms of sample 0; its next estimate */
static uint32_t g_aud_pos, g_aud_rp;       /* next sample (stereo frame) for the clip, its place in the ring */
static uint32_t g_aud_quiet, g_aud_sil;    /* aud_due: write zeros; zeros written so far (samples) */
static uint32_t g_aud_mon_ms;              /* ms | 1 when the clip's stop left the movie standby's meter to be started again */

#define AU_REC_STATE 0x3Eu  /* AudioService: 1 idle, 8/9 recording, 10 stopping, 11..13 level meter */
#define AU_DRV_REC   0x5Du  /* AudioDriver: 2 from the start of the first DMA chunk to the stop */

static uint32_t aud_listener(void *self, uint32_t event, uint32_t tag) {  /* in the AudioService task */
    (void)self; (void)tag;
    if (event == 1u && g_aud_requeue)
        ((void (*)(uint32_t, au_desc_t *))FW_AU_REC_QUEUE)(g_aud_svc, &g_aud_desc[g_aud_full++ & (AUD_BUFS - 1u)]);
    if (event == 2u) {  /* the last call: the stock movie may start right after it, so give the listener back here */
        *(volatile uint32_t *)(g_aud_svc + 0xC8u) = g_aud_old_listener;
        g_aud_ended = 1u;
    }
    return 0u;
}
static const uint32_t g_aud_listener_vt[4] = { 0u, 0u, (uint32_t)aud_listener, 0u };
static const uint32_t *g_aud_listener = g_aud_listener_vt;

static int aud_wait(uint32_t at, uint32_t val, uint32_t ms) {
    for (uint32_t t0 = api->ticks_ms(); *(volatile uint8_t *)at != val; api->sleep_ms(1))
        if (api->ticks_ms() - t0 > ms) return 0;
    return 1;
}

static int movie_lv(void) {
    uint32_t lv = lv_service();
    return ram_ptr(lv) && *(const volatile uint8_t *)(lv + 0x959Cu);
}

/* Ask for the stop: the service goes idle and gives the input back when the buffer being filled is full (240 ms) */
static void aud_ask_stop(void) {
    g_aud_requeue = 0u;
    __asm__ volatile("dmb" : : : "memory");
    ((int (*)(uint32_t))FW_AU_REC_STOP)(g_aud_svc);
}

/* After aud_ask_stop: wait for the end, free the ring */
static void aud_stop(void) {
    if (!g_aud_raw) return;
    /* not for the idle state: the service sets it before it tells the listener about the buffers left */
    if (!aud_wait((uint32_t)&g_aud_ended, 1u, 400u)) {  /* the DMA had stopped, so no interrupt ends the recording: do it here */
        ((void (*)(uint32_t))FW_AU_REC_CLEAR)(g_aud_svc);
        ((void (*)(uint32_t))FW_AU_REC_IDLE)(g_aud_svc);
        *(volatile uint32_t *)(g_aud_svc + 0xC8u) = g_aud_old_listener;
    }
    if (*(volatile uint32_t *)(g_aud_drv + 0x68u)) api->sleep_ms(35);  /* a chunk may still be on its way into the ring */
    api->free(g_aud_raw);
    g_aud_raw = (uint8_t *)0;
    if (movie_lv()) g_aud_mon_ms = api->ticks_ms() | 1u;
}

/* The stock level meter runs in movie standby. Started again 2 s after the clip with the shutter button up, so that it
 * never comes between a press and the stock movie (which needs the input idle); at once when the app ends. */
static void aud_meter_back(int now) {
    if (!g_aud_mon_ms) return;
    if (!now && (api->ticks_ms() - g_aud_mon_ms < 2000u || api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR))) return;
    if (in_liveview() && movie_lv()) ((int (*)(uint32_t))FW_AU_MON_START)(g_aud_svc);  /* does nothing unless idle */
    g_aud_mon_ms = 0u;
}

/* Record from now on; 0 = this clip has no sound (why is in the log), the picture does not care */
static int aud_start(void) {
    const char *why = "no RAM";
    uint32_t holder = ((uint32_t (*)(void))FW_AUDIO_GET)();
    g_aud_on = g_aud_sil = 0u;
    g_aud_svc = holder ? *(const volatile uint32_t *)(holder + 4u) : 0u;
    g_aud_drv = ram_ptr(g_aud_svc) ? *(const volatile uint32_t *)(g_aud_svc + 0xC0u) : 0u;
    if (!ram_ptr(g_aud_drv)) { why = "no AudioService"; g_aud_svc = 0u; goto none; }
    uint32_t level = ((uint32_t (*)(uint32_t))FW_SET_REC_LEVEL)(((uint32_t (*)(void))FW_SETTINGS)());
    if (!level) { why = "off in the camera's movie menu"; goto none; }
    ((int (*)(uint32_t))FW_AU_MON_STOP)(g_aud_svc);  /* does nothing unless the meter runs */
    if (!aud_wait(g_aud_svc + AU_REC_STATE, 1u, 300u) || *(const volatile uint8_t *)(g_aud_svc + 0xAEu) != 1u) { why = "input busy or mono"; goto none; }
    g_aud_raw = (uint8_t *)api->alloc(AUD_RING + 32u);
    if (!g_aud_raw) goto none;
    g_aud_ring = (uint8_t *)(((uint32_t)g_aud_raw + 31u) & ~31u);
    cache_sync_range((uint32_t)g_aud_ring, AUD_RING);  /* no dirty line may land on what the DMA writes */
    ((void (*)(uint32_t))FW_AU_REC_CLEAR)(g_aud_svc);
    g_aud_old_listener = *(volatile uint32_t *)(g_aud_svc + 0xC8u);
    *(volatile uint32_t *)(g_aud_svc + 0xC8u) = (uint32_t)&g_aud_listener;
    ((int (*)(uint32_t, uint32_t))FW_AU_REC_LEVEL)(g_aud_svc, level);
    for (uint32_t i = 0u; i < AUD_BUFS; i++) {
        mem_zero(&g_aud_desc[i], sizeof(g_aud_desc[i]));
        g_aud_desc[i].addr = (uint32_t)g_aud_ring + i * AUD_BUF;
        g_aud_desc[i].bytes = AUD_BUF;
        g_aud_desc[i].tag = 0xFFu;
        g_aud_desc[i].samples = AUD_BUF / 4u;
        ((void (*)(uint32_t, au_desc_t *))FW_AU_REC_QUEUE)(g_aud_svc, &g_aud_desc[i]);
    }
    g_aud_full = 0u;
    g_aud_ended = 0u;
    g_aud_requeue = 1u;
    ((int (*)(uint32_t))FW_AU_REC_START)(g_aud_svc);
    if (!aud_wait(g_aud_drv + AU_DRV_REC, 2u, 200u)) { aud_ask_stop(); aud_stop(); why = "the input did not start"; goto none; }
    g_aud_t0 = g_aud_tgot = api->ticks_ms();
    g_aud_at = (uint32_t)g_aud_ring;
    g_aud_got = g_aud_dead = g_aud_win_n = 0u;
    g_aud_on = 1u;
    return 1;
none:
    {
        char line[96], *p = put_s(line, "[MJPEG] no sound: ");
        p = put_s(p, why); put_s(p, "\r\n");
        log_append(line);
    }
    if (g_aud_svc && movie_lv()) g_aud_mon_ms = api->ticks_ms() | 1u;
    return 0;
}

/* Chunks the DMA has finished. The ms clock and the audio clock differ a little, and a pre-record loop can run for hours:
 * the time of sample 0 is the smallest (now - sound recorded) of the last 64 looks that found a new chunk. */
static void aud_poll(void) {
    uint32_t at = *(const volatile uint32_t *)(g_aud_drv + 0x68u), now = api->ticks_ms(), old = g_aud_got;
    if (g_aud_dead) return;
    /* 0: the DMA ran out of buffers; nobody looked for almost a whole ring: how far it is cannot be told any more */
    if (at - (uint32_t)g_aud_ring >= AUD_RING || now - g_aud_tgot > 1800u) { g_aud_dead = 1u; return; }
    for (uint32_t i = 0u; g_aud_at != at && i < AUD_RING / AUD_STEP; i++, g_aud_got++) {
        g_aud_at += AUD_STEP;
        if (g_aud_at == (uint32_t)g_aud_ring + AUD_RING) g_aud_at = (uint32_t)g_aud_ring;
    }
    if (g_aud_got == old) {
        if (now - g_aud_tgot > 200u) g_aud_dead = 1u;
        return;
    }
    g_aud_tgot = now;
    uint32_t est = now - g_aud_got * 30u;
    if (!g_aud_win_n || (int32_t)(est - g_aud_win) < 0) g_aud_win = est;
    if (++g_aud_win_n == 64u) { g_aud_t0 = g_aud_win; g_aud_win_n = 0u; }
}

/* Clip being recorded: movi chunks go into the ring block at cur (0 = all blocks with the writer) */
typedef struct {
    uint8_t *cur;
    uint32_t pos, movi_bytes, frames, max_frame, t_first, t_last, dropped;
    uint32_t vd, dups;  /* sensor frame index of the last chunk; empty chunks written */
    uint32_t burst;  /* 1: one block (g_ring, g_blk_size) filled in RAM, no writer; full = stop */
    uint32_t go;     /* pre-record that went on: the block is a ring of bytes, which the writer task empties */
    uint32_t keep;   /* pre-record: the block is a loop of at most this many frames; g_idx_off = place in the block */
    uint32_t first, wrap_end, base;  /* oldest frame kept, end of the previous lap, first frame of the rate measurement */
} rec_t;
static rec_t g_rec;

/* The clip's sound starts at the picture taken at ms t */
static void aud_begin(uint32_t t) {
    g_aud_pos = g_aud_rp = (t - g_aud_t0) * 48u;
    if ((int32_t)g_aud_pos < 0) g_aud_rp = 0u;
    while (g_aud_rp >= AUD_RING_FR) g_aud_rp -= AUD_RING_FR;
}

/* PCM bytes (at most max) to add now so that the sound reaches ms t, as far as it is recorded. What was never recorded
 * (before the input ran, after it died, overwritten in the ring) becomes silence, so the rest stays in step.
 * shortcut: 32-bit sample numbers, a pre-record loop that waits over 12 h goes silent; widen them if anyone does that */
static uint32_t aud_due(uint32_t t, uint32_t max) {
    if (!g_aud_on) return 0u;
    aud_poll();
    int32_t n = (int32_t)((t - g_aud_t0) * 48u - g_aud_pos), have = (int32_t)(g_aud_got * AUD_STEP_FR - g_aud_pos);
    g_aud_quiet = 1u;
    if ((int32_t)g_aud_pos < 0) { if (n > -(int32_t)g_aud_pos) n = -(int32_t)g_aud_pos; }
    else if (!(g_aud_dead && have <= 0) && have <= (int32_t)(AUD_RING_FR - 2u * AUD_STEP_FR)) {
        g_aud_quiet = 0u;
        if (n > have) n = have;
    }
    if (n <= 0) return 0u;
    return (uint32_t)n > max >> 2 ? max : (uint32_t)n << 2;
}

/* The 01wb chunk of n bytes aud_due asked for, at cur; it belongs to the next frame's index entry */
static void put_audio(rec_t *r, uint32_t n) {
    g_idx_aud[r->frames] = (uint16_t)n;
    if (!n) return;
    uint8_t *d = r->cur + r->pos;
    put_4cc(d, '0', '1', 'w', 'b');
    put_le32(d + 4u, n);
    if (g_aud_quiet) {
        mem_zero(d + 8u, n);
        g_aud_sil += n >> 2;
    } else {
        uint32_t off = g_aud_rp * 4u, a = AUD_RING - off < n ? AUD_RING - off : n;
        cache_inv_dma((uint32_t)g_aud_ring + off, a);
        mem_copy(d + 8u, g_aud_ring + off, a);
        if (n > a) {
            cache_inv_dma((uint32_t)g_aud_ring, n - a);
            mem_copy(d + 8u + a, g_aud_ring, n - a);
        }
    }
    g_aud_pos += n >> 2;
    g_aud_rp = (int32_t)g_aud_pos <= 0 ? 0u : g_aud_rp + (n >> 2);
    if (g_aud_rp >= AUD_RING_FR) g_aud_rp -= AUD_RING_FR;
    r->pos        += 8u + n;
    r->movi_bytes += 8u + n;
}

/* One 00dc chunk at cur. idx1 offsets count from the "movi" FourCC at 0xFFC, so the first chunk is at +4 */
static void put_chunk(rec_t *r, const uint8_t *jpg, uint32_t n) {
    uint32_t pad = n & 1u, chunk = 8u + n + pad;
    g_idx_off[r->frames] = r->keep ? r->pos : 4u + r->movi_bytes;
    g_idx_len[r->frames] = n;
    uint8_t *d = r->cur + r->pos;
    put_4cc(d, '0', '0', 'd', 'c');
    put_le32(d + 4u, n);
    mem_copy(d + 8u, jpg, n);
    if (pad) d[8u + n] = 0u;
    r->pos        += chunk;
    r->movi_bytes += chunk;
    g_idx_aud[++r->frames] = 0u;
}

/* Append one JPEG (sensor frame vd, captured at t_cap ms). Sensor frames since the last chunk that were not encoded or
 * not stored get an empty 00dc chunk each (AVI's "repeat the last frame"), so the clip keeps the sensor's constant
 * rate; full copies flooded the card writer (KP 9e65c5b: 474 copies, 323 frames dropped). 0 = the clip is full, stop. */
#define MAX_GAP 240u
#define AUD_TAIL_MAX 0x10000u  /* store_tail's chunk, 341 ms; a burst block keeps this much room for it */

/* Pre-record: room for n frames (chunk bytes together) at r->pos, at the cost of the oldest ones */
static void loop_room(rec_t *r, uint32_t n, uint32_t chunk, uint32_t t_cap) {
    if (r->frames + n >= MAX_FRAMES) {  /* index full: move the kept part to the front, measure the rate anew */
        for (uint32_t i = r->first; i < r->frames; i++) {
            g_idx_off[i - r->first] = g_idx_off[i];
            g_idx_len[i - r->first] = g_idx_len[i];
            g_idx_aud[i - r->first] = g_idx_aud[i];
        }
        r->frames -= r->first;
        r->first = 0u;
        r->base = r->frames + n - 1u;
        r->t_first = t_cap;
    }
    if (r->pos + chunk > g_blk_size) {  /* next lap; what is left of the previous one behind pos is the oldest */
        while (r->first < r->frames && g_idx_off[r->first] >= r->pos) r->first++;
        r->wrap_end = r->pos;
        r->pos = 0u;
    }
    while (r->first < r->frames && ((g_idx_off[r->first] >= r->pos && g_idx_off[r->first] < r->pos + chunk) ||
                                    r->frames + n - r->first > r->keep)) r->first++;
}

/* Pre-record stopped: index and times of the kept frames alone, as if the clip had started there. Their bytes are
 * seg[0..1] = {offset, length} in the block. The first one's 01wb chunk (the sound up to it) is left out. */
static void loop_close(rec_t *r, uint32_t per_us, uint32_t seg[2][2]) {
    uint32_t span = r->t_last - r->t_first, cnt = r->frames - r->base, n = 0u, at = 4u;
    if (cnt > 24u && span >= 1000u && span < 4000000u) per_us = udiv32(span * 1000u, cnt - 1u);
    while (r->first < r->frames && !g_idx_len[r->first]) r->first++;  /* nothing before it to repeat */
    uint32_t from = r->first < r->frames ? g_idx_off[r->first] : r->pos;
    seg[0][0] = from;
    seg[0][1] = from < r->pos ? r->pos - from : r->first < r->frames ? r->wrap_end - from : 0u;
    seg[1][0] = 0u;
    seg[1][1] = from < r->pos || r->first >= r->frames ? 0u : r->pos;
    r->max_frame = 0u;
    r->dups = 0u;
    for (uint32_t i = r->first; i < r->frames; i++, n++) {
        uint32_t len = g_idx_len[i], aud = n ? g_idx_aud[i] : 0u;
        if (aud) at += 8u + aud;
        g_idx_off[n] = at;
        g_idx_len[n] = len;
        g_idx_aud[n] = (uint16_t)aud;
        at += 8u + len + (len & 1u);
        if (len > r->max_frame) r->max_frame = len;
        if (!len) r->dups++;
    }
    g_idx_aud[n] = n ? g_idx_aud[r->frames] : 0u;  /* the sound after the last frame */
    if (g_idx_aud[n]) at += 8u + g_idx_aud[n];
    r->frames = n;
    r->movi_bytes = at - 4u;
    r->t_first = r->t_last - (n ? udiv32((n - 1u) * per_us, 1000u) : 0u);
}

static void go_submit(rec_t *r) {
    __asm__ volatile("dmb" : : : "memory");
    g_go_sub = r->movi_bytes;
}

/* The loop becomes the start of a clip that goes on */
static void loop_go(rec_t *r, uint32_t per_us) {
    uint32_t seg[2][2];
    loop_close(r, per_us, seg);
    g_go_rd   = seg[0][0];
    g_go_wrap = seg[1][1] ? r->wrap_end : GO_NONE;
    go_submit(r);
    r->first = r->base = r->keep = r->burst = 0u;
    r->go = 1u;
}

/* Room for the next n bytes in one piece at r->pos; 0 = the card is behind */
static int go_room(rec_t *r, uint32_t n) {
    uint32_t rd = g_go_rd;
    if (g_go_wrap != GO_NONE && rd >= r->pos) return r->pos + n <= rd;
    if (r->pos + n <= g_blk_size) return 1;
    if (n > rd) return 0;
    g_go_wrap = r->pos;
    r->pos = 0u;
    return 1;
}

static int store_frame(const uint8_t *jpg, uint32_t n, uint32_t t_cap, uint32_t vd) {
    rec_t *r = &g_rec;
    uint32_t gap = r->frames ? vd - r->vd - 1u : 0u;
    if (gap > MAX_GAP) gap = MAX_GAP;
    uint32_t aud = r->frames ? aud_due(t_cap, AUD_CHUNK_MAX) : 0u;
    uint32_t chunk = (aud ? 8u + aud : 0u) + 8u * gap + 8u + n + (n & 1u);
    if (r->keep) {
        if (chunk > g_blk_size) return 0;
        loop_room(r, gap + 1u, chunk, t_cap);
    } else if (r->frames + gap >= MAX_FRAMES ||
        AVI_HDR_SIZE + r->movi_bytes + chunk + (r->frames + gap + 1u) * 32u + 8u >= MAX_AVI_BYTES) return 0;
    if (r->go) {
        if (!go_room(r, chunk)) { r->dropped++; return 1; }
    } else if (r->cur && r->pos + chunk + (r->burst && !r->keep && g_aud_on ? AUD_TAIL_MAX : 0u) > g_blk_size) {  /* hand the full block to the writer */
        if (r->burst) return 0;
        ring_submit(r->pos);
        r->cur = (uint8_t *)0;
    }
    if (!r->cur) {
        if (g_ring_head - g_ring_tail >= RING_BLKS) { r->dropped++; return 1; }
        r->cur = g_ring + (g_ring_head & (RING_BLKS - 1u)) * g_blk_size;
        r->pos = 0u;
    }
    if (!r->frames) { r->t_first = t_cap; aud_begin(t_cap); }
    put_audio(r, aud);
    for (uint32_t i = 0u; i < gap; i++) put_chunk(r, jpg, 0u);
    put_chunk(r, jpg, n);
    r->dups += gap;
    r->vd = vd;
    r->t_last = t_cap;
    if (n > r->max_frame) r->max_frame = n;
    if (r->go) go_submit(r);
    return 1;
}

/* The clip has ended: sound to the end of the last frame's time (per_us long), into one last 01wb chunk */
static void store_tail(rec_t *r, uint32_t per_us) {
    uint32_t end = r->t_last + udiv32(per_us + 999u, 1000u), t0 = api->ticks_ms();
    if (!g_aud_on || !r->frames) return;
    for (aud_poll(); !g_aud_dead && (int32_t)(g_aud_t0 + g_aud_got * 30u - end) < 0 && api->ticks_ms() - t0 < 200u; aud_poll())
        api->sleep_ms(2);
    uint32_t n = aud_due(end, AUD_TAIL_MAX - 8u);
    if (!n) return;
    if (r->keep) loop_room(r, 0u, 8u + n, r->t_last);
    else if (r->go) {
        while (!go_room(r, 8u + n)) {
            if (g_wr_err) return;
            api->sleep_ms(2);
        }
    } else if (r->cur && r->pos + 8u + n > g_blk_size) {
        ring_submit(r->pos);
        r->cur = (uint8_t *)0;
    }
    if (!r->cur) {
        while (g_ring_head - g_ring_tail >= RING_BLKS && !g_wr_err) api->sleep_ms(2);
        if (g_wr_err) return;
        r->cur = g_ring + (g_ring_head & (RING_BLKS - 1u)) * g_blk_size;
        r->pos = 0u;
    }
    n = aud_due(end, n);  /* again: the sound ring may have gone round while the card was waited for */
    if (!n) return;
    put_audio(r, n);
    if (r->go) go_submit(r);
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

/* Read the source again; 0 = it is not the one the clip started on */
static int clip_src(lv_frame_src_t *s, uint32_t fullres, uint32_t rot, uint32_t w, uint32_t h) {
    return get_lv_frame_src(s) && s->is_fullres == fullres && s->rot == rot && s->w >= w && s->h >= h;
}

/* --- Pre-record: the clip that saves itself --- */
#include "kphb_motion.h"
#define MOTION_CLIPS 20u    /* in one go, then RAW is needed again: a tree in the wind must not fill the card */
#define MOTION_MS    80u
#define MOTION_LEARN 12u    /* looks (1 s) after the start: the hand leaves the camera */
static uint32_t g_motion_clips;   /* clips triggered since RAW; 0 = not armed again */

/* 1: something moves now. Reads the LCD's own live view picture, whatever the sensor mode */
static int motion_seen(uint32_t *looks) {
    uint32_t ysa = R(LCD_MAIN + M_YSA0), pitch = R(LCD_MAIN + M_YHGA);
    if ((R(LCD_MAIN + TRG) & 3u) != 3u || R(LCD_MAIN + M_ISIZE) != ((480u << 16) | 720u) || pitch < 720u || pitch > 4096u) {
        *looks = 0u;
        return 0;
    }
    uint32_t moved = look((const volatile uint8_t *)ysa, pitch, MOTION_LIMIT[g_motion - 1u] * 16u, *looks < MOTION_LEARN);
    return ++*looks > MOTION_LEARN && moved >= 4u;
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

    uint32_t burst_s = g_prerec_s ? g_prerec_s : pr->is_slowmo ? g_burst_s : 0u, burst = burst_s ? 1u : 0u;
    uint32_t pool_free0 = 0u, pool_big0 = 0u;
    pool_info(&pool_free0, &pool_big0);
    g_ring = (uint8_t *)0;
    if (burst) {
        /* One RAM block for burst_s seconds at the preset's rate with 50% size headroom, at most the pool's
         * largest free block minus POOL_MARGIN (left for the camera's own shots) */
        uint32_t want = burst_s * udiv32(pr->cap_fps_x10, 10u) * (target_bytes + (target_bytes >> 1) + 16u);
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
    uint32_t fh = 0u;
    if (!next_avi_path(path) || !api->file_open(path, KPHB_O_CREATE, &fh)) {
        api->free(g_ring);
        g_blk_size = 0u;
        put_s(g_status, "ERR: cannot create AVI");
        return;
    }

    /* Target rate until the clip ends; then the measured one (slow-mo: slowmo_out_fps unless 0) */
    uint32_t play_x1000 = (uint32_t)pr->play_fps * 1000u;

    /* Write placeholder 4096-byte RIFF/AVI header */
    set_clip_aspect(&src, out_w, out_h);
    int sound = g_sound && !(pr->is_slowmo && g_slowmo_fps);  /* no sound that would play slower than it was */
    build_avi_header(g_avi_hdr, out_w, out_h, play_x1000, 0u, target_bytes, 0u, 0u, sound, 0u);
    g_ring_head = g_ring_tail = 0u;
    g_wr_err = g_wr_done = g_go = 0u;
    g_wr_max_ms = 0u;
    if (!api->file_write(fh, g_avi_hdr, AVI_HDR_SIZE) || (!burst && !writer_start(fh))) {
        api->file_close(fh);
        api->file_delete(path);
        api->free(g_ring);
        g_blk_size = 0u;
        put_s(g_status, "ERR: card write (full?) / writer task");
        return;
    }

    g_jpg_q = (out_w * out_h >= 4000000u) ? 820u : 900u;
    rec_t *r = &g_rec;
    mem_zero(r, sizeof(*r));
    r->cur = g_ring;
    r->burst = burst;
    g_enc_to = g_enc_ovf = g_enc_bad = g_pink = 0u;
    g_cpw_n = g_cpw_sum = g_cpw_max = g_cpw_to = 0u;
    g_k3_seen = g_k3_chk = g_k3_unk = g_k3_late = g_k3_lag_sum = g_k3_lag_max = g_vd_rst = 0u;
    uint32_t missed = 0u;               /* sensor frames that came and went between two encodes */
    uint32_t enc_n = 0u, enc_ms_sum = 0u, enc_max = 0u, sub_ms_sum = 0u, ci_ms_sum = 0u;
    uint32_t pend_n = 0u, pend_t = 0u;  /* encoded frame waiting to be stored (in g_jpg_buf[pend_k]) */
    uint32_t pend_vd = 0u, vd_n = 0u;    /* its sensor frame; sensor frames since the clip's first (never goes back) */
    uint32_t k = 0u, pend_k = 0u;
    uint32_t last_vsync = 0xFFFFFFFFu;
    const uint32_t full0 = src.is_fullres;  /* the source kind the clip started on */
    const uint32_t rot0 = src.rot;
    uint32_t hd = 0u, vd = 0u, last_slot = 0xFFu;
    int sg = sg_timing(&hd, &vd);
    uint32_t per_us = sg ? udiv32(hd * vd * 200u, 14423u) : udiv32(10000000u, pr->cap_fps_x10);  /* hd x vd / 72.115 MHz */
    r->keep = udiv32(g_prerec_s * 1000000u, per_us);
    /* Still LV has one slot, rewritten line by line every frame (3K 24p: ~40 of 41.7 ms, 150 Hz: ~6 of 6.7 ms), so
     * waiting for ColorProcess to go idle misses the gap. Timed start: the codec starts at the VD + the time the last
     * row it reads is written, less half its own run time (~3.4 ns per pixel on the KP; 8 ms at most), so it stays
     * behind this frame's write and ahead of the next one's. Row time: 1 XHS in drive mode 6, 2 in 3K (KP). */
    /* t_chk: last ms the counter read unchanged; t_vd_us: the VD time used, us since t_start */
    uint32_t td_us = 0u, late_run = 0u, vd_have = 0u, t_vd_us = 0u, t_chk = 0u, seen_v = 0xFFFFFFFFu, seen_t = 0u;
    uint32_t mode = sensor_mode_now(), xhs = mode == 6u ? 1u : mode == 0x24u ? 2u : 0u;
    if (src.is_fullres && src.still && !src.rot && sg && xhs) {
        uint32_t rows = (((src.h - out_h) >> 1) & ~1u) + out_h, lead = udiv32(out_w * out_h, 600u);
        td_us = udiv32(rows * xhs * hd * 200u, 14423u);
        lead = lead > 8000u ? 8000u : lead;
        td_us = td_us > lead + 1000u ? td_us - lead : 1000u;
        char line[96], *q = put_s(line, "[MJPEG] timed start: VD + ");
        q = put_u(q, td_us); q = put_s(q, " us of "); q = put_u(q, per_us); q = put_s(q, " (rows "); q = put_u(q, rows);
        q = put_s(q, ", hd "); q = put_u(q, hd); put_s(q, ")\r\n");
        log_append(line);
    }
    short pri0 = 20;
    ((int (*)(int, short *))FW_GET_PRI)(0, &pri0);
    ((int (*)(int, int))FW_CHG_PRI)(0, CAP_PRI);
    g_idx_aud[0] = 0u;
    g_aud_on = 0u;
    if (sound) sound = aud_start();
    uint32_t t_start = api->ticks_ms();
    t_chk = t_start;
    uint32_t t_hud = t_start;
    uint32_t t_lv = t_start;
    uint32_t raw_was_down = 1u; /* wait for RAW release before allowing RAW stop */

    {
        uint32_t fac = ((uint32_t (*)(void))FW_LV_FACTORY)(), lvbm = fac ? *(const volatile uint32_t *)(fac + 0x1Cu) : 0u;
        const volatile uint32_t *sl = (const volatile uint32_t *)(lvbm + 0x4Cu);
        if (lvbm) api->printf("[MJPEG] buf 0x%08x+%u, LV slots 0x%08x 0x%08x 0x%08x 0x%08x (+%u)\n",
                              (uint32_t)g_ring, burst ? g_blk_size : g_blk_size * RING_BLKS, sl[0], sl[1], sl[2], sl[3],
                              src.uv_base - src.y_base + src.pitch * (src.h >> 1));
    }
    char *st = put_s(g_status, path + 14); /* "MJP_NNNN.AVI" */
    if (r->keep) {
        st = put_s(st, g_motion ? " MOTION: waits, RAW ends, keeps " : " PRE-REC: RAW keeps last ");
        st = put_u(st, g_prerec_s); put_s(st, g_prerec_go && !g_motion ? " s, goes on" : " s");
    }
    hud_draw(1, &src, 0u, 0u, 0u, 0u);
    api->printf("[MJPEG] REC START %s %ux%u (src %ux%u rot %u) preset=%u (%s) target=%uKB %s=%ux%uKB pool free=%u max=%u\n",
                path, out_w, out_h, src.w, src.h, src.rot, g_preset, pr->name, target_bytes >> 10, burst ? "burst" : "ring",
                burst ? 1u : RING_BLKS, g_blk_size >> 10, pool_free0, pool_big0);

    const char *why = "app";            /* why the clip ended (log) */
    uint32_t t_look = t_start, looks = 0u, t_seen = 0u;
    while (!api->stop_requested()) {
        if (g_wr_err) { why = "card"; break; }
        /* Stop on fresh RAW press, on the shutter button, or when live view ends */
        uint32_t raw_down = api->key_is_down(KPHB_KEY_RAW);
        if (!raw_down) raw_was_down = 0u;
        else if (!raw_was_down && enc_n) {
            if (!r->keep || !r->frames || !g_prerec_go || g_motion) { why = "raw"; break; }
            raw_was_down = 1u;
            g_go = 1u;
            g_go_sub = 0u;
            if (!writer_start(fh)) { why = "no writer"; break; }  /* the N s are saved all the same */
            loop_go(r, per_us);
            burst = 0u;
            put_s(g_status, path + 14);
            api->printf("[MJPEG] goes on: %u frames, %u KB before\n", r->frames, r->movi_bytes >> 10);
        }
        if (api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR)) { why = "shutter"; break; }
        uint32_t now0 = api->ticks_ms();
        if (now0 - t_lv >= 50u) {
            if (!in_liveview()) { why = "lv"; break; }
            t_lv = now0;
        }
        if (r->keep && g_motion && !t_seen && now0 - t_look >= MOTION_MS) {
            t_look = now0;
            if (motion_seen(&looks)) { t_seen = now0 | 1u; api->printf("[MJPEG] motion\n"); }
        }
        if (t_seen && (int32_t)(now0 - t_seen) >= (int32_t)udiv32(g_prerec_s * 1000u, 3u)) { why = "motion"; break; }
        if (burst && !r->keep && r->frames && now0 - r->t_first >= g_burst_s * 1000u) { why = "time"; break; }

        /* KP: after the lever ends LV the source falls back to the LCD plane, whose "vsync" is the ms tick; at prio 10
         * that encoded junk at ~500 fps and starved the GUI until the burst was full */
        if (!clip_src(&src, full0, rot0, out_w, out_h)) { why = "src"; break; }
        if (src.vsync == last_vsync) {  /* a ring index change is a recipe handout, not a frame */
            if (src.is_fullres) {
                if (lv_wait_vsync(last_vsync, &t_chk)) {
                    uint32_t vnow = lv_vsync();
                    if (vnow != last_vsync) { seen_v = vnow; seen_t = api->ticks_ms(); }
                }
            } else {
                t_chk = api->ticks_ms();
                api->sleep_ms(1);
            }
            continue;
        }
        uint32_t now = api->ticks_ms(), now_us = (now - t_start) * 1000u, first = last_vsync == 0xFFFFFFFFu, n = 1u;
        if (src.is_fullres && !first) {
            n = (src.vsync - last_vsync) & 0xFFFFu;
            if (n >= 0x8000u) {  /* FUN_4067B11C: the LV task missed a VSYNC and restarted the counter at 0; ask the clock */
                g_vd_rst++;
                n = udiv32(now_us - t_vd_us + 1500u, per_us);
            }
        }
        last_vsync = src.vsync;
        if (!n) { t_chk = now; seen_v = 0xFFFFFFFFu; continue; }  /* restarted within the frame already taken */
        vd_n += n;
        missed += n - 1u;
        if (src.is_fullres) {
            uint32_t lo_us = (t_chk - t_start) * 1000u;
            if (seen_v == src.vsync && n == 1u) { t_vd_us = (seen_t - t_start) * 1000u; g_k3_seen++; } /* exact ISR or watch */
            else if (vd_have || (!first && now - t_chk <= 8u)) {
                uint32_t pred = vd_have ? t_vd_us + n * per_us : now_us;
                t_vd_us = pred < lo_us ? lo_us : (pred > now_us ? now_us : pred);
                g_k3_chk++;
            } else { seen_v = 0xFFFFFFFFu; g_k3_unk++; continue; }              /* first VD, time unknown: next one */
            vd_have = 1u;
            seen_v = 0xFFFFFFFFu;
        }
        if (td_us) {
            uint32_t lag = (now_us > t_vd_us) ? udiv32(now_us - t_vd_us, 1000u) : 0u;
            g_k3_lag_sum += lag; if (lag > g_k3_lag_max) g_k3_lag_max = lag;
            uint32_t tgt_ms = t_start + udiv32(t_vd_us + td_us + 999u, 1000u);
            while ((int32_t)(tgt_ms - api->ticks_ms()) > 0) {
                uint32_t dms = tgt_ms - api->ticks_ms();
                api->sleep_ms(dms > 10u ? 10u : dms);
            }
            if (!clip_src(&src, full0, rot0, out_w, out_h)) { why = "src"; break; }
            if (src.vsync != last_vsync) {
                if (((src.vsync - last_vsync) & 0xFFFFu) < 0x8000u || (api->ticks_ms() - t_start) * 1000u >= t_vd_us + per_us) {
                    g_k3_late++;  /* the next VD went by meanwhile: too late; but a seam now and then beats no clip at all */
                    if (++late_run < 3u) continue;
                } else {
                    g_vd_rst++;   /* restarted within this frame */
                    last_vsync = src.vsync;
                }
            }
            late_run = 0u;
        } else if (src.is_fullres) {
            /* Rotating slots: until the LV task has set up the next bank the finished slot is still the last one taken.
             * One slot, row time unknown (drive modes 1, 7, 9): let ColorProcess start, then wait for its idle. */
            uint32_t tw = now, lim = udiv32(per_us, 1000u) + 2u, ok = 1u;
            if (!rot0) api->sleep_ms(2);
            while (ok && (rot0 ? src.slot == last_slot : (R(0x20060004u) & 0xFu) != 0u) && api->ticks_ms() - tw < lim) {
                api->sleep_ms(1);
                ok = clip_src(&src, full0, rot0, out_w, out_h);
            }
            if (!ok) { why = "src"; break; }
            uint32_t dw = api->ticks_ms() - tw;
            g_cpw_n++; g_cpw_sum += dw; if (dw > g_cpw_max) g_cpw_max = dw;
            if (rot0 ? src.slot == last_slot : (R(0x20060004u) & 0xFu) != 0u) g_cpw_to++;
            last_slot = src.slot;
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
            full = !store_frame(g_jpg_buf[pend_k], pend_n, pend_t, pend_vd);
            pend_n = 0u;
        }
        now = api->ticks_ms();
        if (now - t_hud >= 500u && !burst) {  /* no redraw in the seconds of a 100..200 fps burst: ~2 ms of a 5 ms frame */
            uint32_t t_rec = r->go ? r->t_first : t_start, dt = (now > t_rec) ? (now - t_rec) : 1u;
            if (pr->cap_fps_x10 >= 1000u || pr->use_debug_lv) {  /* 100+ fps & 3K: LV AE integrating over N frames (SVR) divides the rate */
                uint32_t lvs = lv_service(), fe = ram_ptr(lvs) ? *(const volatile uint32_t *)(lvs + 0xA38u) : 0u;
                uint32_t svr = ram_ptr(fe) ? *(const volatile uint16_t *)(fe + 0x18u) : 0u;
                char *q = put_s(g_status, path + 14);
                if (svr && svr < 10u) { q = put_s(q, "  AE "); q = put_u(q, svr + 1u); put_s(q, " frames: more light"); }
            }
            hud_draw(1, &src, r->frames, udiv32(r->frames * 10000u, dt),
                     udiv32(udiv32(r->movi_bytes, 1024u) * 10u, dt), enc_n ? udiv32(enc_ms_sum, enc_n) : 0u);
            t_hud = now;
        }

        if (src.is_fullres && jcs) {  /* check VD edge right before blocking on g_eflg (zero sleep_ms(1) polling jitter!) */
            uint32_t v = lv_vsync();
            if (v == last_vsync) t_chk = api->ticks_ms();
            else if (seen_v == 0xFFFFFFFFu) { seen_v = v; seen_t = api->ticks_ms(); }
        }
        uint32_t jlen = jcs ? hw_jpeg_wait(jcs, g_jpg_buf[k], target_bytes) : 0u;
        if (src.is_fullres && lv_vsync() == last_vsync) t_chk = api->ticks_ms();
        uint32_t te = api->ticks_ms() - te0;
        enc_n++;
        enc_ms_sum += te;
        if (te > enc_max) enc_max = te;
        if (jlen) {
            pend_n = jlen; pend_t = te0; pend_k = k; pend_vd = vd_n;
            k ^= 1u;
        }
        if (full) { why = "full"; break; }
        if (g_max_frames && r->frames - r->dups + (pend_n ? 1u : 0u) >= g_max_frames) { why = "max"; break; }
    }
    if (pend_n) {
        cache_inv_dma((uint32_t)g_jpg_buf[pend_k], pend_n);
        if (!store_frame(g_jpg_buf[pend_k], pend_n, pend_t, pend_vd)) why = "full";
    }
    g_motion_clips = str_eq(why, "motion") && g_motion_clips + 1u < MOTION_CLIPS ? g_motion_clips + 1u : 0u;
    if (sound) {
        uint32_t cnt = r->frames - r->base, span = r->t_last - r->t_first;  /* the rate the header gets */
        store_tail(r, cnt > 24u && span < 4000000u ? udiv32(span * 1000u, cnt - 1u) : per_us);
        aud_ask_stop();
    }
    uint32_t seg[2][2] = { { 0u, r->pos }, { 0u, 0u } };
    if (r->keep) loop_close(r, per_us, seg);
    uint32_t frames = r->frames, movi_bytes = r->movi_bytes, max_frame_sz = r->max_frame;
    uint32_t t_first = r->t_first, t_last = r->t_last, dropped = r->dropped;

    ((int (*)(int, int))FW_CHG_PRI)(0, pri0);
    if (burst) {
        /* RAM -> card in 4 MB pieces, with the progress on the HUD */
        for (uint32_t off = 0u, s = 0u; !g_wr_err; ) {
            if (off >= seg[s][1]) { if (s++) break; off = 0u; continue; }
            uint32_t n = seg[s][1] - off;
            if (n > (4u << 20)) n = 4u << 20;
            char *p = put_s(g_status, "BURST -> card ");
            p = put_u(p, udiv32((g_wr_done >> 10) * 100u, (movi_bytes >> 10) + 1u));
            put_s(p, "%");
            hud_draw(1, &src, frames, 0u, 0u, 0u);
            uint32_t t0 = api->ticks_ms();
            if (!api->file_write(fh, g_ring + seg[s][0] + off, n)) g_wr_err = 1u;
            else g_wr_done += n;
            if (api->ticks_ms() - t0 > g_wr_max_ms) g_wr_max_ms = api->ticks_ms() - t0;
            off += n;
        }
    } else {
        /* Hand over the last block and wait for the card */
        if (r->cur && r->pos && !r->go) ring_submit(r->pos);
        put_s(g_status, "Writing...");
        hud_draw(1, &src, frames, 0u, 0u, 0u);
        writer_stop();
    }
    api->free(g_ring);
    g_ring = (uint8_t *)0;
    g_blk_size = 0u;

    /* Card full or write error: keep the chunks that reached the card, the index goes over the torn rest */
    if (g_wr_err) {
        while (frames && g_idx_off[frames - 1u] + 4u + g_idx_len[frames - 1u] + (g_idx_len[frames - 1u] & 1u) > g_wr_done) frames--;
        movi_bytes = frames ? g_idx_off[frames - 1u] + 4u + g_idx_len[frames - 1u] + (g_idx_len[frames - 1u] & 1u) : 0u;
        g_idx_aud[frames] = 0u;
        api->file_seek(fh, (int32_t)(AVI_HDR_SIZE + movi_bytes), KPHB_SEEK_SET);
    }

    uint32_t snd_bytes = 0u, snd_n = 0u;
    for (uint32_t i = 0u; i <= frames; i++) if (g_idx_aud[i]) { snd_bytes += g_idx_aud[i]; snd_n++; }

    /* Append idx1 chunk (16 bytes per frame or sound chunk) */
    /* (a signed 32-bit seek cannot reach a torn end past 2 GiB: no index then, players rebuild it) */
    uint32_t idx1_bytes = (g_wr_err && movi_bytes >= 0x7FFF0000u) ? 0u : (frames + snd_n) * 16u, idx_ok = 1u;
    if (idx1_bytes) {
        uint8_t idx_hdr[8];
        put_4cc(idx_hdr, 'i', 'd', 'x', '1');
        put_le32(idx_hdr + 4u, idx1_bytes);
        idx_ok &= api->file_write(fh, idx_hdr, 8u) != 0;
        uint32_t ipos = 0u;
        for (uint32_t i = 0u; i <= frames; i++) {
            if (ipos + 32u > WRITE_BUF_SIZE) {
                idx_ok &= api->file_write(fh, g_wbuf, ipos) != 0;
                ipos = 0u;
            }
            uint32_t aud = g_idx_aud[i];
            if (aud) {  /* right before frame i, or after the last one */
                put_4cc(g_wbuf + ipos, '0', '1', 'w', 'b');
                put_le32(g_wbuf + ipos + 4u, 0x00000010u);
                put_le32(g_wbuf + ipos + 8u, (i < frames ? g_idx_off[i] : 4u + movi_bytes) - 8u - aud);
                put_le32(g_wbuf + ipos + 12u, aud);
                ipos += 16u;
            }
            if (i == frames) break;
            put_4cc(g_wbuf + ipos + 0u, '0', '0', 'd', 'c');
            put_le32(g_wbuf + ipos + 4u, 0x00000010u); /* AVIIF_KEYFRAME */
            put_le32(g_wbuf + ipos + 8u, g_idx_off[i]);
            put_le32(g_wbuf + ipos + 12u, g_idx_len[i]);
            ipos += 16u;
        }
        if (ipos > 0u) idx_ok &= api->file_write(fh, g_wbuf, ipos) != 0;
        if (!idx_ok) { g_wr_err = 1u; idx1_bytes = 0u; }
    }
    uint32_t end = AVI_HDR_SIZE + movi_bytes + 8u + idx1_bytes, fsz = 0u;
    if (g_wr_err && idx1_bytes && api->file_size(fh, &fsz) && fsz >= end + 8u) {
        uint8_t junk[8];  /* players read on behind the index: the torn frames and sound there are not theirs */
        put_4cc(junk, 'J', 'U', 'N', 'K');
        put_le32(junk + 4u, fsz - end - 8u);
        api->file_write(fh, junk, 8u);
    }

    /* Finalize RIFF/AVI header at offset 0 */
    /* capture span, not the card flush; all frames taken, also those a card error cut off */
    uint32_t cap_ms = (r->frames >= 2u && t_last != t_first) ? t_last - t_first : 1u;
    uint32_t cap_x1000 = (r->frames >= 2u) ? fps_x1000(r->frames - 1u, t_last - t_first) : 0u;
    if (cap_x1000 >= 1000u && !(pr->is_slowmo && g_slowmo_fps)) play_x1000 = cap_x1000;
    else if (pr->is_slowmo && g_slowmo_fps) play_x1000 = g_slowmo_fps * 1000u;
    if (sound && !g_wr_err && snd_bytes >= 192u) {
        /* The sound runs on its own clock: over half a frame apart (long clip), the picture takes the sound's length.
         * Over 1/32 apart it is not the clock: the measured rate stays. */
        uint32_t s = fps_x1000(frames, udiv32(snd_bytes, 192u));
        uint32_t d = s > play_x1000 ? s - play_x1000 : play_x1000 - s;
        if (d < play_x1000 >> 5 && 2u * frames * d > play_x1000) play_x1000 = s;
    }
    build_avi_header(g_avi_hdr, out_w, out_h, play_x1000, frames, max_frame_sz, movi_bytes, idx1_bytes, sound, snd_bytes);
    api->file_seek(fh, 0, KPHB_SEEK_SET);
    if (!api->file_write(fh, g_avi_hdr, AVI_HDR_SIZE)) g_wr_err = 1u;
    api->file_close(fh);
    if (!frames) api->file_delete(path);
    aud_stop();  /* only now: the power switch leaves little time to finish the file */
    uint32_t pool_free1 = 0u, pool_big1 = 0u;
    pool_info(&pool_free1, &pool_big1);
    {
        char m[96];
        char *q = put_s(m, "[MJPEG] buffer freed: pool free ");
        q = put_u(q, pool_free0); q = put_s(q, " -> "); q = put_u(q, pool_free1);
        q = put_s(q, " (max "); q = put_u(q, pool_big1); put_s(q, ")\r\n");
        log_append(m);
    }

    uint32_t mbps_x10 = udiv32(udiv32(r->movi_bytes, 1024u) * 10u, cap_ms);
    uint32_t avg_enc = enc_n ? udiv32(enc_ms_sum, enc_n) : 0u;

    char line[448];  /* the SAVED line reaches ~370 with every field */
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
    if (g_cpw_n) {  /* wait for a finished slot avg/max ms and timeouts */
        p = put_s(p, " cpw="); p = put_u(p, udiv32(g_cpw_sum, g_cpw_n)); p = put_s(p, "/"); p = put_u(p, g_cpw_max);
        p = put_s(p, "/to"); p = put_u(p, g_cpw_to);
    }
    if (td_us) {  /* timed start: VDs timed (codec watch / recent read), skipped, lag */
        p = put_s(p, " k3="); p = put_u(p, g_k3_seen); p = put_s(p, "/"); p = put_u(p, g_k3_chk);
        p = put_s(p, "/unk"); p = put_u(p, g_k3_unk); p = put_s(p, "/late"); p = put_u(p, g_k3_late);
        p = put_s(p, "/lag"); p = put_u(p, udiv32(g_k3_lag_sum, g_k3_seen + g_k3_chk + 1u)); p = put_s(p, ":"); p = put_u(p, g_k3_lag_max);
    }
    p = put_s(p, " dup="); p = put_u(p, r->dups);
    p = put_s(p, " rst="); p = put_u(p, g_vd_rst);
    p = put_s(p, " drop="); p = put_u(p, dropped);
    p = put_s(p, " miss="); p = put_u(p, missed);
    p = put_s(p, burst ? " burst" : r->go ? " go" : " blk="); if (!burst && !r->go) p = put_u(p, g_ring_head);
    p = put_s(p, " wmax="); p = put_u(p, g_wr_max_ms);
    p = put_s(p, "ms");
    if (sound) {  /* ms of sound, ms of it that is silence for want of sound */
        p = put_s(p, " snd="); p = put_u(p, udiv32(snd_bytes, 192u)); p = put_s(p, "/"); p = put_u(p, udiv32(g_aud_sil, 48u));
    }
    p = put_s(p, " stop="); p = put_s(p, why);
    p = put_s(p, g_wr_err ? " WRITE ERROR\r\n" : "\r\n");
    log_append(line);

    p = put_s(g_status, !frames ? "NO FRAMES " : g_wr_err ? "CARD ERROR (full?) " : "OK ");
    p = put_s(p, path + 14);
    p = put_s(p, " "); p = put_u(p, frames); p = put_s(p, "f ");
    p = put_fps(p, cap_x1000);
    put_s(p, "fps");

    /* Wait for RAW release before returning to idle */
    while (api->key_is_down(KPHB_KEY_RAW) && !api->stop_requested()) api->sleep_ms(20);
}

/* --- Load optional C:\KPHB\MJPEG.INI --- */
#define INI_PATH "C:\\KPHB\\MJPEG.INI"
#define INI_MAX  2048u
static void load_config(void) {
    static char buf[INI_MAX];
    uint32_t h = 0u, sz = 0u;
    if (!api->file_open(INI_PATH, KPHB_O_RDONLY, &h)) return;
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
                } else if (str_eq(p, "prerec_go")) {
                    g_prerec_go = parse_u32(val) ? 1u : 0u;
                } else if (str_eq(p, "prerec_s")) {
                    uint32_t v = parse_u32(val);
                    if (v <= 30u) g_prerec_s = v;
                } else if (str_eq(p, "motion")) {
                    uint32_t v = parse_u32(val);
                    if (v <= 9u) g_motion = v;
                } else if (str_eq(p, "sound")) {
                    g_sound = parse_u32(val) ? 1u : 0u;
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

static int starts_with(const char *s, const char *pre) {
    while (*pre && *s == *pre) { s++; pre++; }
    return !*pre;
}

/* Put the picked preset, quality and pre-record into MJPEG.INI for the next start; every other line stays as it was */
static void save_choice(void) {
    static char in[INI_MAX], out[INI_MAX + 96u];
    uint32_t h = 0u, sz = 0u;
    if (api->file_open(INI_PATH, KPHB_O_RDONLY, &h)) {
        int ok = api->file_size(h, &sz) && sz < sizeof(in) && (!sz || api->file_read(h, in, sz));
        api->file_close(h);
        if (!ok) return;  /* not ours to rewrite */
    }
    in[sz] = 0;
    char *p = put_s(out, "preset=");
    p = put_u(p, g_preset); p = put_s(p, "\r\nquality_pct="); p = put_u(p, g_quality_pct);
    p = put_s(p, "\r\nprerec_s="); p = put_u(p, g_prerec_s);
    p = put_s(p, "\r\nprerec_go="); p = put_u(p, g_prerec_go);
    p = put_s(p, "\r\nmotion="); p = put_u(p, g_motion); p = put_s(p, "\r\n");
    for (const char *l = in; *l;) {
        const char *e = l;
        while (*e && *e != '\n') e++;
        if (*e) e++;
        if (!starts_with(l, "preset=") && !starts_with(l, "quality_pct=") && !starts_with(l, "prerec_s=") &&
            !starts_with(l, "prerec_go=") && !starts_with(l, "motion="))
            for (const char *c = l; c < e; c++) *p++ = *c;
        l = e;
    }
    *p = 0;
    if (!api->file_open(INI_PATH, KPHB_O_CREATE, &h)) return;
    api->file_write(h, out, str_len(out));
    api->file_close(h);
}

/* --- Preset list: GREEN alone (released, INFO not touched: GREEN+INFO is the launcher's combo) --- */
static int green_tap(void) {
    static uint8_t down, combo;
    if (api->key_is_down(KPHB_KEY_GREEN)) {
        if (!down) combo = 0u;
        down = 1u;
        if (api->key_is_down(KPHB_KEY_INFO)) combo = 1u;
        return 0;
    }
    int tap = down && !combo;
    down = 0u;
    return tap;
}

static void list_draw(uint32_t sel, uint32_t q, uint32_t pre, uint32_t go, uint32_t mot) {
    char line[64], *p;
    hud_box(0u, 0u, OSD_W, OSD_H, 0xFF101010u);
    hud_text(16u, 8u, "MJPEG VIDEO: PRESET", 0xFF60C0FFu, 1u);
    for (uint32_t i = 0u; i < N_PRESETS; i++) {
        const mjpeg_preset_t *pr = &PRESETS[i];
        uint32_t y = 28u + i * 30u;
        if (i == sel) hud_box(8u, y, OSD_W - 16u, 30u, 0xFF804010u);
        hud_text(16u, y, pr->name, i == sel ? 0xFFFFFFFFu : 0xFFC0C0C0u, 2u);
        if (i == PRESET_BENCH) continue;
        p = put_u(line, pr->out_w); p = put_s(p, "x"); p = put_u(p, pr->out_h);
        p = put_s(p, "  "); p = put_u(p, udiv32(udiv32(pr->target_kb * q, 100u) * pr->cap_fps_x10, 10240u)); put_s(p, " MB/s");
        hud_text(330u, y, line, i == sel ? 0xFFFFFFFFu : 0xFF909090u, 2u);
    }
    p = put_s(line, "< QUALITY "); p = put_u(p, q); p = put_s(p, "% >   PRE-RECORD ");
    if (pre) { p = put_u(p, pre); put_s(p, mot ? " s MOTION" : go ? " s + ON" : " s"); } else put_s(p, "OFF");
    hud_text(16u, 422u, line, 0xFF80FF80u, 2u);
    hud_text(16u, 458u, "UP/DOWN preset   LEFT/RIGHT quality   INFO pre-record   OK use it   MENU or GREEN cancel", 0xFF909090u, 1u);
    api->dcache_clean(g_osd_fb, OSD_W * OSD_H * 4u);
    api->osd_set_fb((uint32_t)g_osd_fb, OSD_W, OSD_H, KPHB_LCD_PITCH);
}

/* Full-screen list on OSD1 with the stock UI tasks paused, as the launcher menu does. 1 = another preset.
 * Nothing is drawn or taken while the launcher itself holds the pause. */
static int preset_list(void) {
    static const uint8_t keys[] = { KPHB_KEY_UP, KPHB_KEY_DOWN, KPHB_KEY_LEFT, KPHB_KEY_RIGHT, KPHB_KEY_OK, KPHB_KEY_MENU, KPHB_KEY_GREEN, KPHB_KEY_INFO };
    if (!KPHB_HAS(api, camera_pause)) return 0;
    int depth = api->camera_pause(1);
    if (depth != 1) {
        if (depth > 1) api->camera_pause(0);
        return 0;
    }
    uint32_t w, h, pitch, fb = api->osd_get_fb(&w, &h, &pitch), sel = g_preset, q = g_quality_pct, pre = g_prerec_s, go = pre ? g_prerec_go : 0u, mot = g_motion, was = 0xFFu, act = 0u;
    osd0_hide();
    api->printf("[MJPEG] list open\n");
    list_draw(sel, q, pre, go, mot);
    while (!act && !api->stop_requested()) {
        uint32_t now = 0u;
        for (uint32_t i = 0u; i < sizeof(keys); i++) now |= (api->key_is_down(keys[i]) ? 1u : 0u) << i;
        uint32_t hit = now & ~was;
        was = now;
        if (hit & 1u)  sel = sel ? sel - 1u : N_PRESETS - 1u;
        if (hit & 2u)  sel = sel + 1u < N_PRESETS ? sel + 1u : 0u;
        if ((hit & 4u) && q >= 60u)  q -= 10u;
        if ((hit & 8u) && q <= 140u) q += 10u;
        if (hit & 128u) {   /* off, 3, 5, 10 s, 5 s and on until the next RAW, 5 s that a movement saves */
            if (mot) pre = go = mot = 0u;
            else if (go) { pre = 5u; go = 0u; mot = 5u; }
            else if (pre >= 10u) { pre = 5u; go = 1u; }
            else pre = pre < 3u ? 3u : pre < 5u ? 5u : 10u;
        }
        act = (hit >> 4) & 7u;
        if (hit & 143u) list_draw(sel, q, pre, go, mot);
        else if (api->osd_get_fb(0, 0, 0) != (uint32_t)g_osd_fb) api->osd_set_fb((uint32_t)g_osd_fb, OSD_W, OSD_H, KPHB_LCD_PITCH);
        api->sleep_ms(20);
    }
    api->osd_set_fb(fb, w, h, pitch);
    /* the closing key must not reach the stock UI (nor open the list again) */
    for (uint32_t i = 0u, up = 0u; i < 200u && up < 5u; i++) {  /* released for 100 ms; a MENU just let go opened the menu */
        uint32_t held = 0u;
        for (uint32_t j = 0u; j < sizeof(keys); j++) held |= api->key_is_down(keys[j]);
        up = held ? 0u : up + 1u;
        api->sleep_ms(25);
    }
    api->camera_pause(0);
    mem_zero(g_osd_fb, OSD_W * OSD_H * 4u);
    int changed = (act & 1u) && sel != g_preset;
    if ((act & 1u) && (changed || q != g_quality_pct || pre != g_prerec_s || go != g_prerec_go || mot != g_motion)) {
        g_preset = sel; g_quality_pct = q; g_prerec_s = pre; g_prerec_go = go; g_motion = mot;
        save_choice();
    }
    api->printf("[MJPEG] preset -> %u (%s) q=%u%% pre=%us%s%s\n", g_preset, PRESETS[g_preset].name, g_quality_pct, g_prerec_s,
                g_motion ? " motion" : g_prerec_go ? " goes on" : "",
                changed ? "" : " (same)");
    return changed;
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
    g_idx_aud = (uint16_t *)api->alloc((MAX_FRAMES + 1u) * 2u);
    g_osd_fb  = (uint32_t *)api->alloc(OSD_W * OSD_H * 4u);
    if (!g_jpg_raw || !g_wbuf || !g_idx_off || !g_idx_len || !g_idx_aud || !g_osd_fb) {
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
    uint32_t raw_was = 0u, sensor_pending = 0u;
    uint32_t last_hud = 0u;

    uint32_t lv_since = 0u;   /* ticks of LV entry, 0 = not in LV, 1 = diag done */
    uint32_t diag_t0 = 0u, diag_v0 = 0u;  /* vsync sample 1.5 s after LV entry; the diag line 1 s later */
    while (!api->stop_requested()) {
        int lv = in_liveview();
        debug_lv_keep();
        aud_meter_back(0);
        if (!lv) {
            lv_since = 0u;
            g_cap_lva = 0u;  /* SetupAeConfig rewrites the limit at the next LV entry */
            if (osd_on) { osd0_hide(); osd_on = 0; }
            if (sensor_pending) {   /* a preset picked in LV: the sensor switch waits for LV to end */
                apply_preset_sensor_mode(g_preset);
                sensor_pending = 0u;
            }
            lvbm_restore_if_idle();
            /* status screen (1) and the control panel the launcher's INFO opens (28); elsewhere GREEN is the camera's */
            uint32_t gm = get_gui_mode();
            if (green_tap() && (gm == 1u || gm == 28u) && preset_list()) apply_preset_sensor_mode(g_preset);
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

        if (green_tap()) {
            if (preset_list()) {
                sensor_pending = 1u;   /* never retime the sensor under a running LV (it stalled the app in QEMU) */
                put_s(g_status, "Re-enter LV for sensor mode");
            }
            hud_draw(0, has_src ? &src : (lv_frame_src_t *)0, 0u, 0u, 0u, 0u);
            osd_on = 1;
            last_hud = api->ticks_ms();
        }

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
                g_motion_clips = 0u;
                do record_avi_session();   /* a movement ended the clip: armed again */
                while (g_motion_clips && !g_wr_err && in_liveview() && !api->stop_requested());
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
    aud_meter_back(1);
    osd0_hide();
    lv_cap_restore();
    restore_sensor_mode();
    if (g_osd_fb)  api->free(g_osd_fb);
    if (g_idx_aud) api->free(g_idx_aud);
    if (g_idx_len) api->free(g_idx_len);
    if (g_idx_off) api->free(g_idx_off);
    if (g_wbuf)    api->free(g_wbuf);
    if (g_jpg_raw) api->free(g_jpg_raw);
    api->printf("[MJPEG] stopped\n");
}
