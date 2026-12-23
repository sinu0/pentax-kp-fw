/*
 * Runtime Mod Patcher for Pentax KP fw 1.31 (KPHB v1, KPHB_FLAG_SYNC).
 *
 * Reads C:\KPHB\MODS.INI at boot (before GUI, LiveView, Movie, or AF run) and
 * applies runtime patches via the hardware non-cacheable RW DRAM alias at
 * 0xC0000000..0xC1000000 (MMU L1 AP=3, CB=0, verified on QEMU & fw 1.31).
 *
 * No firmware re-flashing needed: flash mods/dump.py once, place this binary
 * at C:\KPHB\AUTOEXEC.BIN, and edit C:\KPHB\MODS.INI on the SD card.
 *
 * Supported MODS.INI keys:
 *   bitrate_factor_pct=150        # 100..200 (150 = x1.5: 31.5/21/12 Mbit/s)
 *   no_25min_limit=1              # lift 1500 s clip cap -> 0x7FFFFFFF (~5.96 h, avoids 0xFFFFFFFF + gop/2 wrap)
 *   zebra_high=235                # 1..255 (stock 254; highlights blink red)
 *   zebra_low=16                  # 0..254 (stock 0=off; shadows blink yellow)
 *   movie_af_speed=1250           # pulses/s (400..2500; stock 800)
 *   movie_af_wobble_pct=75        # % of stock 1275.0 (25..150)
 *   eye_af_side=1                 # live-view face AF with both eyes found: 1 right eye, 2 left eye (stock: the
 *                                 # first eye to peak); falls back to the other eye when the chosen one is missing
 *   usb_normal=1                  # USB as on a stock camera although AUTO_TEST_MODE is set: plugging the cable
 *                                 # into the running camera starts MSC/PTP (Setup menu) instead of "PC DEBUG"
 *   patch32=0xADDR,0xOLD,0xNEW    # generic 32-bit patch (for Q7 AF-C etc.)
 *   patch16=0xADDR,0xOLD,0xNEW    # generic 16-bit patch (for tables)
 *
 * Writes summary log to UART and C:\KPHB\PATCHER.LOG.
 *
 * Stays resident as a record with functions (kphb_mods.h), not a task: the menu's Mods tab and the agent's `mod`
 * command switch mods on and off through it while the camera runs (docs/mods.md "Live switching").
 *
 * Safe mode (docs/mods.md): with the RAM loader and AGENT.KPHB or MENU.KPHB on the card, the patcher creates
 * C:\KPHB\BOOTING before it patches and those resident apps delete it after a stable start. A mark found here means
 * the previous boot never got there: this boot applies no mods, shows "SAFE MODE" in the debug banner and deletes
 * the mark, so the next boot tries the mods again.
 */
#include <stdint.h>
#include "kphb_mods.h"

#define RAM_BASE           0x40000000u
#define RAM_RO_END         0x41000000u
#define RAM_RW_MMU_VA      0xB0000000u  /* mapped via live L1 table 0x01000000 -> PA 0x40000000 (AP=3, CB=0) */
#define RAM_RW_FALLBACK    0xC0000000u  /* L2 flat emulator fallback (when no PL310/MMU) */
#define FW_PL310_BASE      0xF8102000u  /* PL310 CACHE_ID != 0 on real M-7M & QEMU */
#define FW_PL310_CLEAN_INV 0x403124A0u  /* clean+invalidate all PL310 L2 ways (reg 0x7FC) */
#define FW_LOC_CPU         0x403E45F0u  /* loc_cpu / unl_cpu: nested, USR-mode safe (svc 3 / svc 4) */
#define FW_UNL_CPU         0x403E462Cu
#define DEBUG_BANNER_VA    0x40E31370u  /* "DebugMode\0\0\0" (12 B .rodata slot, GUI table 0x40A60C40) */
/* The banner is panel 0x11000c7 (264x48 at 456,384) built in FUN_405b394c, holding box 0x11000c8 and the
 * centred label 0x11000c9; FUN_405b9810 shows the panel when IsDebugMode(). */
#define DEBUG_BOX_FILL     0x40A60C30u  /* GUI table value of box 0x11000c8: fill 6 (dark grey) -> 0 (none) */
#define DEBUG_PANEL_X      0x405B3D70u  /* movw r0, #0x1c8 (456): panel x */
#define DEBUG_PANEL_Y      0x405B3D80u  /* movw r0, #0x180 (384): panel y */

static uint32_t g_rw_base = RAM_RW_FALLBACK;

#define BOOT_MARK          "C:\\KPHB\\BOOTING"

/* Verified fw 1.31 addresses (from mods/ and emu/targets/bitrate.py) */
#define BITRATE_ADDR_0     0x409AAA2Cu  /* movw   r4, #21000 (cond=0xE AL) */
#define BITRATE_ADDR_1     0x409AAA18u  /* movweq r4, #14000 (cond=0x0 EQ) */
#define BITRATE_ADDR_2     0x409AAA24u  /* movweq r4, #8000  (cond=0x0 EQ) */

#define LIMIT_25MIN_0      0x408E7524u  /* 150000000 (1500 s in 10 us units) */
#define LIMIT_25MIN_1      0x408E910Cu  /* 150000000 */
#define LIMIT_25MIN_OLD    150000000u

#define ZEBRA_HIGH_0       0x4052255Cu  /* ldrb r2, [r0] = 0xe5d02000 */
#define ZEBRA_HIGH_1       0x40527260u  /* ldrb r2, [r1] = 0xe5d12000 */
#define ZEBRA_LOW_0        0x40522554u  /* ldrb r3, [r0] = 0xe5d03000 */
#define ZEBRA_LOW_1        0x40527258u  /* ldrb r3, [r1] = 0xe5d13000 */

#define AF_ROW_16_85       0x40AAA740u  /* u16 999 */
#define AF_ROW_18_135      0x40AAA750u  /* u16 1250 */
#define AF_ROW_18_50_A     0x40AAA758u  /* u16 1250 */
#define AF_ROW_18_50_B     0x40AAA760u  /* u16 1250 */
#define AF_DEF_0           0x406CA02Cu  /* movw r5, #1250 */
#define AF_DEF_1           0x406CA0D4u  /* movw r5, #1250 */
#define LV_AF_SCREW_CAP    0x405CA6E8u  /* movweq r6, #7000 (still LV screw-drive cap) */
#define FOCUS_LIMIT_PULSE  0x405C7ED0u  /* movwne r0, #0x7fff (CAF max travel SDM/DC/PLM) */
#define FOCUS_LIMIT_SCREW  0x405C7ED4u  /* movweq r0, #0xffff (CAF max travel screw-drive) */

#define AF_WOBBLE_LIT      0x4091E7B0u  /* float 1275.0f = 0x449f6000 */
#define AFC_HOLD_LOW       0x400850FCu  /* movweq r1, #400  (AF.C hold Low ms) */
#define AFC_HOLD_MED       0x40085108u  /* movweq r1, #800  (AF.C hold Med ms) */
#define AFC_HOLD_HIGH      0x40085114u  /* movweq r1, #1200 (AF.C hold High ms) */
#define AFC_MOT_OFF        0x40085404u  /* add r5, r3, #15  (AF.C motion threshold above W) */
#define AFA_MOVE_THR       0x40055824u  /* mov r3, #13      (AF.A move threshold) */
#define ASTRO_OMEGA_LIT    0x400D07D0u  /* Orbit_calc omega: 7.27220468e-5 rad/s = 0x3898825a */
#define RADIANT_MAT_VA     0x40B766D6u  /* Custom Image Radiant 3x3 Q2.13 ColorMatrix (9 x int16) */
#define MUTED_MAT_VA       0x40B766A0u  /* Custom Image Muted 3x3 Q2.13 ColorMatrix (9 x int16) */
#define CROP_43_W_VA       0x4050756Cu  /* movweq r3, #5312 (ImageResolutionTranslator 4:3 L width) */
#define CROP_43_H_VA       0x40507570u  /* movweq r1, #3984 (ImageResolutionTranslator 4:3 L height) */
#define USB_AUTOTEST_WRAP  0x404E66E8u  /* scheduler's AUTO_TEST_MODE check (4 callers: startup + USB order) */
#define EYE_BOTH_STATUS    0x405CD638u  /* FUN_405cd5ec: movhi r1, #3 (EyeDetectStatus 3 = both eyes) */

static uint32_t arm_movw(uint32_t rd, uint32_t imm16, uint32_t cond) {
    return (cond << 28) | 0x03000000u | (((imm16 >> 12) & 0xFu) << 16)
         | ((rd & 0xFu) << 12) | (imm16 & 0xFFFu);
}

/* Clean+invalidate the L1 D-cache lines of a range (svc #13, USR-mode safe); the caller does the L2 */
static void l1_clean(uint32_t addr, uint32_t len) {
    register uint32_t r0 __asm__("r0") = addr & ~31u;
    register uint32_t r1 __asm__("r1") = len + (addr & 31u) + 32u;
    __asm__ volatile("svc #13" : "+r"(r0), "+r"(r1) :: "memory");
}

/* The A9 L1 I-cache (32 KB, 4-way, 32 B lines, index VA[12:5]) cannot be invalidated from USR mode, and the firmware
 * has no SVC for it. Push the line out instead: run 64 `bx lr` at the same VA modulo 8 KB (random replacement keeps
 * the old line with p = 0.75^64). As mjpeg.c does, seen working on the KP (docs/mjpeg-video.md). Not needed at boot,
 * before the code ran. */
#define SLED_WAYS  64u
static uint32_t g_sled;

static int sled_init(const kphb_api_t *api) {
    if (g_sled || *(const volatile uint32_t *)FW_PL310_BASE == 0u) return 1;   /* no caches: the plain emulator */
    uint32_t raw = (uint32_t)api->alloc(0x2000u * (SLED_WAYS + 1u));   /* never freed: code runs there */
    if (!raw) return 0;
    g_sled = (raw + 0x1FFFu) & ~0x1FFFu;
    for (uint32_t a = g_sled; a < g_sled + 0x2000u * SLED_WAYS; a += 32u) *(volatile uint32_t *)a = 0xE12FFF1Eu;
    api->dcache_clean((const void *)g_sled, 0x2000u * SLED_WAYS);
    return 1;
}

static void icache_evict(uint32_t va) {
    for (uint32_t i = 0; g_sled && i < SLED_WAYS; i++)
        ((void (*)(void))(g_sled + i * 0x2000u + (va & 0x1FE0u)))();
}

static void init_rw_window(const kphb_api_t *api) {
    /* On real Pentax KP M-7M silicon (verified 2026-11-26), PA 0xC0000000 does NOT alias
     * PA 0x40000000 DRAM. However, the live ARMv7-A MMU L1 page table at 0x01000000 is
     * AP=3 (USR RW), and L1[0xB00..0xB0F] are unused AP=0 entries (never cached in TLB).
     * Map VA 0xB0000000..0xB0FFFFFF -> PA 0x40000000..0x40FFFFFF (AP=3, TEX=4, CB=0). */
    uint32_t pl310_id = *(const volatile uint32_t *)FW_PL310_BASE;
    if (pl310_id != 0u && api->mmu_l1_table != 0u) {
        volatile uint32_t *l1 = (volatile uint32_t *)api->mmu_l1_table;
        for (uint32_t i = 0u; i < 16u; i++) {
            l1[0xB00u + i] = ((0x400u + i) << 20) | 0x00004C22u;
        }
        api->dcache_clean((const void *)(api->mmu_l1_table + 0xB00u * 4u), 64u);
        __asm__ volatile("dsb\n\tisb" ::: "memory");
        g_rw_base = RAM_RW_MMU_VA;
        api->printf("[PATCHER] MMU L1 RW window 0x%08x -> PA 0x40000000 (pl310=0x%08x)\n",
                    g_rw_base, pl310_id);
    } else {
        g_rw_base = RAM_RW_FALLBACK;
        api->printf("[PATCHER] flat RW window 0x%08x\n", g_rw_base);
    }
}

static uint32_t to_rw_addr(uint32_t va) {
    if (va >= RAM_BASE && va < RAM_RO_END) {
        return (va - RAM_BASE) + g_rw_base;
    }
    return va;
}

static uint32_t ram_get(uint32_t va, uint32_t len) {
    return len == 2u ? *(volatile uint16_t *)va : *(volatile uint32_t *)va;
}

static void ram_put(uint32_t va, uint32_t len, uint32_t v) {
    if (len == 2u) *(volatile uint16_t *)to_rw_addr(va) = (uint16_t)v;
    else *(volatile uint32_t *)to_rw_addr(va) = v;
}

/* --- Minimal integer division & string / number helpers (freestanding Cortex-A9) --- */

static uint32_t udivmod32(uint32_t n, uint32_t d, uint32_t *rem_out) {
    if (d == 0u) {
        if (rem_out) *rem_out = 0u;
        return 0u;
    }
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= (1u << i);
        }
    }
    if (rem_out) *rem_out = r;
    return q;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++; b++;
    }
    return *a == *b;
}

static uint32_t str_len(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static char *skip_ws(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void trim_end(char *s) {
    uint32_t n = str_len(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
}

static int parse_u32(const char *s, uint32_t *out, const char **endp) {
    while (*s == ' ' || *s == '\t') s++;
    uint32_t base = 10u;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16u;
        s += 2;
    }
    uint32_t v = 0, digits = 0;
    while (*s) {
        uint32_t d;
        if (*s >= '0' && *s <= '9') d = (uint32_t)(*s - '0');
        else if (base == 16u && *s >= 'a' && *s <= 'f') d = (uint32_t)(*s - 'a' + 10);
        else if (base == 16u && *s >= 'A' && *s <= 'F') d = (uint32_t)(*s - 'A' + 10);
        else break;
        v = v * base + d;
        digits++;
        s++;
    }
    if (!digits) return 0;
    *out = v;
    if (endp) *endp = s;
    return 1;
}

/* Append a formatted line to an in-memory log buffer */
typedef struct {
    char *buf;
    uint32_t len;
    uint32_t cap;
} logbuf_t;

static void log_str(logbuf_t *lb, const char *s) {
    while (*s && lb->len + 1u < lb->cap) lb->buf[lb->len++] = *s++;
    lb->buf[lb->len] = '\0';
}

static void log_hex(logbuf_t *lb, uint32_t v) {
    static const char H[] = "0123456789abcdef";
    log_str(lb, "0x");
    for (int i = 28; i >= 0; i -= 4) {
        if (lb->len + 1u < lb->cap) lb->buf[lb->len++] = H[(v >> i) & 0xFu];
    }
    lb->buf[lb->len] = '\0';
}

static void log_dec(logbuf_t *lb, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v > 0) {
        uint32_t rem = 0;
        v = udivmod32(v, 10u, &rem);
        tmp[n++] = (char)('0' + rem);
    }
    while (n > 0 && lb->len + 1u < lb->cap) lb->buf[lb->len++] = tmp[--n];
    lb->buf[lb->len] = '\0';
}

/* --- the mods --- */

static const char *const EYE_CHOICES[]    = {"right", "left"};
static const char *const BANNER_CHOICES[] = {".", "none"};
static const char *const CIM_CHOICES[]    = {"satobi", "harubeni", "katen", "kyushu", "fuyuno", "gold"};
static const char *const MONO_CHOICES[]   = {"std", "hard", "soft", "red", "orange", "yellow"};
static const char *const AFC_CHOICES[]    = {"1:sticky", "2:calm", "3:stock", "4:fast", "5:snappy"};
static const char *const CROP_CHOICES[]   = {"1.3x", "1.7x"};

#define LIVE     KPHB_MOD_LIVE, 0, 0, 0, "", ""
#define BOOT     KPHB_MOD_BOOT, 0, 0, 0, "", ""
#define UNKNOWN  KPHB_MOD_UNKNOWN, 0, 0, 0, "", ""

/* key, label, min, max, step, default (what the menu and Studio offer; mod_words takes wider ranges), choices, is_text,
 * when a change takes effect. tools/mods_ini.py reads this table. */
static kphb_mod_t g_mods[] = {
    {"bitrate_factor_pct",  "Bitrate %",        100,  200, 10,  150, 0, 0, LIVE},
    {"no_25min_limit",      "No 25 min limit",    1,    1,  1,    1, 0, 0, LIVE},
    {"zebra_high",          "Zebra high",       200,  255,  5,  235, 0, 0, LIVE},
    {"zebra_low",           "Zebra low",          0,   64,  4,   16, 0, 0, LIVE},
    {"movie_af_speed",      "Movie AF speed",   400, 2500, 50, 1250, 0, 0, LIVE},
    {"movie_af_wobble_pct", "Movie AF wobble %", 25,  150,  5,   75, 0, 0, LIVE},
    {"lv_af_speed",         "LV AF speed",     5000,12000,500, 9000, 0, 0, LIVE},               /* still LV screw-drive */
    {"focus_limit_pulses",  "Focus Limit pls",  500,16000,500, 3000, 0, 0, LIVE},               /* universal AF limiter */
    {"eye_af_side",         "Eye AF (LV face)",   1,    2,  1,    1, EYE_CHOICES, 0, LIVE},     /* off = stock auto */
    {"afc_sensitivity",     "AF.C Sensitivity",   1,    5,  1,    5, AFC_CHOICES, 0, UNKNOWN},  /* runs on the CC core */
    {"astrotracer_speed_pct","AstroTracer %",    25,  100, 25,   50, 0, 0, UNKNOWN},            /* CC core; 50 = Type 2 half-speed */
    {"custom_image_radiant","Radiant -> KF",      0,    5,  1,    0, CIM_CHOICES, 1, LIVE},     /* 6 KF v1.33 looks */
    {"custom_image_mono",   "Muted -> Mono",      0,    5,  1,    1, MONO_CHOICES, 1, LIVE},    /* K-3 III Mono / filters */
    {"crop_43_mode",        "Crop 4:3 ->",        0,    1,  1,    1, CROP_CHOICES, 1, UNKNOWN}, /* K-3 III 1.3x / 1.7x */
    {"usb_normal",          "USB as stock",       1,    1,  1,    1, 0, 0, BOOT},               /* MSC/PTP instead of "PC DEBUG" */
    {"debug_banner",        "DebugMode label",    0,    1,  1,    0, BANNER_CHOICES, 1, BOOT},  /* text value */
    {"patch32",             "patch32= lines",     0,    0,  0,    0, 0, 1, UNKNOWN},
};
#define N_MODS   (sizeof(g_mods) / sizeof(g_mods[0]))
#define PATCH32  (N_MODS - 1u)
#define NO_MOD   0xFFFFu   /* the safe mode banner: not recorded */

static int mod_set(const kphb_api_t *api, uint32_t i, const char *val);
static int mods_save(const kphb_api_t *api);

static kphb_modrec_t g_rec = { .magic0 = KPHB_MODREC_M0, .magic1 = KPHB_MODREC_M1, .mods = g_mods, .n_mods = N_MODS,
                               .set = mod_set, .save = mods_save };

/* The words of the mod being switched: add32/add16 fill them, commit() writes them. */
static struct { const char *tag; uint32_t va, old, neu, len; } g_pend[16];
static uint32_t g_pn;

static void add(const char *tag, uint32_t va, uint32_t len, uint32_t old, uint32_t neu) {
    if (g_pn >= sizeof(g_pend) / sizeof(g_pend[0])) return;
    g_pend[g_pn].tag = tag;
    g_pend[g_pn].va = va;
    g_pend[g_pn].len = len;
    g_pend[g_pn].old = old;
    g_pend[g_pn++].neu = neu;
}

static void add32(const char *tag, uint32_t va, uint32_t old, uint32_t neu) { add(tag, va, 4u, old, neu); }
static void add16(const char *tag, uint32_t va, uint16_t old, uint16_t neu) { add(tag, va, 2u, old, neu); }

static int expect(uint32_t va, uint32_t got, uint32_t want) {
    if (got == want) return 1;
    g_rec.bad_va = va;
    g_rec.bad_val = got;
    return 0;
}

/* Make the changed words of mod m and g_pend visible to data reads and instruction fetches. */
static void sync_words(uint32_t m, int add_only) {
    for (uint32_t pass = 0; pass < 2u; pass++) {
        for (uint32_t i = 0; i < g_rec.n + g_pn; i++) {
            if (i < g_rec.n && (add_only || g_rec.w[i].mod != m)) continue;
            uint32_t va = i < g_rec.n ? g_rec.w[i].va : g_pend[i - g_rec.n].va;
            if (pass) icache_evict(va);
            else l1_clean(va, 4u);
        }
        if (!pass) {
            ((void (*)(void))FW_PL310_CLEAN_INV)();
            __asm__ volatile("dsb\n\tisb" ::: "memory");
        }
    }
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

/* Mod m's words in RAM become g_pend (none: stock again); add_only: g_pend comes on top (patch32= lines). Every word
 * is checked first and read back after: 1, or 0 with RAM as it was and the reason in g_rec.bad_va. Tasks and
 * interrupts wait while the words and the record change, so nobody sees half a mod. */
static int commit(uint32_t m, int add_only) {
    uint32_t kept = 0, k;
    g_rec.bad_va = g_rec.bad_val = 0;
    for (uint32_t i = 0; i < g_rec.n; i++) {
        if (add_only || g_rec.w[i].mod != m) kept++;
        else if (!expect(g_rec.w[i].va, ram_get(g_rec.w[i].va, g_rec.w[i].len), g_rec.w[i].neu)) return 0;
    }
    if (kept + g_pn > KPHB_MODREC_WORDS) return 0;
    for (uint32_t j = 0; j < g_pn; j++) {
        uint32_t va = g_pend[j].va;
        if (va < RAM_BASE || va >= 0x41300000u || (va & (g_pend[j].len - 1u))) {
            g_rec.bad_va = va;
            return 0;
        }
        uint32_t cur = ram_get(va, g_pend[j].len);
        for (uint32_t i = 0; i < g_rec.n && !add_only; i++)
            if (g_rec.w[i].mod == m && g_rec.w[i].va == va) cur = g_rec.w[i].old;
        if (!expect(va, cur, g_pend[j].old)) return 0;
    }

    ((void (*)(void))FW_LOC_CPU)();
    for (uint32_t i = g_rec.n; i-- > 0u && !add_only;)
        if (g_rec.w[i].mod == m) ram_put(g_rec.w[i].va, g_rec.w[i].len, g_rec.w[i].old);
    for (uint32_t j = 0; j < g_pn; j++) ram_put(g_pend[j].va, g_pend[j].len, g_pend[j].neu);
    ((void (*)(void))FW_UNL_CPU)();
    sync_words(m, add_only);

    int ok = 1;
    for (uint32_t i = 0; ok && i < g_rec.n && !add_only; i++) {
        if (g_rec.w[i].mod != m) continue;
        for (k = 0; k < g_pn && g_pend[k].va != g_rec.w[i].va; k++) {}
        if (k == g_pn) ok = expect(g_rec.w[i].va, ram_get(g_rec.w[i].va, g_rec.w[i].len), g_rec.w[i].old);
    }
    for (uint32_t j = 0; ok && j < g_pn; j++) ok = expect(g_pend[j].va, ram_get(g_pend[j].va, g_pend[j].len), g_pend[j].neu);

    ((void (*)(void))FW_LOC_CPU)();
    if (!ok) {   /* a write did not take: put everything back */
        for (uint32_t j = g_pn; j-- > 0u;) ram_put(g_pend[j].va, g_pend[j].len, g_pend[j].old);
        for (uint32_t i = 0; i < g_rec.n && !add_only; i++)
            if (g_rec.w[i].mod == m) ram_put(g_rec.w[i].va, g_rec.w[i].len, g_rec.w[i].neu);
    } else if (m != NO_MOD) {
        k = 0;
        for (uint32_t i = 0; i < g_rec.n; i++)
            if (add_only || g_rec.w[i].mod != m) g_rec.w[k++] = g_rec.w[i];
        for (uint32_t j = 0; j < g_pn; j++) {
            uint32_t i = 0;   /* a patch32= line on top of another one keeps the first one's stock value */
            while (i < k && !(g_rec.w[i].mod == m && g_rec.w[i].va == g_pend[j].va && g_rec.w[i].len == g_pend[j].len)) i++;
            if (i == k) {
                g_rec.w[k].va = g_pend[j].va;
                g_rec.w[k].old = g_pend[j].old;
                g_rec.w[k].len = (uint16_t)g_pend[j].len;
                g_rec.w[k++].mod = (uint16_t)m;
            }
            g_rec.w[i].neu = g_pend[j].neu;
        }
        g_rec.n = k;
    }
    ((void (*)(void))FW_UNL_CPU)();
    if (!ok) sync_words(m, add_only);
    return ok;
}

static void log_num(logbuf_t *lb, uint32_t len, uint32_t v) {
    if (len == 4u) log_hex(lb, v);
    else log_dec(lb, v);
}

/* commit() at boot, with a line per word in PATCHER.LOG. */
static int commit_logged(const kphb_api_t *api, logbuf_t *lb, uint32_t m, int add_only, uint32_t *ok_cnt, uint32_t *err_cnt) {
    int ok = commit(m, add_only);
    if (!ok) {
        (*err_cnt)++;
        log_str(lb, "ERR "); log_str(lb, m == NO_MOD ? "banner" : g_mods[m].key); log_str(lb, " @"); log_hex(lb, g_rec.bad_va);
        log_str(lb, " holds "); log_hex(lb, g_rec.bad_val); log_str(lb, ": nothing of it applied\r\n");
        api->printf("[PATCHER] %s refused: 0x%08x holds 0x%08x\n", m == NO_MOD ? "banner" : g_mods[m].key, g_rec.bad_va, g_rec.bad_val);
        return 0;
    }
    for (uint32_t j = 0; j < g_pn; j++) {
        (*ok_cnt)++;
        log_str(lb, "OK  "); log_str(lb, g_pend[j].tag); log_str(lb, " @"); log_hex(lb, g_pend[j].va); log_str(lb, " ");
        log_num(lb, g_pend[j].len, g_pend[j].old); log_str(lb, " -> "); log_num(lb, g_pend[j].len, g_pend[j].neu); log_str(lb, "\r\n");
        api->printf("[PATCHER] %s @0x%08x -> 0x%08x\n", g_pend[j].tag, g_pend[j].va, g_pend[j].neu);
    }
    return 1;
}

/* Exact IEEE-754 float32 for (num / 100.0) without VFP (safe when FPEXC.EN=0). */
static uint32_t u32_div100_to_f32(uint32_t x) {
    if (x < 100u) return 0u;
    uint32_t exp = 0u;
    while (exp < 24u && (100u << (exp + 1u)) <= x) exp++;
    uint32_t denom = 100u << exp;
    uint32_t rem = x - denom;
    uint32_t mant = 0u;
    for (int i = 22; i >= 0; i--) {
        rem <<= 1;
        if (rem >= denom) {
            rem -= denom;
            mant |= (1u << i);
        }
    }
    rem <<= 1;
    if (rem > denom || (rem == denom && (mant & 1u))) {
        mant++;
        if (mant == (1u << 23)) {
            mant = 0u;
            exp++;
        }
    }
    return ((127u + exp) << 23) | mant;
}

/* The words of a mod with this MODS.INI value into g_pend; 0: no such mod or value. */
static int mod_words(const char *key, const char *val) {
    uint32_t num = 0;
    g_pn = 0;
    if (str_eq(key, "bitrate_factor_pct") && parse_u32(val, &num, (const char **)0)) {
        if (num >= 100u && num <= 200u) {
            uint32_t b0 = udivmod32(21000u * num + 50u, 100u, (uint32_t *)0);
            uint32_t b1 = udivmod32(14000u * num + 50u, 100u, (uint32_t *)0);
            uint32_t b2 = udivmod32(8000u  * num + 50u, 100u, (uint32_t *)0);
            if (udivmod32(b0 * 10u, 9u, (uint32_t *)0) <= 65535u) {
                add32("bitrate_3star", BITRATE_ADDR_0, arm_movw(4, 21000u, 0xEu), arm_movw(4, b0, 0xEu));
                add32("bitrate_2star", BITRATE_ADDR_1, arm_movw(4, 14000u, 0x0u), arm_movw(4, b1, 0x0u));
                add32("bitrate_1star", BITRATE_ADDR_2, arm_movw(4, 8000u,  0x0u), arm_movw(4, b2, 0x0u));
            }
        }
    } else if (str_eq(key, "no_25min_limit") && parse_u32(val, &num, (const char **)0) && num != 0u) {
        /* 0x7FFFFFFF (~5.96 h): 0xFFFFFFFF wraps 32-bit unsigned in FUN_408e72e8 (0x408e73d8: add r0, r0, r1, lsr #1) */
        add32("no_25min_0", LIMIT_25MIN_0, LIMIT_25MIN_OLD, 0x7FFFFFFFu);
        add32("no_25min_1", LIMIT_25MIN_1, LIMIT_25MIN_OLD, 0x7FFFFFFFu);
    } else if (str_eq(key, "zebra_high") && parse_u32(val, &num, (const char **)0)) {
        if (num >= 1u && num <= 255u) {
            add32("zebra_high_0", ZEBRA_HIGH_0, 0xE5D02000u, arm_movw(2, num, 0xEu));
            add32("zebra_high_1", ZEBRA_HIGH_1, 0xE5D12000u, arm_movw(2, num, 0xEu));
        }
    } else if (str_eq(key, "zebra_low") && parse_u32(val, &num, (const char **)0)) {
        if (num <= 254u) {
            add32("zebra_low_0", ZEBRA_LOW_0, 0xE5D03000u, arm_movw(3, num, 0xEu));
            add32("zebra_low_1", ZEBRA_LOW_1, 0xE5D13000u, arm_movw(3, num, 0xEu));
        }
    } else if (str_eq(key, "movie_af_speed") && parse_u32(val, &num, (const char **)0)) {
        if (num >= 400u && num <= 2500u) {
            uint16_t period = (uint16_t)udivmod32(1000000u, num, (uint32_t *)0);
            add16("af_16_85", AF_ROW_16_85,   999u,  period);
            add16("af_18_135", AF_ROW_18_135,  1250u, period);
            add16("af_18_50a", AF_ROW_18_50_A, 1250u, period);
            add16("af_18_50b", AF_ROW_18_50_B, 1250u, period);
            add32("af_def_0", AF_DEF_0, arm_movw(5, 1250u, 0xEu), arm_movw(5, period, 0xEu));
            add32("af_def_1", AF_DEF_1, arm_movw(5, 1250u, 0xEu), arm_movw(5, period, 0xEu));
        }
    } else if (str_eq(key, "movie_af_wobble_pct") && parse_u32(val, &num, (const char **)0)) {
        if (num >= 25u && num <= 150u) {
            uint32_t fbits = u32_div100_to_f32(1275u * num);
            add32("af_wobble", AF_WOBBLE_LIT, 0x449F6000u, fbits);
        }
    } else if (str_eq(key, "lv_af_speed") && parse_u32(val, &num, (const char **)0)) {
        if (num >= 5000u && num <= 12000u) {
            add32("lv_af_cap", LV_AF_SCREW_CAP, arm_movw(6, 7000u, 0x0u), arm_movw(6, num, 0x0u));
        }
    } else if (str_eq(key, "focus_limit_pulses") && parse_u32(val, &num, (const char **)0)) {
        /* Universal Contrast-AF Focus Limiter (all K-mount lenses: SDM/DC/PLM + screw-drive) */
        if (num >= 500u && num <= 20000u) {
            add32("flim_pulse", FOCUS_LIMIT_PULSE, arm_movw(0, 0x7FFFu, 0x1u), arm_movw(0, num, 0x1u));
            add32("flim_screw", FOCUS_LIMIT_SCREW, arm_movw(0, 0xFFFFu, 0x0u), arm_movw(0, num, 0x0u));
        }
    } else if (str_eq(key, "afc_sensitivity") && parse_u32(val, &num, (const char **)0)) {
        /* K-3 III v2.00 style 5-level AF.C Focus Sensitivity (1=sticky .. 5=snappy) */
        static const struct { uint16_t lo, md, hi; uint8_t mot, afa; } AFC_LVL[5] = {
            {600u, 1200u, 2000u, 20u, 16u},
            {500u, 1000u, 1600u, 18u, 15u},
            {400u,  800u, 1200u, 15u, 13u},
            {300u,  600u,  900u, 12u, 11u},
            {200u,  400u,  600u,  9u,  9u},
        };
        if (num >= 1u && num <= 5u && num != 3u) {
            const uint32_t idx = num - 1u;
            add32("afc_lo", AFC_HOLD_LOW, arm_movw(1,  400u, 0x0u), arm_movw(1, AFC_LVL[idx].lo, 0x0u));
            add32("afc_md", AFC_HOLD_MED, arm_movw(1,  800u, 0x0u), arm_movw(1, AFC_LVL[idx].md, 0x0u));
            add32("afc_hi", AFC_HOLD_HIGH, arm_movw(1, 1200u, 0x0u), arm_movw(1, AFC_LVL[idx].hi, 0x0u));
            add32("afc_mot", AFC_MOT_OFF, 0xE283500Fu, 0xE2835000u | AFC_LVL[idx].mot);
            add32("afa_thr", AFA_MOVE_THR, 0xE3A0300Du, 0xE3A03000u | AFC_LVL[idx].afa);
        }
    } else if (str_eq(key, "astrotracer_speed_pct") && parse_u32(val, &num, (const char **)0)) {
        /* Astrotracer Type 2 / variable starscape speed (25/50/75/100% of omega = 7.27220468e-5 rad/s) */
        uint32_t fbits = 0u;
        if (num == 25u) fbits = 0x3798825Au;       /* 1.81805117e-5 rad/s */
        else if (num == 50u) fbits = 0x3818825Au;  /* 3.63610234e-5 rad/s (Type 2 half-speed) */
        else if (num == 75u) fbits = 0x3864C387u;  /* 5.45415351e-5 rad/s */
        else if (num == 100u) fbits = 0x3898EF6Du; /* 7.29211586e-5 rad/s (exact sidereal 2*pi/86164.09s) */
        if (fbits != 0u) {
            add32("astro_omega", ASTRO_OMEGA_LIT, 0x3898825Au, fbits);
        }
    } else if (str_eq(key, "custom_image_radiant")) {
        /* Backported Pentax KF v1.33 / K-3 III 3x3 Q2.13 ColorMatrix into KP's Radiant slot (all lenses) */
        static const int16_t OLD_RAD[9] = {9622, -1057, -373, -1619, 11017, -1206, -2663, -4563, 15418};
        static const struct { const char *name; int16_t m[9]; } KF_CIM[6] = {
            {"satobi",   {7198,  1159,  -165,  1119,  6130,   943,   810,  1588,  5794}},
            {"harubeni", {8969,  1010, -1787,  -735, 10060, -1133, -1238,  2711,  6719}},
            {"katen",    {9436,  -894,  -350,   154,  9509, -1471,   442,  -821,  8571}},
            {"kyushu",   {8939, -1642,   895,  1247,  5915,  1030,    57,  2165,  5970}},
            {"fuyuno",   {5924,  2000,   268,   325,  7046,   821,   401,  2237,  5554}},
            {"gold",     {7736,   385,    71,  -118,  8011,   299,  -186,   175,  8203}},
        };
        const int16_t *sel_m = (const int16_t *)0;
        for (uint32_t i = 0u; i < 6u; i++) {
            if (str_eq(val, KF_CIM[i].name)) { sel_m = KF_CIM[i].m; break; }
        }
        if (sel_m) {
            for (uint32_t i = 0u; i < 9u; i++) {
                add16("cim_rad", RADIANT_MAT_VA + i * 2u, (uint16_t)OLD_RAD[i], (uint16_t)sel_m[i]);
            }
        }
    } else if (str_eq(key, "crop_43_mode")) {
        /* K-3 III 1.3x (4608x3072) or 1.7x (3520x2352) 3:2 crop mapped onto KP's 4:3 L slot */
        uint32_t cw = 0u, ch = 0u;
        if (str_eq(val, "1.3x")) { cw = 4608u; ch = 3072u; }
        else if (str_eq(val, "1.7x")) { cw = 3520u; ch = 2352u; }
        if (cw != 0u) {
            add32("crop_w", CROP_43_W_VA, arm_movw(3, 5312u, 0x0u), arm_movw(3, cw, 0x0u));
            add32("crop_h", CROP_43_H_VA, arm_movw(1, 3984u, 0x0u), arm_movw(1, ch, 0x0u));
        }
    } else if (str_eq(key, "custom_image_mono")) {
        /* K-3 III Monochrome B&W / Optical Filter 3x3 Q2.13 matrix into KP's Muted slot (0x40B766A0) */
        static const int16_t OLD_MUT[9] = {6016, 1760, 416, 192, 7296, 704, -32, 1568, 6656};
        static const struct { const char *name; int16_t r, g, b; } MONO_P[6] = {
            {"std",    1742, 5859,  591},
            {"hard",   3277, 4506,  409},
            {"soft",   1024, 5120, 2048},
            {"red",    6144, 1843,  205},
            {"orange", 4915, 2867,  410},
            {"yellow", 3686, 4096,  410},
        };
        int found = -1;
        for (int i = 0; i < 6; i++) {
            if (str_eq(val, MONO_P[i].name)) { found = i; break; }
        }
        if (found >= 0) {
            int16_t row[3] = {MONO_P[found].r, MONO_P[found].g, MONO_P[found].b};
            for (uint32_t i = 0u; i < 9u; i++) {
                add16("cim_mono", MUTED_MAT_VA + i * 2u, (uint16_t)OLD_MUT[i], (uint16_t)row[i % 3u]);
            }
        }
    } else if (str_eq(key, "eye_af_side") && parse_u32(val, &num, (const char **)0)) {
        if (num == 1u || num == 2u) {   /* status 1 = right eye only, 2 = left eye only (docs/features.md 6) */
            add32("eye_af_side", EYE_BOTH_STATUS, 0x83A01003u, 0x83A01000u | num);
        }
    } else if (str_eq(key, "usb_normal") && parse_u32(val, &num, (const char **)0) && num == 1u) {
        /* ldr r0,[r0,#4]; b FUN_40416e00 -> mov r0,#0; bx lr: the scheduler takes the stock USB path
         * (SchedulerDispatchControl::BuildSubOrderExternal) instead of BuildSubOrderAutoTest ("PC DEBUG") */
        add32("usb_normal_0", USB_AUTOTEST_WRAP, 0xE5900004u, 0xE3A00000u);
        add32("usb_normal_1", USB_AUTOTEST_WRAP + 4u, 0xEAFCC1C3u, 0xE12FFF1Eu);
    } else if (str_eq(key, "debug_banner")) {
        /* Replace "DebugMode\0\0\0" at 0x40E31370 (up to 11 chars; "none" or "" -> invisible),
         * drop the box behind it and move it to the bottom-right corner */
        uint8_t slot[12];
        for (uint32_t i = 0; i < 12u; i++) slot[i] = 0u;
        if (!str_eq(val, "none")) {
            for (uint32_t i = 0; i < 11u && val[i]; i++) slot[i] = (uint8_t)val[i];
        }
        uint32_t w0 = (uint32_t)slot[0] | ((uint32_t)slot[1] << 8) | ((uint32_t)slot[2] << 16) | ((uint32_t)slot[3] << 24);
        uint32_t w1 = (uint32_t)slot[4] | ((uint32_t)slot[5] << 8) | ((uint32_t)slot[6] << 16) | ((uint32_t)slot[7] << 24);
        uint32_t w2 = (uint32_t)slot[8] | ((uint32_t)slot[9] << 8) | ((uint32_t)slot[10] << 16) | ((uint32_t)slot[11] << 24);
        add32("dbg_banner0", DEBUG_BANNER_VA + 0u, 0x75626544u, w0);
        add32("dbg_banner1", DEBUG_BANNER_VA + 4u, 0x646F4D67u, w1);
        add32("dbg_banner2", DEBUG_BANNER_VA + 8u, 0x00000065u, w2);
        add32("dbg_box", DEBUG_BOX_FILL, 6u, 0u);
        /* Panel to (684,432): "." lands at x 715..717, y 467..472 (QEMU). The label is centred in its
         * on-screen part and is not drawn at all once its text no longer fits (x >= 688 or y > 432). */
        if (slot[1] == 0u) {   /* one char or none; longer text keeps the stock place so it still fits */
            add32("dbg_x", DEBUG_PANEL_X, 0xE30001C8u, 0xE30002ACu);
            add32("dbg_y", DEBUG_PANEL_Y, 0xE3000180u, 0xE30001B0u);
        }
    }
    return g_pn != 0u || (str_eq(key, "afc_sensitivity") && num == 3u);   /* 3 is stock */
}

static void val_copy(char *dst, const char *src) {
    uint32_t i = 0;
    for (; i < sizeof(g_mods[0].val) - 1u && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void val_num(char *dst, uint32_t v) {
    logbuf_t lb = { dst, 0, sizeof(g_mods[0].val) };
    log_dec(&lb, v);
}

/* A value as MODS.INI gets it back: numbers without a comment behind them. */
static void val_norm(const kphb_mod_t *m, char *dst, const char *src) {
    uint32_t num;
    if (!m->is_text && parse_u32(src, &num, (const char **)0)) val_num(dst, num);
    else val_copy(dst, src);
}

/* --- live switching (the record's set and save), in the task of the menu or the agent --- */

static const kphb_api_t *g_api;
static volatile int g_busy;
static uint8_t g_p32_off;   /* the patch32= lines were switched off: save comments them out */

static void enter(const kphb_api_t *api) {
    for (;;) {
        ((void (*)(void))FW_LOC_CPU)();
        int busy = g_busy;
        g_busy = 1;
        ((void (*)(void))FW_UNL_CPU)();
        if (!busy) break;
        api->sleep_ms(10u);
    }
    if (!g_api) init_rw_window(api);
    g_api = api;
}

static int set_one(uint32_t i, const char *val) {
    kphb_mod_t *m = &g_mods[i];
    char v[sizeof(m->val)] = "";
    g_pn = 0;
    if (val) {
        val_norm(m, v, val);
        if (i == PATCH32 || !mod_words(m->key, v)) return -1;
    }
    if (m->live != KPHB_MOD_BOOT) {
        g_rec.bad_va = g_rec.bad_val = 0;
        if (!sled_init(g_api) || !commit(i, 0)) {
            m->failed = 1;
            g_api->printf("[PATCHER] %s refused: 0x%08x holds 0x%08x, nothing changed\n", m->key, g_rec.bad_va, g_rec.bad_val);
            return KPHB_MOD_FAILED;
        }
        m->on = val != 0;
        val_copy(m->now, v);
    }
    m->failed = 0;
    m->want = val != 0;
    if (val) val_copy(m->val, v);
    if (i == PATCH32) g_p32_off = 1;
    return kphb_mod_state(m);
}

static int mod_set(const kphb_api_t *api, uint32_t i, const char *val) {
    enter(api);
    int rc = 0;
    if (i < N_MODS) rc = set_one(i, val);
    else for (uint32_t k = N_MODS; k-- > 0u;) {   /* the patch32= lines first: they may sit on another mod's words */
        int r = set_one(k, (const char *)0);
        if (r > rc) rc = r;
    }
    if (i < N_MODS) api->printf("[PATCHER] live: %s=%s -> state %d\n", g_mods[i].key, val ? val : "off", rc);
    else api->printf("[PATCHER] live: all off -> state %d\n", rc);
    g_busy = 0;
    return rc;
}

/* --- MODS.INI --- */

#define MODS_INI     "C:\\KPHB\\MODS.INI"
#define MODS_HEADER  "# Pentax KP fw 1.31 runtime mods (applied in RAM at boot, zero NAND writes)"

/* The file as a string in a pool block, or 0 (then *size 0: no file, else bad). */
static char *ini_read(const kphb_api_t *api, uint32_t *size) {
    uint32_t fh = 0;
    *size = 0;
    if (!api->file_open(MODS_INI, KPHB_O_RDONLY, &fh)) return (char *)0;
    char *ini = (char *)0;
    int ok = api->file_size(fh, size) && *size <= 16384u;
    if (ok) ini = (char *)api->alloc(*size + 2u);
    if (ini && *size && !api->file_read(fh, ini, *size)) {
        api->free(ini);
        ini = (char *)0;
    }
    api->file_close(fh);
    if (ini) ini[*size] = '\0';
    else if (!*size) *size = 1u;
    return ini;
}

/* The next line, trimmed and cut out of the text, or 0. */
static char *ini_line(char **pp) {
    char *line = *pp, *p = line;
    if (!*p) return (char *)0;
    while (*p && *p != '\n') p++;
    if (*p == '\n') *p++ = '\0';
    *pp = p;
    line = skip_ws(line);
    trim_end(line);
    return line;
}

static uint32_t mod_index(const char *key) {
    uint32_t i = 0;
    while (i < PATCH32 && !str_eq(key, g_mods[i].key)) i++;
    return i;
}

/* Cut "key = value" in two; the value, or 0 for another line. */
static char *ini_split(char *line) {
    char *eq = line;
    while (*eq && *eq != '=') eq++;
    if (*eq != '=') return (char *)0;
    *eq = '\0';
    trim_end(line);
    return skip_ws(eq + 1);
}

/* Write the wanted mods, the others commented out; lines that are not ours are kept. */
static int mods_save(const kphb_api_t *api) {
    enter(api);
    uint32_t size = 0, fh = 0, cap = 0;
    int ok = 0;
    for (uint32_t i = 0; i < PATCH32; i++) cap += str_len(g_mods[i].key) + sizeof(g_mods[i].val) + 4u;
    char *ini = ini_read(api, &size);
    if (!ini && !size) {   /* no file yet */
        ini = (char *)api->alloc(4u);
        if (ini) ini[0] = '\0';
    }
    cap += 2u * size + 256u;   /* every kept line may get a '#' and a \r\n */
    char *mem = ini ? (char *)api->alloc(cap) : (char *)0;
    if (mem) {
        logbuf_t lb = { mem, 0, cap };
        log_str(&lb, MODS_HEADER "\r\n");
        for (uint32_t i = 0; i < PATCH32; i++) {
            if (!g_mods[i].want) log_str(&lb, "#");
            log_str(&lb, g_mods[i].key); log_str(&lb, "="); log_str(&lb, g_mods[i].val); log_str(&lb, "\r\n");
        }
        char *p = ini, *line;
        while ((line = ini_line(&p))) {
            if (!*line || str_eq(line, MODS_HEADER)) continue;
            uint32_t eq = 0, off = *line == '#';
            while (line[eq] && line[eq] != '=') eq++;
            char c = line[eq], *key = line + off;
            line[eq] = '\0';
            int ours = c && mod_index(key) < PATCH32;
            int p32 = c && !off && (str_eq(key, "patch32") || str_eq(key, "patch16"));
            line[eq] = c;
            if (ours) continue;
            if (p32 && g_p32_off) log_str(&lb, "#");
            log_str(&lb, line); log_str(&lb, "\r\n");
        }
        api->file_delete(MODS_INI);
        if (api->file_open(MODS_INI, KPHB_O_CREATE, &fh)) {
            ok = api->file_write(fh, lb.buf, lb.len) != 0;
            api->file_close(fh);
        }
        api->free(mem);
    }
    if (ini) api->free(ini);
    api->printf("[PATCHER] MODS.INI saved (%d)\n", ok);
    g_busy = 0;
    return ok;
}

static int file_exists(const kphb_api_t *api, const char *path) {
    uint32_t h = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    api->file_close(h);
    return 1;
}

void __attribute__((section(".text.entry"))) app_main(const kphb_api_t *api) {
    if (!api || api->version != KPHB_API_VER) return;

    for (uint32_t i = 0; i < PATCH32; i++) {
        kphb_mod_t *m = &g_mods[i];
        if (m->is_text) val_copy(m->val, m->choices[m->def - m->min]);
        else val_num(m->val, (uint32_t)m->def);
    }
    /* Loaded later in the boot, by the menu or the agent (kphb_modrec): no MODS.INI at boot. Then only read the file:
     * its lines wait for the next start, and the boot mark and PATCHER.LOG are the boot's. */
    int late = KPHB_HAS(api, shared) && api->shared && api->shared[KPHB_SH_MODS] > 2u;   /* more than LOADER, PATCHER */

    uint32_t fsz = 0;
    char *ini = ini_read(api, &fsz);
    if (!ini || !fsz) {
        if (ini) api->free(ini);
        api->printf("[PATCHER] no C:\\KPHB\\MODS.INI, or empty or over 16 KB: nothing to apply\n");
        return;
    }
    char *log_mem = (char *)api->alloc(8192u);
    if (!log_mem) {
        api->free(ini);
        return;
    }
    logbuf_t lb = { log_mem, 0, 8192u };
    log_str(&lb, "KPHB Runtime Patcher v2 (fw 1.31)\r\n");

    init_rw_window(api);
    g_api = api;
    log_str(&lb, "RW_BASE "); log_hex(&lb, g_rw_base); log_str(&lb, "\r\n");

    uint32_t ok_cnt = 0, err_cnt = 0;
    /* Safe mode needs someone to clear the mark: only the RAM loader starts AGENT.KPHB / MENU.KPHB */
    uint32_t mh = 0;
    int guarded = !late && KPHB_HAS(api, shared) && api->shared &&
                  (file_exists(api, "C:\\KPHB\\AGENT.KPH") || file_exists(api, "C:\\KPHB\\MENU.KPH") ||   /* 8.3 names first, as the loader */
                   file_exists(api, "C:\\KPHB\\AGENT.KPHB") || file_exists(api, "C:\\KPHB\\MENU.KPHB"));
    int mark = guarded && file_exists(api, BOOT_MARK);
    if (mark && !api->file_delete(BOOT_MARK)) {
        /* a mark nobody can delete (card locked) would keep every boot safe: apply the mods instead */
        log_str(&lb, "SAFE MODE skipped: C:\\KPHB\\BOOTING cannot be deleted (card locked?); mods on\r\n");
        api->printf("[PATCHER] SAFE MODE skipped: C:\\KPHB\\BOOTING cannot be deleted; mods on\n");
    } else if (mark) {   /* one boot without mods, then the next one tries them again */
        log_str(&lb, "SAFE MODE: previous boot did not finish (C:\\KPHB\\BOOTING found); mods off\r\n");
        api->printf("[PATCHER] SAFE MODE: previous boot did not finish (C:\\KPHB\\BOOTING found); mods off\n");
        /* "SAFE MODE" in the status screen's debug banner (the words debug_banner= writes) */
        g_pn = 0;
        add32("dbg_banner0", DEBUG_BANNER_VA + 0u, 0x75626544u, 0x45464153u);
        add32("dbg_banner1", DEBUG_BANNER_VA + 4u, 0x646F4D67u, 0x444F4D20u);
        add32("dbg_banner2", DEBUG_BANNER_VA + 8u, 0x00000065u, 0x00000045u);
        commit_logged(api, &lb, NO_MOD, 0, &ok_cnt, &err_cnt);
        g_rec.safe = 1;   /* the MODS.INI lines below are read, not applied */
    } else if (guarded && api->file_open(BOOT_MARK, KPHB_O_CREATE, &mh)) {
        api->file_close(mh);   /* an empty file: the smallest card write */
    }
    int apply = !late && !g_rec.safe;
    char *p = ini, *key;
    while ((key = ini_line(&p))) {
        int off = *key == '#';
        key += off;
        char *val = *key ? ini_split(key) : (char *)0;
        if (!val) continue;

        uint32_t i = mod_index(key);
        if (i < PATCH32) {
            kphb_mod_t *m = &g_mods[i];
            char v[sizeof(m->val)];
            val_norm(m, v, val);
            int good = mod_words(key, v);
            if (off) {   /* commented out by the menu: the value to offer */
                if (good && !m->want) val_copy(m->val, v);
                continue;
            }
            if (!good && str_eq(v, "0")) continue;   /* no_25min_limit=0 */
            m->want = 1;
            if (good) val_copy(m->val, v);
            else {
                m->failed = 1;
                log_str(&lb, "BAD "); log_str(&lb, key); log_str(&lb, "="); log_str(&lb, val); log_str(&lb, ": no such value, ignored\r\n");
            }
            if (!good || !apply) continue;
            m->failed = !commit_logged(api, &lb, i, 0, &ok_cnt, &err_cnt);
            if (!m->failed) {
                m->on = 1;
                val_copy(m->now, v);
            }
        } else if (!off && str_eq(key, "movie_progressive")) {
            /* retired 2026-11-29: 1080p50/60 is twice the encoder's rate and hangs recording (docs/movie-progressive.md) */
            log_str(&lb, "movie_progressive: retired, ignored (hangs 1080 recording)\r\n");
        } else if (!off && (str_eq(key, "patch32") || str_eq(key, "patch16"))) {
            const char *c1 = (const char *)0, *c2 = (const char *)0;
            uint32_t addr = 0, oldv = 0, newv = 0;
            if (parse_u32(val, &addr, &c1) && *c1 == ',' &&
                parse_u32(c1 + 1, &oldv, &c2) && *c2 == ',' &&
                parse_u32(c2 + 1, &newv, (const char **)0)) {
                kphb_mod_t *m = &g_mods[PATCH32];
                int half = str_eq(key, "patch16");
                m->want = 1;
                if (!apply) continue;
                g_pn = 0;
                if (half) add16("patch16", addr, (uint16_t)oldv, (uint16_t)newv);
                else add32("patch32", addr, oldv, newv);
                if (commit_logged(api, &lb, PATCH32, 1, &ok_cnt, &err_cnt)) m->on = 1;   /* a refused line leaves the others */
                else m->failed = 1;
            }
        }
    }

    log_str(&lb, "TOTAL ok="); log_dec(&lb, ok_cnt);
    log_str(&lb, " err="); log_dec(&lb, err_cnt); log_str(&lb, "\r\n");
    api->printf("[PATCHER] done: ok=%u err=%u%s\n", ok_cnt, err_cnt, late ? " (loaded after the start)" : "");

    uint32_t lh = 0;
    if (!late) {
        api->file_delete("C:\\KPHB\\PATCHER.LOG");  /* CREATE keeps the old tail when the new log is shorter */
        if (api->file_open("C:\\KPHB\\PATCHER.LOG", KPHB_O_CREATE, &lh)) {
            api->file_write(lh, lb.buf, lb.len);
            api->file_close(lh);
        }
    }

    api->free(ini);
    api->free(log_mem);
}
