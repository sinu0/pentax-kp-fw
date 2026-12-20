/*
 * Pentax KP Live USB Control Agent (AGENT.KPHB, resident, zero-flash RAM-only).
 *
 * Gives the PC full, fast control over the running camera over USB PTP (PID 0x017f, never MSC):
 *   1. Starts ExtComApp's PTP session (order 0x19 = PTP, +0x93 = 2, 16 MB PtpExtendBuffer, USB class 3)
 *      on a dedicated task while GuiApp keeps running (live view, shooting, menus all keep working).
 *   2. Auto-connects when a USB cable is plugged into the running camera (sw_usb / 0x409c2b4c) and
 *      cleanly tears down (FUN_40559ba4 + FUN_40559dac) when unplugged, ready for reconnects.
 *   3. Registers custom KPHB PTP operations (0x9F00..0x9F0A) directly into the stock PtpInstanceHolder
 *      in RAM (0x4104cfdc + 4), working alongside stock PTP and Pentax Vendor Mode (Image Transmitter):
 *        0x9F00 KPHB_INFO      (dir=2) binary status struct (uptime, GUI mode, LCD layers, USB, log seq)
 *        0x9F01 KPHB_PEEK      (dir=2) read RAM/MMIO (P1=addr, P2=len, up to 4 MB single-shot)
 *        0x9F02 KPHB_POKE      (dir=1) write RAM + cache sync (P1=addr, P2=flags; uses MMU RW window)
 *        0x9F03 KPHB_CMD       (dir=1) run agent / shell / key / dial / setting / app commands
 *        0x9F04 KPHB_CMD_RES   (dir=2) read command output (P1=offset, P2=max_len)
 *        0x9F05 KPHB_FS_LS     (dir=2) list directory at active path (C:\, A:\, B:\, E:\)
 *        0x9F06 KPHB_FS_PATH   (dir=1) set active path (P1=0 set, 1 delete, 2 mkdir, 3 stat)
 *        0x9F07 KPHB_FS_READ   (dir=2) read file chunk (P1=offset, P2=len; resp P1=total_size)
 *        0x9F08 KPHB_FS_WRITE  (dir=1) write file chunk (P1=mode 0:create/1:append, P2=offset)
 *        0x9F09 KPHB_LOG       (dir=2) read live firmware UART/Log/printf ring buffer (P1=since_seq)
 *        0x9F0A KPHB_FRAME     (dir=2) live LV NV12 (full or half size) + OSD0/OSD1 in one transfer (hash cache, RLE)
 *   4. Keeps C:\KPHB\AGENT.IN -> C:\KPHB\AGENT.OUT file polling for QEMU & fallback compatibility.
 *   5. QEMU only: serves the same PTP containers over the emulator link (hostlink_enabled(); inert on the real KP).
 */
#include <stdint.h>
#include "kphb_api.h"

/* --- Verified fw 1.31 addresses --- */
#define FW_ACRE_TSK         0x40326ECCu
#define FW_EXT_TSK          0x40316B74u
#define FW_DEL_TSK          0x403272F4u
#define FW_KEY_EMULATE      0x40A57538u   /* (id, val): keys 0..52, fd=0x2c, rd=0x2d, md=0x0e, sfd=0x2f */
#define FW_SHELL_EXEC       0x4073E4E4u   /* int Shell_ExecuteLine(const char *line) */
#define FW_USB_DETECT       0x409C2B4Cu   /* int USB_Detect(void) -> 1 if sw_usb (0x1a) active */
#define FW_GET_FILESVC      0x4073F0C0u   /* GetFileService() -> *(ret + 0x10) = FileSystemService* */
#define FW_FS_FIND_FIRST    0x40703598u   /* (fs, dir, pattern, attr, find_ctx) -> ok */
#define FW_FS_FIND_NEXT     0x40703640u   /* (fs, find_ctx) -> ok */
#define FW_FS_FIND_CLOSE    0x407036B8u   /* (fs, find_ctx) */
#define FW_FIND_INFO_INIT   0x404F4E00u   /* FileEntryInfo ctor (+0x18 inside 0x44-byte find_ctx) */
#define FW_FIND_INFO_DTOR   0x404F4E64u   /* FileEntryInfo dtor */

#define FW_EXTCOM_FACTORY   0x41000534u   /* *(+4) = ExtComApp* */
#define FW_EXTCOM_VTABLE    0x40E2BBD4u
#define FW_EXTCOM_NAME_LIT  0x40559D00u
#define FW_EXTCOM_SESSION   0x40559FB4u   /* ExtComApp session loop (start + event loop) */
#define FW_EXTCOM_STOP_REQ  0x40559BA4u   /* ExtComApp stop request (sets +0x96, signals +0x78) */
#define FW_EXTCOM_STOP_FIN  0x40559DACu   /* ExtComApp teardown (stops OpSvc/UsbSvc, frees 16MB buf) */
#define EXTCOM_ORDER_PTP    0x19u         /* 0x19 = PTP (PID 017f, +0x93=2, 16MB extend buf); NEVER 0x17/0x18 (MSC) */

#define FW_PTP_FACTORY      0x4104CFDCu   /* +0x04 holder, +0x10 fileSvc, +0x18 rxBuf, +0x1c txBuf,
                                             +0x30 rxData, +0x34 resp, +0x38 sendData, +0x3c recvData */
#define FW_PTP_OP_CTOR      0x4069F334u   /* PtpOperation::Ctor(op) */
#define FW_PTP_OP_SET_DEPS  0x4069F37Cu   /* (op, buf, resp, rxData, fileSvc, sendOrRecvData) */
#define FW_PTP_OP_REG       0x40A07EE0u   /* (holder, opcode, op, dir) -> 1 */
#define FW_PTP_OP_FIND      0x40A07DD0u   /* (holder, opcode) -> op* or 0 */
#define FW_PTP_SET_RESP     0x4069F3E4u   /* PtpOperation::SetResponse(op, code) */
#define FW_PTP_DIR2_EXEC    0x40A2AA38u   /* PtpOperationSend::Execute (dir=2) */
#define FW_PTP_DIR2_PRE     0x40A2AAF4u   /* bx lr */
#define FW_PTP_DIR1_EXEC    0x40A2AB24u   /* PtpOperationRecv::Execute (dir=1) */
#define FW_PTP_DIR1_PRE     0x40A2AB98u   /* bx lr */

#define FW_GUI_FACTORY      0x4101FDE0u   /* *(+4) = GuiApp*, *(GuiApp+0xac) = GuiModeManager* */
#define FW_GUI_ACTIVE_MODE  0x406ED14Cu   /* uint GuiModeManager::GetActiveModeId(mgr) */

#define FW_SETTING_FACTORY  0x4105C808u   /* *(+4) = SettingDataService* */
#define FW_SETTING_SYNC     0x4072FE70u   /* (svc) */
#define FW_SETTING_GET      0x40731F34u   /* (svc, id, 0xff) -> val */
#define FW_SETTING_SET      0x407305ECu   /* (svc, id, val, 0xff) */

#define FW_UART_CTRL        0x41081F30u   /* +0x14: u8 polled_mode (1=direct FIFO, 0=ring 0x4107ff20) */
#define FW_UART_RING        0x4107FF20u   /* +0x04 wpos (0..0x1fff), +0x08 used, +0x10 char buf[0x2000] */
#define FW_LOG_CTRL         0x41026540u   /* +0x08: Log ring header ptr (0x413b0000) */
#define FW_PL310_BASE       0xF8102000u
#define FW_PL310_CLEAN_INV  0x403124A0u

/* Hardware JPEG encoder service (JpegCodecPipeService / JpegCodecService) */
#define FW_GET_BACKEND_PIPE 0x403F1800u   /* GetBackendPipeline() -> *(ret + 0x18) = JpegCodecPipeService* */
#define FW_MBOX_SEND        0x4072FDCCu   /* (pipe + 8, &msg, prio=2) */
#define FW_MSG_INIT         0x40946FF8u   /* Message ctor: sets msg[0] vtable, zeroes msg[1..4] */
#define FW_EFLG_CREATE      0x40740E74u   /* int EventFlag::Create_2(eflg, init_ptn) */
#define FW_EFLG_SET         0x40741084u   /* bool EventFlag::Set(eflg, set_ptn) */
#define FW_EFLG_CLEAR       0x407410ECu   /* bool EventFlag::Clear(eflg, clr_ptn) */
#define FW_EFLG_WAIT_OR     0x40741154u   /* bool EventFlag::WaitOr_2(eflg, wait_ptn, *flgptn, timeout_ms) */
#define FW_CHG_PRI          0x40327060u   /* ER chg_pri(ID tskid=0 TSK_SELF, PRI tskpri) */
#define FW_GET_PRI          0x40331F0Cu   /* ER get_pri(ID tskid, short *p_tskpri) */
#define FW_GET_TID          0x40316954u   /* void get_tid(short *p_tskid) */
#define FW_TCB_TABLE_LIT    0x403272E4u   /* chg_pri literal: REALOS TCB table (0x44 B per task id) */
#define FW_TCB_MAXID_LIT    0x403272D8u   /* chg_pri literal: -> int16 highest task id */
#define FW_NAME_EXTXFER     0x40A25184u   /* "ExtTransferSvc" (Task object +0x18 name pointer) */
#define FW_JCS_ENCODE       0x40508AC4u   /* JpegCodecService::EncodeProcess(jcs, listener, cfg) — 1-pass mutex-locked */
#define FW_JCS_FINISH       0x405092D8u   /* JpegCodecService stop + mutex unlock */
#define JPEG_OP_ENCODE      0x00C00001u   /* fallback 3-pass rate-controlled HW JPEG encode */

/* CameraInformationServiceFactory (for zero-overhead 28-byte telemetry piggyback in KPHB_FRAME) */
#define FW_CAM_INFO_REG     0x41049D84u
#define FW_CAM_INFO_VT      0x40E2AF58u
#define FW_VT_MODE          0x40E1CBD0u
#define FW_VT_AE            0x40E167B4u
#define FW_VT_BATT          0x40E2A464u
#define FW_VT_HORIZ         0x40E2BA0Cu
#define FW_VT_SR            0x40E2C224u

/* LCD registers (for KPHB_INFO screenshot metadata) */
#define LCD_MAIN            0x200C4000u
#define LCD_OSD0            0x200C6000u
#define LCD_OSD1            0x200C7000u
#define MMIO32(a)           (*(const volatile uint32_t *)(a))

/* Custom KPHB PTP opcodes (0x9F00..0x9F0A) */
#define OP_KPHB_INFO        0x9F00u
#define OP_KPHB_PEEK        0x9F01u
#define OP_KPHB_POKE        0x9F02u
#define OP_KPHB_CMD         0x9F03u
#define OP_KPHB_CMD_RES     0x9F04u
#define OP_KPHB_FS_LS       0x9F05u
#define OP_KPHB_FS_PATH     0x9F06u
#define OP_KPHB_FS_READ     0x9F07u
#define OP_KPHB_FS_WRITE    0x9F08u
#define OP_KPHB_LOG         0x9F09u
#define OP_KPHB_FRAME       0x9F0Au

/* PTP response codes */
#define PTP_OK              0x2001u
#define PTP_GENERAL_ERR     0x2002u
#define PTP_ACCESS_DENIED   0x200Fu
#define PTP_INVALID_PARAM   0x201Du
#define PTP_BUSY            0x2019u

#define CMD_PATH            "C:\\KPHB\\AGENT.IN"
#define RES_PATH            "C:\\KPHB\\AGENT.OUT"

#define RAM_BASE            0x40000000u
#define RAM_RO_END          0x41000000u
#define RAM_RW_MMU_VA       0xB0000000u
#define RAM_RW_FALLBACK     0xC0000000u

typedef struct { uint32_t tskatr, exinf, task, itskpri, stksz, stk; } t_ctsk_t;

static const kphb_api_t *api;
static uint32_t g_rw_base = RAM_RW_FALLBACK;
static int g_rw_inited;

/* --- Minimal libc helpers (freestanding) --- */
static void mem_copy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static void mem_zero(void *dst, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = 0;
}

/* n words in 32-byte ldm/stm bursts: the LCD layers are written by the GUI and read by the display DMA, and a word
 * loop over them costs one bus access per word (the KP's 67 ms per LV frame); a burst moves 8 words at once. */
static void copy_words(uint32_t *d, const uint32_t *s, uint32_t n) {
    for (; n >= 8u; n -= 8u)
        __asm__ volatile("ldmia %0!, {r3-r6, r8-r11}\n\tstmia %1!, {r3-r6, r8-r11}"
                         : "+r"(s), "+r"(d) :: "r3", "r4", "r5", "r6", "r8", "r9", "r10", "r11", "memory");
    while (n--) *d++ = *s++;
}

/* One OSD row is read in bursts into this cached buffer, then hashed or encoded from there (w <= 1024) */
static uint32_t g_row[1024];

static const uint32_t *osd_row(uint32_t sa, uint32_t w) {
    copy_words(g_row, (const uint32_t *)sa, w);
    return g_row;
}

static uint32_t fnv_words(uint32_t hs, const uint32_t *s, uint32_t n) {
    while (n--) hs = (hs ^ *s++) * 0x01000193u;   /* FNV-1a over 32-bit words */
    return hs;
}

static uint32_t str_len(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static int streq(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static char to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int starts_with_ci(const char *s, const char *pre) {
    while (*pre) {
        if (to_upper(*s++) != to_upper(*pre++)) return 0;
    }
    return 1;
}

static int contains_fwdc_root(const char *path) {
    /* Refuse any path with a component named FWDC* (also "C:\\FWDC232B.BIN\\" with a trailing separator) */
    if (starts_with_ci(path, "FWDC")) return 1;
    for (const char *p = path; *p; p++) {
        if ((*p == '\\' || *p == '/') && starts_with_ci(p + 1, "FWDC")) return 1;
    }
    return 0;
}

static int contains_ci(const char *s, const char *sub) {
    for (; *s; s++) {
        const char *a = s, *b = sub;
        while (*b && to_upper(*a) == to_upper(*b)) a++, b++;
        if (!*b) return 1;
    }
    return 0;
}

static int shell_cmd_safe(const char *line) {
    /* Defense in depth: block shell commands that could touch NAND, flash, EEPROM, calibration, or erase all media */
    static const char *const blocked_pre[] = {
        "MED_NF", "MED_MW", "MED_MRW", "MED_MINIT", "MED_DEL", "MED_FW", "MED_FP",
        "MED_RM", "MED_COPY", "MED_UTEST", "MED_DMTEST",
        "SYS_WRITE", "SYS_VENDOR", "SYS_CC", "SYS_CRASH",
    };
    static const char *const blocked_sub[] = {
        "FORMAT", "FWUP", "NAND", "EEPROM", "FLASH",
    };
    while (*line == ' ' || *line == '\t') line++;
    for (uint32_t i = 0; i < sizeof(blocked_pre) / sizeof(blocked_pre[0]); i++) {
        if (starts_with_ci(line, blocked_pre[i])) return 0;
    }
    /* Check only the command token (first word) for dangerous substrings */
    char tok[48];
    uint32_t n = 0;
    while (line[n] && line[n] != ' ' && line[n] != '\t' && n < sizeof(tok) - 1u) {
        tok[n] = line[n];
        n++;
    }
    tok[n] = 0;
    for (uint32_t i = 0; i < sizeof(blocked_sub) / sizeof(blocked_sub[0]); i++) {
        if (contains_ci(tok, blocked_sub[i])) return 0;
    }
    return 1;
}

static int path_write_ok(const char *path) {
    if (!path || !path[0]) return 0;
    /* Only allow writes/deletes on SD card (C:\...) and never FWDC* firmware files */
    if (!(to_upper(path[0]) == 'C' && path[1] == ':' && path[2] == '\\')) return 0;
    if (contains_fwdc_root(path)) return 0;
    return 1;
}

/* --- MMU RW window & cache sync (for KPHB_POKE into 0x40xxxxxx) --- */
static void init_rw_window(void) {
    if (g_rw_inited) return;
    g_rw_inited = 1;
    uint32_t pl310_id = MMIO32(FW_PL310_BASE);
    if (pl310_id != 0u && api->mmu_l1_table != 0u) {
        volatile uint32_t *l1 = (volatile uint32_t *)api->mmu_l1_table;
        for (uint32_t i = 0u; i < 16u; i++) {
            l1[0xB00u + i] = ((0x400u + i) << 20) | 0x00004C22u;
        }
        api->dcache_clean((const void *)(api->mmu_l1_table + 0xB00u * 4u), 64u);
        __asm__ volatile("dsb\n\tisb" ::: "memory");
        g_rw_base = RAM_RW_MMU_VA;
    } else {
        g_rw_base = RAM_RW_FALLBACK;
    }
}

static void cache_sync_range(uint32_t addr, uint32_t len) {
    if (!len) return;
    register uint32_t r0 __asm__("r0") = addr & ~31u;
    register uint32_t r1 __asm__("r1") = len + (addr & 31u) + 32u;
    __asm__ volatile("svc #13" : "+r"(r0), "+r"(r1) :: "memory");
    ((void (*)(void))FW_PL310_CLEAN_INV)();
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

/* Range-only L1+PL310 cache invalidation for DMA->CPU buffers (avoids flushing the entire PL310 L2!) */
static void cache_inv_dma_range(uint32_t addr, uint32_t len) {
    if (!len) return;
    uint32_t start = addr & ~31u;
    uint32_t size = (len + (addr & 31u) + 31u) & ~31u;
    {
        register uint32_t r0 __asm__("r0") = start;
        register uint32_t r1 __asm__("r1") = size;
        __asm__ volatile("svc #13" : "+r"(r0), "+r"(r1) :: "memory");
    }
    if (MMIO32(FW_PL310_BASE) != 0u) {
        volatile uint32_t *inv_pa = (volatile uint32_t *)(FW_PL310_BASE + 0x770u);
        for (uint32_t a = start, end = start + size; a < end; a += 32u) {
            *inv_pa = a;
        }
        *(volatile uint32_t *)(FW_PL310_BASE + 0x730u) = 0u;  /* PL310 Cache Sync */
        __asm__ volatile("dsb" ::: "memory");
        register uint32_t r0 __asm__("r0") = start;
        register uint32_t r1 __asm__("r1") = size;
        /* SVC 11: pure L1 D-cache invalidate by MVA (DCIMVAC, 0x01004464) so no dirty line overwrites DMA */
        __asm__ volatile("svc #11" : "+r"(r0), "+r"(r1) :: "memory");
    }
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

static int addr_peek_ok(uint32_t a, uint32_t n) {
    if (!n || a + n < a) return 0;
    if (a >= 0x40000000u && a + n <= 0x80000000u) return 1;  /* DRAM (1 GB) */
    if (a >= 0x18000000u && a + n <= 0x30000000u) return 1;  /* SoC MMIO (DISP, DMA, etc.) */
    if (a >= 0xD0000000u && a + n <= 0xD1000000u) return 1;  /* Chip-top / GPIO / PMU */
    if (a >= 0xF8000000u && a + n <= 0xF8200000u) return 1;  /* A9 SCU / GIC / PL310 */
    if (a >= 0x01000000u && a + n <= 0x01004000u) return 1;  /* MMU L1 table */
    return 0;
}

static int addr_poke_ok(uint32_t a, uint32_t n, uint32_t flags) {
    if (!n || a + n < a) return 0;
    if (a >= 0x40000000u && a + n <= 0x80000000u) return 1;  /* DRAM */
    if ((flags & 2u) && a >= 0x200C0000u && a + n <= 0x200D0000u) return 1;  /* LCD MMIO opt-in */
    return 0;
}

static int look_apply(const char *path);   /* LOOK.BIN engine, further down */
static int look_sets_ready(void);
#define TONE_PATH       "C:\\KPHB\\TONE.BIN"   /* 16385 x u16 LE = 32770 bytes */
#define TONE_SLOT       0x41055678u
#define TONE_VTABLE     0x40E12560u
#define TONE_TABLE      0x40B90CACu
#define TONE_N          16385u
#define TONE_FLAG1      (0xC4u + 0x56u)
#define TONE_FLAG2      (0x11Cu + 0x56u)
static uint32_t tone_obj(void);   /* tone post-curve, further down */
static int tone_flags(uint32_t P, int on);
static int tone_table_inv(void);
static int tone_table_file(const char *path);
static int g_film_on, g_film_last, g_film_stock;   /* film looks, further down */
static int rom_dump(uint32_t a, uint32_t n, uint32_t *first);   /* boot-ROM window reader, further down */
static void lut_cmd(const char *a1, const char *a2);   /* residual 3D LUT on stills, further down */
static void lut_boot(void);
static void style_cmd(const char *a1, const char *a2);    /* look set + strength, further down */
static int style_matrix(void);
static void style_boot(void);

/* --- Live firmware Log() ring mirror (reads stock ring at *(0x41026540 + 8), ZERO code patches!) --- */
#define LOG_RING_SIZE  32768u
#define LOG_RING_MASK  (LOG_RING_SIZE - 1u)
static uint8_t  g_log_ring[LOG_RING_SIZE];
static volatile uint32_t g_log_seq;       /* total ASCII bytes ever mirrored */
static uint32_t g_fwlog_pos;
static int      g_fwlog_synced;

static void log_push_char(uint8_t c) {
    g_log_ring[g_log_seq & LOG_RING_MASK] = c;
    g_log_seq++;
}

static void log_push_str(const char *s) {
    while (*s) log_push_char((uint8_t)*s++);
}

static void log_push_u32(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    log_push_str(b + i);
}

/* Lines from other tasks (KPHB_FRAME runs in the PTP task at 15, above app_main at 16): log_push_char is not atomic, so
 * they go through this one-slot mailbox and app_main copies them into the ring. A line is dropped while the slot is full. */
static char g_diag[192];
static uint32_t g_diag_len;
static volatile uint32_t g_diag_full;

static void diag_str(const char *s) {
    while (*s && g_diag_len < sizeof(g_diag) - 1u) g_diag[g_diag_len++] = *s++;
}

static void diag_u32(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    diag_str(b + i);
}

static int diag_begin(void) {
    if (g_diag_full) return 0;
    g_diag_len = 0;
    return 1;
}

static void diag_end(void) {
    g_diag[g_diag_len] = 0;
    __asm__ volatile("dmb" ::: "memory");
    g_diag_full = 1;
}

static void diag_drain(void) {   /* app_main only */
    if (!g_diag_full) return;
    __asm__ volatile("dmb" ::: "memory");
    log_push_str(g_diag);
    __asm__ volatile("dmb" ::: "memory");
    g_diag_full = 0;
}

static uint32_t ring_add(uint32_t p, uint32_t d, uint32_t rsz) {
    p += d;
    while (p >= rsz) p -= rsz;
    return p;
}

static void uart_ring_drain(void) {
    const volatile uint32_t *hdr = *(const volatile uint32_t *const volatile *)(FW_LOG_CTRL + 8u);
    if (!hdr) return;
    uint32_t wpos = hdr[1];
    uint32_t rsz  = hdr[2];
    const volatile uint8_t *buf = (const volatile uint8_t *)hdr[4];
    if (!buf || rsz < 64u || rsz > 0x40000u || wpos >= rsz) return;
    if (!g_fwlog_synced) {
        g_fwlog_synced = 1;
        /* Start from 0 if buffer has not wrapped yet, else current wpos */
        g_fwlog_pos = (hdr[0] <= wpos && buf[wpos] == 0u) ? 0u : wpos;
    }
    uint32_t p = g_fwlog_pos;
    uint32_t guard = 0;
    while (p != wpos && guard < rsz) {
        uint8_t kind = buf[p];
        if (kind == 0u) {
            /* Type 0 entry (FUN_407415fc): 12-byte header + NUL-terminated formatted string */
            uint32_t avail = (wpos >= p) ? (wpos - p) : (rsz - p + wpos);
            if (avail < 13u) break;
            uint32_t ts = (uint32_t)buf[ring_add(p, 4u, rsz)]
                        | ((uint32_t)buf[ring_add(p, 5u, rsz)] << 8)
                        | ((uint32_t)buf[ring_add(p, 6u, rsz)] << 16)
                        | ((uint32_t)buf[ring_add(p, 7u, rsz)] << 24);
            uint32_t q = ring_add(p, 12u, rsz);
            uint32_t slen = 0;
            int found_nul = 0;
            while (slen < 512u && q != wpos) {
                if (buf[q] == 0u) { found_nul = 1; break; }
                q = ring_add(q, 1u, rsz);
                slen++;
            }
            if (!found_nul) break;
            log_push_char('[');
            log_push_u32(ts);
            log_push_str("] ");
            q = ring_add(p, 12u, rsz);
            uint8_t last = 0;
            for (uint32_t i = 0; i < slen; i++) {
                last = buf[q];
                log_push_char(last);
                q = ring_add(q, 1u, rsz);
            }
            if (last != '\n') log_push_char('\n');
            p = ring_add(q, 1u, rsz);
            guard += 13u + slen;
        } else if (kind == 1u) {
            /* Type 1 entry: fixed 0x30 bytes */
            uint32_t avail = (wpos >= p) ? (wpos - p) : (rsz - p + wpos);
            if (avail < 0x30u) break;
            p = ring_add(p, 0x30u, rsz);
            guard += 0x30u;
        } else {
            /* Out of sync: resync to current wpos */
            p = wpos;
            break;
        }
    }
    g_fwlog_pos = p;
}

/* --- Firmware status helpers --- */
static uint32_t get_gui_mode_id(void) {
    uint32_t gui = *(const volatile uint32_t *)(FW_GUI_FACTORY + 4u);
    if (!gui) return 0xFFFFFFFFu;
    uint32_t mgr = *(const volatile uint32_t *)(gui + 0xACu);
    if (!mgr) return 0xFFFFFFFFu;
    return ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr);
}

/* The firmware's SettingDataService has 0x2F8 one-byte settings (0..0x1AD per user mode, 0x1AE..0x2F7 common;
 * FUN_40732860 loops to 0x2F8) and FUN_407305ec writes *(base + id) without a range check. */
#define SETTING_COUNT       0x2F8u

static uint32_t get_setting(uint32_t id) {
    if (id >= SETTING_COUNT) return 0xFFFFFFFFu;
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0xFFFFFFFFu;
    /* Do NOT call FW_SETTING_SYNC (0x4072FE70): unlocked 22.7 KB memcpy into svc+0x18 while GUI/AF run */
    return ((uint32_t (*)(uint32_t, uint32_t, uint32_t))FW_SETTING_GET)(svc, id, 0xFFu);
}

static int set_setting(uint32_t id, uint32_t val) {
    if (id >= SETTING_COUNT || val > 0xFFu) return 0;
    uint32_t svc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (!svc) return 0;
    /* FW_SETTING_SET updates both svc+0x18 and *(svc+0x10) for this single ID */
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_SETTING_SET)(svc, id, val, 0xFFu);
    return 1;
}

/* --- USB PTP lifecycle on the running camera --- */
static uint32_t g_extcom;
static volatile int g_usb_state;        /* 0 idle, 1 starting/running, 2 stopping */
static volatile int g_usb_tid;
static volatile int g_ptp_tid;        /* task that runs KPHB_FRAME (PTP), 0 = not seen yet */
static int g_ptp_pri0, g_ptp_cr;      /* its priority before the boost, chg_pri result */
static void *g_usb_stk;
static volatile int g_usb_auto = 1;     /* auto-start on cable plug, auto-stop on unplug */
static volatile int g_usb_seen_cable;   /* whether sw_usb was observed high in current session */
static volatile int g_ptp_registered;

static uint32_t find_extcom(void) {
    uint32_t p = *(const volatile uint32_t *)(FW_EXTCOM_FACTORY + 4u);
    if (p && *(const volatile uint32_t *)p == FW_EXTCOM_VTABLE) return p;
    for (uint32_t a = 0x42000000u; a < 0x44000000u; a += 4u) {
        const volatile uint32_t *w = (const volatile uint32_t *)a;
        if (w[0] == FW_EXTCOM_VTABLE && w[0x38 / 4] == FW_EXTCOM_NAME_LIT) return a;
    }
    return 0;
}

static int register_ptp_ops(void);
static void fswrite_close_leftover(void);
static int run_ptp_selftest(void);

static void usb_task(uint32_t exinf) {
    /* Register custom KPHB PTP opcodes (idempotent) before bringing USB up */
    register_ptp_ops();
    /* Order 0x19 = PTP (PID 0x017f, +0x93 = 2, PtpExtendBufferCreate 16MB, USB class 3).
     * NEVER 0x17 or 0x18 (those are HS/FS MSC and would expose raw SD blocks while running). */
    *(volatile uint32_t *)(exinf + 0xCu) = EXTCOM_ORDER_PTP;
    api->printf("[AGENT] USB PTP session start (ExtComApp 0x%08x, order 0x%02x)\n",
                exinf, EXTCOM_ORDER_PTP);
    ((void (*)(uint32_t))FW_EXTCOM_SESSION)(exinf);
    api->printf("[AGENT] USB PTP session teardown\n");
    ((void (*)(uint32_t, int))FW_EXTCOM_STOP_FIN)(exinf, 0);
    fswrite_close_leftover();
    api->printf("[AGENT] USB PTP session ended\n");
    g_usb_state = 0;
    ((void (*)(void))FW_EXT_TSK)();
}

static int usb_start(void) {
    if (g_usb_state == 1) return -1;
    if (g_usb_state == 2) return -5;
    if (!g_extcom) g_extcom = find_extcom();
    if (!g_extcom) return -2;
    g_ptp_tid = 0;   /* a new USB session makes new ExtOprationSvc/ExtTransferSvc tasks at 18/22: boost them again */
    /* Reap previous dormant task & stack if any (free stack only if del_tsk confirmed dormant) */
    if (g_usb_tid > 0) {
        if (((int (*)(int))FW_DEL_TSK)(g_usb_tid) == 0) {
            g_usb_tid = 0;
            if (g_usb_stk) {
                api->free(g_usb_stk);
                g_usb_stk = 0;
            }
        } else {
            g_usb_stk = 0;   /* keep leaked stack rather than freeing a live task's stack */
        }
    } else if (g_usb_stk) {
        api->free(g_usb_stk);
        g_usb_stk = 0;
    }
    register_ptp_ops();
    g_usb_stk = api->alloc(0x4000u);
    if (!g_usb_stk) return -3;
    static t_ctsk_t c;
    c.tskatr  = 2u;   /* TA_ACT */
    c.exinf   = g_extcom;
    c.task    = (uint32_t)usb_task;
    c.itskpri = 16u;  /* ExtComApp's own priority */
    c.stksz   = 0x4000u;
    c.stk     = (uint32_t)g_usb_stk;
    g_usb_seen_cable = api->key_is_down(0x1Au) ? 1 : 0;
    g_usb_state = 1;
    int tid = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&c);
    if (tid <= 0) {
        g_usb_state = 0;
        api->free(g_usb_stk);
        g_usb_stk = 0;
        return -4;
    }
    g_usb_tid = tid;
    return tid;
}

static int usb_stop(void) {
    if (g_usb_state != 1 || !g_extcom) return 0;
    g_usb_state = 2;
    api->printf("[AGENT] USB PTP stop requested\n");
    ((void (*)(uint32_t))FW_EXTCOM_STOP_REQ)(g_extcom);
    /* Wait up to 3 s for usb_task to exit and tear down */
    for (int i = 0; i < 60 && g_usb_state != 0; i++) {
        api->sleep_ms(50);
    }
    if (g_usb_state == 0 && g_usb_tid > 0) {
        api->sleep_ms(10);   /* let usb_task finish ext_tsk() before del_tsk() */
        if (((int (*)(int))FW_DEL_TSK)(g_usb_tid) == 0) {
            g_usb_tid = 0;
            if (g_usb_stk) {
                api->free(g_usb_stk);
                g_usb_stk = 0;
            }
        }
    }
    return (g_usb_state == 0) ? 1 : -1;
}

/* usbstop/usbstart sent over PTP: bit 0 stop, bit 1 start, run 500 ms after the command (the reply is out) */
static int g_in_ptp;
static volatile int g_usb_defer;
static uint32_t g_usb_defer_at;

static void usb_deferred_tick(void) {
    if (!g_usb_defer || (int32_t)(api->ticks_ms() - g_usb_defer_at) < 0) return;
    int d = g_usb_defer;
    g_usb_defer = 0;
    if (d & 1) api->printf("[AGENT] deferred usbstop rc %d\n", usb_stop());
    if (d & 2) api->printf("[AGENT] deferred usbstart rc %d\n", usb_start());
}

/* --- Command engine (used by both KPHB_CMD over PTP and AGENT.IN file fallback) --- */
static const struct { const char *name; uint8_t id; } keys[] = {
    {"ok", 0}, {"left", 1}, {"right", 2}, {"up", 3}, {"down", 4}, {"info", 5}, {"live", 6}, {"afareasel", 7},
    {"afmode", 8}, {"erase", 9}, {"raw", 10}, {"afmdsel", 11}, {"lock", 12}, {"movie", 13}, {"md", 14},
    {"flpop", 16}, {"iso", 19}, {"xvavset", 20}, {"preview", 23}, {"usb", 26}, {"green", 29}, {"afstart", 30},
    {"swr", 31}, {"self", 32}, {"sws", 33}, {"menu", 34}, {"main", 35}, {"fd", 44}, {"rd", 45}, {"sfd", 47},
    {"disp", 49}, {"light", 50}, {"gps", 51}, {"door", 52},
};

#define RES_CAP 16384u
static char res[RES_CAP];
static uint32_t rlen;

static void out(const char *s) {
    while (*s && rlen < RES_CAP - 1u) res[rlen++] = *s++;
}

static void out_n(const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n && rlen < RES_CAP - 1u; i++) res[rlen++] = s[i];
}

static void out_hex(uint32_t v, int digits) {
    char b[9];
    for (int i = digits - 1; i >= 0; i--, v >>= 4) b[i] = "0123456789abcdef"[v & 15u];
    b[digits] = 0;
    out(b);
}

static void out_dec(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    out(b + i);
}

static void out_sdec(int32_t v) {
    if (v < 0) { out("-"); out_dec((uint32_t)(-v)); }
    else { out_dec((uint32_t)v); }
}

static char *word(char **p) {
    while (**p == ' ' || **p == '\t') (*p)++;
    char *w = *p;
    while (**p && **p != ' ' && **p != '\t') (*p)++;
    if (**p) *(*p)++ = 0;
    return w;
}

static int number(const char *s, uint32_t *v) {
    uint32_t n = 0, base = 10;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16, s += 2;
    if (!*s) return 0;
    for (; *s; s++) {
        uint32_t d = (*s >= '0' && *s <= '9') ? (uint32_t)(*s - '0')
                   : (*s >= 'a' && *s <= 'f') ? (uint32_t)(*s - 'a' + 10)
                   : (*s >= 'A' && *s <= 'F') ? (uint32_t)(*s - 'A' + 10) : 99u;
        if (d >= base) return 0;
        n = n * base + d;
    }
    *v = neg ? (uint32_t)(-(int32_t)n) : n;
    return 1;
}

static int key_id(const char *name) {
    for (uint32_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (streq(name, keys[i].name)) return keys[i].id;
    return -1;
}

static int key_emu(int id, uint32_t val) {
    return ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)((uint32_t)id, val & 0xFFu);
}

/* The mode dial (md, 0x0e) and the smart function dial (sfd, 0x2f) are positions: the CC's record for them (types 4
 * and 5 in FUN_400d2220) stays in force until 0xFF and masks the physical dial, while fd/rd counts delete themselves.
 * So the agent keeps a remote md/sfd position only until the physical dial moves: it watches the raw key-matrix rows
 * the CC's MatrixSwitchService keeps (FUN_400d3958: vtable 0x4011c954 and 0x4011c990, rows 0..3 at +9; row 3 bits 4..7
 * the mode dial, row 2 bits 0..2 the smart function dial; QEMU: 0x7ffdc164, in the CC's heap at the top of DRAM) and
 * ends the record (0xFF) when they change. Without that object the position is ended at once (no lasting override). */
#define CC_MATRIX_VT        0x4011C954u
static const volatile uint8_t *g_cc_rows;
static int g_cc_rows_tried;
static struct { int id; uint8_t row, mask, raw; } g_dial_held[2] = { {-1, 3, 0xF0, 0}, {-1, 2, 0x07, 0} };

static void find_cc_rows(void) {
    if (g_cc_rows_tried) return;
    g_cc_rows_tried = 1;
    const volatile uint32_t *l1 = (const volatile uint32_t *)api->mmu_l1_table;
    if (!l1) return;
    for (uint32_t sec = 0x7FFu; sec >= 0x7F0u; sec--) {
        if ((l1[sec] & 3u) != 2u) continue;   /* only 1 MB sections the firmware maps: never touch unmapped RAM */
        for (uint32_t a = sec << 20, e = a + 0x100000u; a < e; a += 4u) {
            const volatile uint32_t *w = (const volatile uint32_t *)a;
            if (w[0] == CC_MATRIX_VT && w[1] == CC_MATRIX_VT + 0x3Cu && a + 0x24u <= e) {
                g_cc_rows = (const volatile uint8_t *)(a + 9u);
                return;
            }
        }
    }
}

static void dial_watch(void) {
    for (uint32_t i = 0; i < 2u; i++) {
        if (g_dial_held[i].id < 0) continue;
        if (!g_cc_rows || (g_cc_rows[g_dial_held[i].row] & g_dial_held[i].mask) != g_dial_held[i].raw) {
            key_emu(g_dial_held[i].id, 0xFFu);
            api->printf("[AGENT] dial 0x%02x: physical dial moved, emulation ended\n", (uint32_t)g_dial_held[i].id);
            g_dial_held[i].id = -1;
        }
    }
}

/* --- Frame-path diagnostics for the real camera (read-only): `framebench`, `osdstat` --- */
static volatile uint32_t g_bench_sink;
static uint32_t g_diag_row[1024];   /* not g_row: the PTP task may be building a frame meanwhile */

static const uint32_t *diag_row(uint32_t sa, uint32_t w) {
    copy_words(g_diag_row, (const uint32_t *)sa, w);
    return g_diag_row;
}

static int layer_ok(uint32_t sa, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp) {
    return sa && w && h && w <= 1024u && h <= 768u && pitch >= w * bpp && !((sa | pitch) & 3u);
}

/* ms for 8 hashed reads of `rows` rows of `words` words: word by word (the proto v2 agent's loop) or in bursts */
static uint32_t bench_read(uint32_t sa, uint32_t words, uint32_t rows, uint32_t pitch, int burst) {
    uint32_t t0 = api->ticks_ms(), hs = 0x811C9DC5u;
    for (uint32_t pass = 0; pass < 8u; pass++) {
        for (uint32_t y = 0, a = sa; y < rows; y++, a += pitch) {
            if (burst) {
                hs = fnv_words(hs, diag_row(a, words), words);
            } else {
                const volatile uint32_t *v = (const volatile uint32_t *)a;
                for (uint32_t x = 0; x < words; x++) hs = (hs ^ v[x]) * 0x01000193u;
            }
        }
    }
    g_bench_sink = hs;
    return api->ticks_ms() - t0;
}

static uint32_t osd0_regs(uint32_t *w, uint32_t *h, uint32_t *pitch) {
    uint32_t sz = MMIO32(LCD_OSD0 + 0x400u);
    *w = sz & 0xFFFFu;
    *h = sz >> 16;
    *pitch = MMIO32(LCD_OSD0 + 0x4C0u);
    return (MMIO32(LCD_OSD0 + 0x540u) & 1u) ? MMIO32(LCD_OSD0 + 0x440u) : 0u;
}

static uint32_t hw_jpeg_encode_lv(uint32_t ysa, uint32_t csa, uint32_t w, uint32_t h,
                                  uint32_t pitch, uint8_t *dst, uint32_t dst_cap, uint32_t target_sz);

static int crash_test(int fw);

static void run_line(char *line) {
    char *p = line;
    char *cmd = word(&p);
    if (!*cmd || *cmd == '#') return;

    /* `shell <rest of line>` executes any safe stock firmware debug shell command & captures printf stdout */
    if (streq(cmd, "shell")) {
        while (*p == ' ' || *p == '\t') p++;
        out("shell ");
        if (!*p) {
            out("err missing command\r\n");
            return;
        }
        if (!shell_cmd_safe(p)) {
            out("err blocked unsafe command\r\n");
            return;
        }
        /* Temporarily redirect UART output into the 8 KB RAM ring (0x4107ff20) so all printf()
         * calls inside the shell command are captured without waiting on UART TX IRQs. */
        volatile uint8_t  *uart_polled = (volatile uint8_t *)(FW_UART_CTRL + 0x14u);
        volatile uint32_t *uart_hdr    = (volatile uint32_t *)FW_UART_RING;
        const volatile uint8_t *uart_buf = (const volatile uint8_t *)(FW_UART_RING + 0x10u);
        uint8_t old_polled = *uart_polled;
        uint32_t saved_rpos = uart_hdr[0];
        uint32_t saved_wpos = uart_hdr[1];
        uint32_t saved_used = uart_hdr[2];
        uart_hdr[0] = 0;
        uart_hdr[1] = 0;
        uart_hdr[2] = 0;
        *uart_polled = 0;
        int rc = ((int (*)(const char *))FW_SHELL_EXEC)(p);
        uint32_t cap_len = uart_hdr[1];
        if (cap_len > 0x2000u) cap_len = 0x2000u;
        static char sh_cap[8192];
        for (uint32_t i = 0; i < cap_len; i++) {
            sh_cap[i] = (char)uart_buf[i];
        }
        uart_hdr[0] = saved_rpos;
        uart_hdr[1] = saved_wpos;
        uart_hdr[2] = saved_used;
        *uart_polled = old_polled;
        out("rc ");
        out_sdec(rc);
        out("\r\n");
        out_n(sh_cap, cap_len);
        if (rlen && res[rlen - 1u] != '\n') out("\r\n");
        return;
    }

    char *a1 = word(&p), *a2 = word(&p), *a3 = word(&p);
    uint32_t v = 0, n = 0;
    int k;
    out(cmd);
    out(" ");
    if (streq(cmd, "crashtest")) {
        /* `crashtest [fw]`: a throwaway task reads address 0x34 (in agent code, or with `fw` inside a firmware function)
         * so the exception catcher can be checked: the task is parked, [CRASH] lines and C:\KPHB\CRASH.TXT follow */
        int t = crash_test(streq(a1, "fw"));
        out(t > 0 ? "ok task " : "err ");
        out_dec((uint32_t)(t > 0 ? t : -t));
        out("\r\n");
        return;
    }
    if (streq(cmd, "pri")) {
        /* `pri [N [TID]]`: the PTP (KPHB_FRAME) task's priority; N (4..22) changes it live, for feed experiments */
        if (g_ptp_tid <= 0) {
            out("err no frame seen yet\r\n");
            return;
        }
        /* `pri N TID`: any other task (e.g. ExtTransferSvc), found from the host in the REALOS TCB table */
        int tid = (number(a2, &n) && n > 0u && n < 512u) ? (int)n : g_ptp_tid;
        int r = 0;
        short was = (short)g_ptp_pri0;   /* the PTP task: its priority before the boost */
        if (tid != g_ptp_tid) ((int (*)(int, short *))FW_GET_PRI)(tid, &was);
        if (number(a1, &v) && v >= 4u && v <= 22u) r = ((int (*)(int, int))FW_CHG_PRI)(tid, (int)v);
        short pri = 0;
        ((int (*)(int, short *))FW_GET_PRI)(tid, &pri);
        out("tid ");
        out_dec((uint32_t)tid);
        out(" was ");
        out_dec((uint32_t)was);
        out(" boost_ret ");
        out_hex((uint32_t)g_ptp_cr, 8);
        out(" set_ret ");
        out_hex((uint32_t)r, 8);
        out(" now ");
        out_dec((uint32_t)pri);
        out("\r\n");
        return;
    }
    if (streq(cmd, "id")) {
        out(a1);
    } else if (streq(cmd, "kphb")) {
        /* where the loader put the modules this power cycle: shared=ADDR NAME=BASE+SIZE ... */
        const volatile uint32_t *sh = KPHB_HAS(api, shared) ? api->shared : 0;
        if (!sh) {
            out("err no shared words (old loader)");
        } else {
            out("kphb shared=0x");
            out_hex((uint32_t)sh, 8);
            for (uint32_t i = 0; i < sh[KPHB_SH_MODS] && i < KPHB_SH_MAX_MODS; i++) {
                const volatile uint32_t *m = &sh[KPHB_SH_MOD0 + 4u * i];
                char nm[9];
                for (uint32_t k = 0; k < 8u; k++) nm[k] = (char)(m[k / 4u] >> (8u * (k % 4u)));
                nm[8] = 0;
                out(" ");
                out(nm);
                out("=0x");
                out_hex(m[2], 8);
                out("+");
                out_dec(m[3]);
            }
        }
    } else if (streq(cmd, "ping")) {
        out("ok ");
        out_dec(api->ticks_ms());
        out(" mode=");
        out_dec(get_gui_mode_id());
        out(" usb=");
        out_dec((uint32_t)g_usb_state);
        out(" ptp=");
        out_dec((uint32_t)g_ptp_registered);
    } else if (streq(cmd, "sleep") && number(a1, &v) && v <= 60000u) {
        api->sleep_ms(v);
        out("ok");
    } else if ((streq(cmd, "press") || streq(cmd, "hold") || streq(cmd, "release")) && (k = key_id(a1)) >= 0) {
        /* The CC's key emulation (KeyEmulate, FUN_400d1f34 adds, FUN_400d2220 applies each scan): 0 = down (the
         * switch-block bit is 0 while pressed; swr also drives P0.5 low), 1 = up, 0xFF = end, the hardware owns the
         * key again. A 0 or 1 stays in force until 0xFF: it masks the physical key, and a swr left on 0 is a full
         * press held for ever (the GUI stuck on mode 259; docs/kp-shots.md "Shutter over PTP"). So release is up,
         * then end: the CC applies each value for 3 scans before it takes the next. */
        int rc = 0;
        if (!streq(cmd, "release")) rc = key_emu(k, 0u);
        if (streq(cmd, "press")) api->sleep_ms(number(a2, &v) && v <= 10000u ? v : 150u);
        if (!streq(cmd, "hold")) {
            rc |= key_emu(k, 1u);
            api->sleep_ms(30u); /* let CC scan see the UP edge cleanly before 0xFF removes the record */
            rc |= key_emu(k, 0xFFu);
        }
        out(rc ? "err rejected " : "ok ");
        out(a1);
    } else if (streq(cmd, "dial") && *a1 && number(a2, &v)) {
        int did = streq(a1, "fd") ? 0x2c : streq(a1, "rd") ? 0x2d
                : streq(a1, "md") ? 0x0e : streq(a1, "sfd") ? 0x2f : -1;
        if (did < 0) {
            out("err bad dial");
        } else {
            int rc = key_emu(did, v & 0xFFu);
            out(rc ? "err rejected " : "ok ");
            out(a1);
            out(" ");
            out_sdec((int32_t)v);
            if (did == 0x0e || did == 0x2f) {   /* a position: held until the physical dial moves */
                uint32_t i = did == 0x2f;
                find_cc_rows();
                g_dial_held[i].id = -1;
                if ((v & 0xFFu) == 0xFFu) {
                    out(" (physical dial)");
                } else if (rc || !g_cc_rows) {
                    if (!rc) api->sleep_ms(300);   /* the DC takes it, then the physical position is back */
                    key_emu(did, 0xFFu);
                    out(" (ended: no CC matrix rows)");
                } else {
                    g_dial_held[i].raw = g_cc_rows[g_dial_held[i].row] & g_dial_held[i].mask;
                    g_dial_held[i].id = did;
                    out(" (until the physical dial moves)");
                }
            }
        }
    } else if (streq(cmd, "setting") && *a1 && number(a2, &v)) {
        if (streq(a1, "get")) {
            uint32_t val = get_setting(v);
            out("ok 0x");
            out_hex(val, 8);
            out(" (");
            out_dec(val);
            out(")");
        } else if (streq(a1, "set") && number(a3, &n)) {
            int ok = set_setting(v, n);
            out(ok ? "ok" : "err");
        } else {
            out("err args");
        }
    } else if (streq(cmd, "pause") && number(a1, &v)) {
        int rc = KPHB_HAS(api, camera_pause) ? api->camera_pause(v ? 1 : 0) : -1;
        out("rc ");
        out_sdec(rc);
    } else if (streq(cmd, "run") && *a1) {
        int rc = KPHB_HAS(api, exec_kphb) ? api->exec_kphb(a1) : -1;
        out("rc ");
        out_sdec(rc);
    } else if (streq(cmd, "spawn") && *a1) {
        int rc = KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(a1) : -1;
        out("rc ");
        out_sdec(rc);
    } else if (g_in_ptp && (streq(cmd, "usbstart") || streq(cmd, "usbstop"))) {
        /* over PTP the session cannot end while its own op waits for this reply: run it from the agent loop after */
        g_usb_defer |= streq(cmd, "usbstop") ? 1 : 2;
        g_usb_defer_at = api->ticks_ms() + 500u;
        out("ok deferred");
    } else if (streq(cmd, "usbstart")) {
        int rc = usb_start();
        out(rc > 0 ? "ok task " : "err ");
        out_dec((uint32_t)(rc > 0 ? rc : -rc));
        if (g_extcom) {
            api->sleep_ms(300);
            out(" ord=0x");
            out_hex(*(const volatile uint32_t *)(g_extcom + 0xCu), 2);
            out(" 92=");
            out_dec(*(const volatile uint8_t *)(g_extcom + 0x92u));
            out(" 93=");
            out_dec(*(const volatile uint8_t *)(g_extcom + 0x93u));
            out(" ptp=");
            out_dec((uint32_t)g_ptp_registered);
        }
    } else if (streq(cmd, "usbstop")) {
        int rc = usb_stop();
        out(rc >= 0 ? "ok " : "err ");
        out_sdec(rc);
    } else if (streq(cmd, "usbauto") && number(a1, &v)) {
        g_usb_auto = v ? 1 : 0;
        out("ok ");
        out_dec((uint32_t)g_usb_auto);
    } else if (streq(cmd, "ptptest")) {
        int rc = run_ptp_selftest();
        out(rc == 0 ? "ok all 11 ops" : "err ");
        if (rc != 0) out_sdec(rc);
    } else if (streq(cmd, "peek") && number(a1, &v) && (!*a2 || number(a2, &n))) {
        if (!*a2) n = 4;
        if (n > 256u || !addr_peek_ok(v, n)) {
            out("err range");
        } else {
            out("ok");
            for (uint32_t i = 0; i < n; i++) {
                if (!(i & 15u)) { out("\r\n  "); out_hex(v + i, 8); out(":"); }
                out(" ");
                out_hex(((const volatile uint8_t *)v)[i], 2);
            }
        }
    } else if (streq(cmd, "romtail")) {
        /* romtail [addr [len]]: copy boot-ROM bytes (0x12000000..0x12020000) to C:\ROMTAIL.BIN, 4 KiB at a time, each
         * chunk appended before the next is read, so a bus hang keeps everything read before it. Read only. */
        uint32_t ra = 0x12010000u, rn = 0x10000u, f4[4] = {0, 0, 0, 0};
        if (*a1) number(a1, &ra);
        if (*a2) number(a2, &rn);
        if ((ra & 3u) || (rn & 3u) || !rn || ra < 0x12000000u || rn > 0x20000u || ra > 0x12020000u || rn > 0x12020000u - ra) {
            out("err range");
        } else {
            int rc = rom_dump(ra, rn, f4);
            out(rc >= 0 ? "ok " : "err ");
            out_sdec(rc);
            out(" first");
            for (int i = 0; i < 4; i++) { out(" "); out_hex(f4[i], 8); }
        }
    } else if (streq(cmd, "look")) {
        /* look [path]: apply LOOK.BIN (or the named file) now; the boot path applies LOOK.BIN by itself: ok words N | err ... */
        if (!look_sets_ready()) {
            out("err sets not ready");
        } else {
            int cnt = look_apply(*a1 ? a1 : "C:\\KPHB\\LOOK.BIN");
            if (cnt > 0) { out("ok words "); out_dec((uint32_t)cnt); } else out("err see LOOK.LOG");
        }
    } else if (streq(cmd, "style")) {
        /* style [stock|film|modern|adobe|kf [strength 0..100]]: ok set S pct P; kept in C:\KPHB\STYLE.CFG */
        style_cmd(a1, a2);
    } else if (streq(cmd, "film")) {
        /* film [reload]: ok on N preset P handled H stock S */
        if (streq(a1, "reload")) g_film_last = -1;
        out("ok on "); out_dec((uint32_t)g_film_on);
        out(" preset "); out_dec(*(const volatile uint8_t *)0x410848F6u);
        out(" handled "); out_sdec(g_film_last);
        out(" stock "); out_dec((uint32_t)g_film_stock);
    } else if (streq(cmd, "tone")) {
        /* tone [on|off|inv|file [path]]: gamma post-curve, see tone_* below;
         * reply ok f1 f2 T[1] T[16] T[16384] obj P g0 gamma0[1,8,16,32,64,128] | err ... */
        uint32_t P = tone_obj();
        int rc = 0;
        if (!P) {
            out("err obj");
        } else {
            if (streq(a1, "on") || streq(a1, "off")) rc = tone_flags(P, streq(a1, "on"));
            else if (streq(a1, "inv")) rc = tone_table_inv();
            else if (streq(a1, "file")) rc = tone_table_file(*a2 ? a2 : TONE_PATH);
            else if (*a1) rc = -2;
            if (rc == -2) out("err arg");
            else if (rc < 0) out("err file");
            else {
                const volatile uint16_t *t = (const volatile uint16_t *)TONE_TABLE;
                out("ok ");
                out_hex(*(const volatile uint8_t *)(P + TONE_FLAG1), 2); out(" ");
                out_hex(*(const volatile uint8_t *)(P + TONE_FLAG2), 2); out(" ");
                out_dec(t[1]); out(" "); out_dec(t[16]); out(" "); out_dec(t[16384]);
                const volatile uint8_t *g = (const volatile uint8_t *)(P + 0xE48u + 0x10u);   /* gamma0 of GammaService */
                out(" obj "); out_hex(P, 8); out(" g0");
                for (int i = 0; i < 6; i++) { out(" "); out_dec(g[(i == 0) ? 1 : (4u << i)]); }
            }
        }
    } else if (streq(cmd, "lut")) {
        /* lut [on|off|master on|off|file [path]|log|bench [rows]|swap 0|1|gate still|any]: see lut_* below */
        lut_cmd(a1, a2);
    } else if (streq(cmd, "poke32") && number(a1, &v) && number(a2, &n)) {
        if ((v & 3u) != 0u || !addr_poke_ok(v, 4u, 2u)) {
            out("err range");
        } else {
            init_rw_window();
            uint32_t dst = (v >= RAM_BASE && v < RAM_RO_END) ? ((v - RAM_BASE) + g_rw_base) : v;
            *(volatile uint32_t *)dst = n;
            if (v >= RAM_BASE && v < 0x80000000u) cache_sync_range(v, 4u);
            out("ok 0x");
            out_hex(*(const volatile uint32_t *)v, 8);
        }
    } else if (streq(cmd, "framebench")) {
        /* 8 reads of OSD1 and of the LV Y plane, word by word vs 32-byte bursts (the KP's real per-byte cost) */
        uint32_t w = 0, h = 0, pitch = 0, sa = api->osd_get_fb(&w, &h, &pitch);
        if (layer_ok(sa, w, h, pitch, 4u)) {
            out("osd1 words ");
            out_dec(bench_read(sa, w, h, pitch, 0));
            out(" ms bursts ");
            out_dec(bench_read(sa, w, h, pitch, 1));
            out(" ms; ");
        }
        uint32_t isz = MMIO32(LCD_MAIN + 0x204u), yhga = MMIO32(LCD_MAIN + 0x240u), ysa = MMIO32(LCD_MAIN + 0x210u);
        if ((MMIO32(LCD_MAIN + 0x100u) & 3u) == 3u && MMIO32(LCD_MAIN + 0x200u) == 4u
            && layer_ok(ysa, (isz & 0xFFFFu) >> 2, isz >> 16, yhga, 4u)) {
            out("lv_y words ");
            out_dec(bench_read(ysa, (isz & 0xFFFFu) >> 2, isz >> 16, yhga, 0));
            out(" ms bursts ");
            out_dec(bench_read(ysa, (isz & 0xFFFFu) >> 2, isz >> 16, yhga, 1));
            out(" ms");
        } else {
            out("lv off");
        }
    } else if (streq(cmd, "jpegbench")) {
        /* Benchmark hardware JPEG compression of the live LCD_MAIN NV12 plane (target KB optional, default 40 KB) */
        uint32_t isz = MMIO32(LCD_MAIN + 0x204u), w = isz & 0xFFFFu, h = isz >> 16;
        uint32_t ysa = MMIO32(LCD_MAIN + 0x210u), csa = MMIO32(LCD_MAIN + 0x220u), yhga = MMIO32(LCD_MAIN + 0x240u);
        uint32_t target = (number(a1, &v) && v >= 8u && v <= 90u) ? (v * 1024u) : 40960u;
        if ((MMIO32(LCD_MAIN + 0x100u) & 3u) == 3u && MMIO32(LCD_MAIN + 0x200u) == 4u && ysa && csa) {
            uint32_t t0 = api->ticks_ms();
            uint32_t jn = hw_jpeg_encode_lv(ysa, csa, w, h, yhga, (uint8_t *)0, 98304u, target);
            uint32_t dt = api->ticks_ms() - t0;
            if (jn) {
                out("ok ");
                out_dec(jn);
                out(" B in ");
                out_dec(dt);
                out(" ms (");
                out_dec(w);
                out("x");
                out_dec(h);
                out(")");
            } else {
                out("err encode failed");
            }
        } else {
            out("err lv off");
        }
    } else if (streq(cmd, "osdstat")) {
        /* What changes in the OSD by itself: per layer its registers, then the 16-row bands that differ 100 ms apart */
        static uint32_t band[48];
        for (uint32_t i = 0; i < 2u; i++) {
            uint32_t w = 0, h = 0, pitch = 0, sa = i ? api->osd_get_fb(&w, &h, &pitch) : osd0_regs(&w, &h, &pitch);
            out(i ? "\r\n  osd1 0x" : "\r\n  osd0 0x");
            out_hex(sa, 8);
            out(" ");
            out_dec(w);
            out("x");
            out_dec(h);
            out(" pitch ");
            out_dec(pitch);
            if (!layer_ok(sa, w, h, pitch, 4u)) continue;
            out(" changed bands:");
            for (uint32_t pass = 0; pass < 2u; pass++) {
                if (pass) api->sleep_ms(100);
                for (uint32_t b = 0, y = 0; y < h; b++) {
                    uint32_t hs = 0x811C9DC5u;
                    for (uint32_t e = (y + 16u < h) ? y + 16u : h; y < e; y++) hs = fnv_words(hs, diag_row(sa + y * pitch, w), w);
                    if (!pass) band[b] = hs;
                    else if (band[b] != hs) { out(" "); out_dec(b); }
                }
            }
            uint32_t sa2 = i ? api->osd_get_fb(&w, &h, &pitch) : osd0_regs(&w, &h, &pitch);
            if (sa2 != sa) { out(" address now 0x"); out_hex(sa2, 8); }
        }
    } else {
        out("err unknown or bad arguments");
    }
    out("\r\n");
}

static void run_script_buf(char *buf) {
    rlen = 0;
    for (char *line = buf; *line;) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char c = *end;
        *end = 0;
        run_line(line);
        line = c ? end + 1 : end;
    }
    res[rlen] = 0;
}

/* --- Synchronous RPC bridge from PTP task (8KB stack) -> Agent task (32KB stack) --- */
#define RPC_CMD_CAP 4096u
static char g_rpc_in[RPC_CMD_CAP];
static volatile uint32_t g_rpc_len;
static volatile int g_rpc_state;   /* 0 idle, 1 pending, 2 running, 3 done */

/* The PTP result keeps its own copy: an AGENT.IN script run later reuses `res` and must not change what CMD_RES reads */
static char g_rpc_res[RES_CAP];
static volatile uint32_t g_rpc_rlen;

static void process_rpc_if_pending(void) {
    if (g_rpc_state != 1) return;
    g_rpc_state = 2;
    g_rpc_in[g_rpc_len < RPC_CMD_CAP ? g_rpc_len : (RPC_CMD_CAP - 1u)] = 0;
    int was = g_in_ptp;
    g_in_ptp = 1;
    run_script_buf(g_rpc_in);
    g_in_ptp = was;
    mem_copy(g_rpc_res, res, rlen + 1u);
    g_rpc_rlen = rlen;
    g_rpc_state = 3;
}

/* ============================================================================
 * Custom KPHB PTP Operations (0x9F00..0x9F0A) registered in PtpInstanceHolder
 * ============================================================================ */

typedef struct {
    const uint32_t *vtable;
    uint32_t *rx_data;       /* +0x04: m_pcReceivedData (**rx_data = total container bytes) */
    uint32_t *response;      /* +0x08: m_pcResponse */
    void     *file_svc;      /* +0x0c: m_pcPtpFileService */
    uint32_t *tbuf;          /* +0x10: TranslateBuffer* ([0]=max_size, [2]=buf_ptr) */
    void     *xfer_data;     /* +0x14: PtpSendingData* (dir=2) or PtpReceivingData* (dir=1) */
    uint16_t  opcode;        /* +0x18 */
    uint8_t   dir;           /* +0x1a: 0=nodata, 1=H->C, 2=C->H */
    uint8_t   pad;           /* +0x1b */
    uint32_t  params[5];     /* +0x1c..+0x2c */
    /* Custom fields (+0x30..) */
    uint32_t  payload_len;   /* +0x30: dir=2 response byte count */
    uint32_t  rx_rem;        /* +0x34: dir=1 remaining bytes */
    uint32_t  rx_done;       /* +0x38: dir=1 bytes processed */
    uint32_t  aux0;          /* +0x3c */
    uint32_t  aux1;          /* +0x40 */
} kphb_ptp_op_t;

static void ptp_set_resp(kphb_ptp_op_t *op, uint16_t code, uint32_t n,
                         uint32_t p0, uint32_t p1, uint32_t p2) {
    ((void (*)(void *, uint32_t))FW_PTP_SET_RESP)(op, code);
    uint32_t *r = op->response;
    if (r && n) {
        r[0x1C / 4] = p0;
        r[0x20 / 4] = p1;
        r[0x24 / 4] = p2;
        r[0x30 / 4] = n;
    }
}

static uint32_t op_dtor_noop(kphb_ptp_op_t *op) { (void)op; return 0; }
static uint32_t op_get_len(kphb_ptp_op_t *op) { return op->payload_len; }
static uint32_t op_next_noop(kphb_ptp_op_t *op, void *d) { (void)op; (void)d; return 1; }

/* --- Active filesystem path shared by FS_PATH / FS_LS / FS_READ / FS_WRITE --- */
static char g_fs_path[256];
static uint32_t g_fs_write_h;
static int g_fs_write_err;

static void *fw_fs(void) {
    uint32_t pkg = ((uint32_t (*)(void))FW_GET_FILESVC)();
    return pkg ? *(void **)(pkg + 0x10u) : (void *)0;
}

/* --- 0x9F00 KPHB_INFO (dir=2) --- */
typedef struct {
    uint32_t magic;          /* "KPHB" */
    uint32_t proto_ver;      /* 2 (2 adds KPHB_FRAME) */
    uint32_t api_ver;
    uint32_t ticks_ms;
    uint32_t gui_mode;
    uint32_t usb_state;
    uint32_t usb_auto;
    uint32_t log_seq;
    uint32_t osd1_sa, osd1_w, osd1_h, osd1_pitch;
    uint32_t osd0_sa, osd0_aren, osd0_isize, osd0_pitch;
    uint32_t main_ysa, main_trg, main_idt, main_isize;
    uint32_t main_yhga, main_csa, board_ver, send_buf_max;
} kphb_info_t;

static uint32_t info_check(kphb_ptp_op_t *op) {
    op->payload_len = sizeof(kphb_info_t);
    return 1;
}

static uint32_t info_send(kphb_ptp_op_t *op) {
    kphb_info_t inf;
    mem_zero(&inf, sizeof(inf));
    inf.magic        = KPHB_MAGIC;
    inf.proto_ver    = 2u;
    inf.api_ver      = api->version;
    inf.ticks_ms     = api->ticks_ms();
    inf.gui_mode     = get_gui_mode_id();
    inf.usb_state    = (uint32_t)g_usb_state;
    inf.usb_auto     = (uint32_t)g_usb_auto;
    inf.log_seq      = g_log_seq;
    inf.osd1_sa      = api->osd_get_fb(&inf.osd1_w, &inf.osd1_h, &inf.osd1_pitch);
    inf.osd0_sa      = MMIO32(LCD_OSD0 + 0x440u);
    inf.osd0_aren    = MMIO32(LCD_OSD0 + 0x540u);
    inf.osd0_isize   = MMIO32(LCD_OSD0 + 0x400u);
    inf.osd0_pitch   = MMIO32(LCD_OSD0 + 0x4C0u);
    inf.main_ysa     = MMIO32(LCD_MAIN + 0x210u);
    inf.main_trg     = MMIO32(LCD_MAIN + 0x100u);
    inf.main_idt     = MMIO32(LCD_MAIN + 0x200u);
    inf.main_isize   = MMIO32(LCD_MAIN + 0x204u);
    inf.main_yhga    = MMIO32(LCD_MAIN + 0x240u);
    inf.main_csa     = MMIO32(LCD_MAIN + 0x220u);
    inf.board_ver    = api->board_ver_addr ? *(const volatile uint8_t *)api->board_ver_addr : 0u;
    inf.send_buf_max = op->tbuf ? op->tbuf[0] : 0u;
    uint8_t *dst = (uint8_t *)op->tbuf[2] + 12u;
    mem_copy(dst, &inf, sizeof(inf));
    return 1;
}

/* --- 0x9F01 KPHB_PEEK (dir=2): P1=addr, P2=len --- */
static uint32_t peek_check(kphb_ptp_op_t *op) {
    uint32_t addr = op->params[0];
    uint32_t len  = op->params[1];
    uint32_t max_b = (op->tbuf && op->tbuf[0] > 12u) ? (op->tbuf[0] - 12u) : 0xFF00u;
    if (len > max_b) len = max_b;
    if (!len || !addr_peek_ok(addr, len)) {
        ptp_set_resp(op, PTP_INVALID_PARAM, 0, 0, 0, 0);
        return 0;
    }
    op->aux0 = addr;
    op->payload_len = len;
    return 1;
}

static uint32_t peek_send(kphb_ptp_op_t *op) {
    uint8_t *dst = (uint8_t *)op->tbuf[2] + 12u;
    uint32_t addr = op->aux0, len = op->payload_len;
    if (((addr | (uint32_t)dst | len) & 3u) == 0u) {
        uint32_t *d32 = (uint32_t *)dst;
        const volatile uint32_t *s32 = (const volatile uint32_t *)addr;
        for (uint32_t i = 0; i < len / 4u; i++) d32[i] = s32[i];
    } else {
        const volatile uint8_t *s8 = (const volatile uint8_t *)addr;
        for (uint32_t i = 0; i < len; i++) dst[i] = s8[i];
    }
    return 1;
}

/* --- 0x9F02 KPHB_POKE (dir=1): P1=addr, P2=flags (bit0=cache_sync, bit1=allow_lcd_mmio) --- */
static uint32_t poke_check(kphb_ptp_op_t *op) {
    uint32_t addr = op->params[0];
    uint32_t flags = op->params[1];
    if (!addr_poke_ok(addr, 1u, flags)) {
        ptp_set_resp(op, PTP_ACCESS_DENIED, 0, 0, 0, 0);
        return 0;
    }
    init_rw_window();
    op->aux0 = addr;
    op->aux1 = flags & 3u;
    op->rx_done = 0;
    op->rx_rem = 0;
    return 1;
}

/* aux1 bit 31: the range was refused; nothing more is written for this op (flags use bits 0..1) */
#define POKE_DENIED 0x80000000u

static void poke_write_chunk(kphb_ptp_op_t *op, const uint8_t *src, uint32_t n) {
    if (op->aux1 & POKE_DENIED) return;
    uint32_t va = op->aux0 + op->rx_done;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = va + i;
        uint32_t dst = (a >= RAM_BASE && a < RAM_RO_END) ? ((a - RAM_BASE) + g_rw_base) : a;
        *(volatile uint8_t *)dst = src[i];
    }
    op->rx_done += n;
}

static void poke_sync(kphb_ptp_op_t *op) {
    if (op->rx_rem == 0u && op->rx_done && op->aux0 >= RAM_BASE && op->aux0 < 0x80000000u) {
        cache_sync_range(op->aux0, op->rx_done);
    }
}

static uint32_t poke_rx_first(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t total = op->rx_data[0];
    uint32_t pay = (total > 12u) ? (total - 12u) : 0u;
    uint32_t cap = op->tbuf[0] - 12u;
    uint32_t n = (pay > cap) ? cap : pay;
    op->rx_rem = pay - n;
    if (pay && !addr_poke_ok(op->aux0, pay, op->aux1)) {   /* the whole range, before the first byte */
        op->aux1 |= POKE_DENIED;
        ptp_set_resp(op, PTP_ACCESS_DENIED, 0, 0, 0, 0);
    }
    poke_write_chunk(op, (const uint8_t *)op->tbuf[2] + 12u, n);
    poke_sync(op);
    return 1;
}

static uint32_t poke_rx_next(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t cap = op->tbuf[0];
    uint32_t n = (op->rx_rem > cap) ? cap : op->rx_rem;
    op->rx_rem -= n;
    poke_write_chunk(op, (const uint8_t *)op->tbuf[2], n);
    poke_sync(op);
    return 1;
}

/* --- 0x9F03 KPHB_CMD (dir=1): P1=flags (bit0=async) --- */
static uint32_t cmd_check(kphb_ptp_op_t *op) {
    if (g_rpc_state == 1 || g_rpc_state == 2) {
        ptp_set_resp(op, PTP_BUSY, 0, 0, 0, 0);
        return 0;
    }
    op->aux0 = op->params[0];   /* flags */
    op->rx_done = 0;
    return 1;
}

static uint32_t cmd_rx_first(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t total = op->rx_data[0];
    uint32_t pay = (total > 12u) ? (total - 12u) : 0u;
    uint32_t cap = op->tbuf[0] - 12u;
    uint32_t n = (pay > cap) ? cap : pay;
    if (n >= RPC_CMD_CAP) n = RPC_CMD_CAP - 1u;
    mem_copy(g_rpc_in, (const uint8_t *)op->tbuf[2] + 12u, n);
    g_rpc_in[n] = 0;
    g_rpc_len = n;
    g_rpc_state = 1;
    if (!(op->aux0 & 1u)) {
        /* Synchronous wait up to 15 s for agent task to finish */
        for (int i = 0; i < 1500 && g_rpc_state != 3; i++) {
            api->sleep_ms(10);
        }
        if (g_rpc_state == 3) {
            ptp_set_resp(op, PTP_OK, 1, g_rpc_rlen, 0, 0);
            g_rpc_state = 0;
        } else {
            ptp_set_resp(op, PTP_OK, 1, 0xFFFFFFFFu, 0, 0);  /* still running async */
        }
    } else {
        ptp_set_resp(op, PTP_OK, 1, 0, 0, 0);
    }
    return 1;
}

/* --- 0x9F04 KPHB_CMD_RES (dir=2): P1=offset, P2=max_len --- */
static uint32_t cmdres_check(kphb_ptp_op_t *op) {
    uint32_t off = op->params[0];
    uint32_t req = op->params[1];
    if (g_rpc_state == 3) g_rpc_state = 0;
    if (off >= g_rpc_rlen) {
        op->aux0 = g_rpc_rlen;
        op->payload_len = 0;
        return 1;
    }
    uint32_t rem = g_rpc_rlen - off;
    uint32_t max_b = (op->tbuf && op->tbuf[0] > 12u) ? (op->tbuf[0] - 12u) : 0xFF00u;
    if (!req || req > rem) req = rem;
    if (req > max_b) req = max_b;
    op->aux0 = off;
    op->payload_len = req;
    return 1;
}

static uint32_t cmdres_send(kphb_ptp_op_t *op) {
    if (op->payload_len) {
        mem_copy((uint8_t *)op->tbuf[2] + 12u, g_rpc_res + op->aux0, op->payload_len);
    }
    ptp_set_resp(op, PTP_OK, 2, g_rpc_rlen, (uint32_t)g_rpc_state, 0);
    return 1;
}

/* --- 0x9F06 KPHB_FS_PATH (dir=1): P1=action (0=set, 1=delete, 2=mkdir, 3=stat) --- */
static uint32_t fspath_check(kphb_ptp_op_t *op) {
    op->aux0 = op->params[0];
    return 1;
}

static uint32_t fspath_rx_first(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t total = op->rx_data[0];
    uint32_t pay = (total > 12u) ? (total - 12u) : 0u;
    uint32_t cap = op->tbuf[0] - 12u;
    uint32_t n = (pay > cap) ? cap : pay;
    if (n >= sizeof(g_fs_path)) n = sizeof(g_fs_path) - 1u;
    mem_copy(g_fs_path, (const uint8_t *)op->tbuf[2] + 12u, n);
    g_fs_path[n] = 0;
    /* Strip trailing NULs / whitespace */
    while (n && (g_fs_path[n - 1u] == 0 || g_fs_path[n - 1u] == '\r' || g_fs_path[n - 1u] == '\n')) {
        g_fs_path[--n] = 0;
    }

    uint32_t act = op->aux0;
    if (act == 0u) {
        ptp_set_resp(op, PTP_OK, 0, 0, 0, 0);
    } else if (act == 1u) {   /* delete */
        if (!path_write_ok(g_fs_path)) {
            ptp_set_resp(op, PTP_ACCESS_DENIED, 0, 0, 0, 0);
        } else {
            int ok = api->file_delete(g_fs_path);
            ptp_set_resp(op, ok ? PTP_OK : PTP_GENERAL_ERR, 1, (uint32_t)ok, 0, 0);
        }
    } else if (act == 2u) {   /* mkdir */
        if (!path_write_ok(g_fs_path)) {
            ptp_set_resp(op, PTP_ACCESS_DENIED, 0, 0, 0, 0);
        } else {
            int ok = api->file_mkdir(g_fs_path);
            ptp_set_resp(op, ok ? PTP_OK : PTP_GENERAL_ERR, 1, (uint32_t)ok, 0, 0);
        }
    } else if (act == 3u) {   /* stat */
        uint32_t h = 0, sz = 0;
        int ok = api->file_open(g_fs_path, KPHB_O_RDONLY, &h);
        if (ok) {
            api->file_size(h, &sz);
            api->file_close(h);
        }
        ptp_set_resp(op, PTP_OK, 2, (uint32_t)(ok ? 1u : 0u), sz, 0);
    } else {
        ptp_set_resp(op, PTP_INVALID_PARAM, 0, 0, 0, 0);
    }
    return 1;
}

/* --- 0x9F05 KPHB_FS_LS (dir=2): lists g_fs_path via FileSystemService FindFirst/Next --- */
#define LS_BUF_CAP 16384u
static char g_ls_buf[LS_BUF_CAP];
static uint32_t g_ls_len;

static void ls_append(const char *s) {
    while (*s && g_ls_len < LS_BUF_CAP - 1u) g_ls_buf[g_ls_len++] = *s++;
}

static void ls_append_dec(uint32_t v) {
    char b[12];
    int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    ls_append(b + i);
}

static void fsls_scan(void *fs, uint32_t kind_filter) {
    static uint8_t find_ctx[0x48];
    mem_zero(find_ctx, sizeof(find_ctx));
    ((void (*)(void *))FW_FIND_INFO_INIT)(find_ctx + 0x18u);
    int ok = ((int (*)(void *, const char *, const char *, uint32_t, void *))FW_FS_FIND_FIRST)(
        fs, g_fs_path, "*", kind_filter, find_ctx);
    if (ok) {
        for (int guard = 0; guard < 512; guard++) {
            const char *name = (const char *)(find_ctx + 0x1Cu);
            uint8_t attr = find_ctx[0x29u];
            uint32_t sz = *(const uint32_t *)(find_ctx + 0x2Cu);
            if (name[0] && !(name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))) {
                ls_append((kind_filter == 1u || (attr & 0x10u)) ? "D\t" : "F\t");
                ls_append_dec(sz);
                ls_append("\t");
                ls_append(name);
                ls_append("\n");
            }
            if (!((int (*)(void *, void *))FW_FS_FIND_NEXT)(fs, find_ctx)) break;
        }
    }
    ((void (*)(void *, void *))FW_FS_FIND_CLOSE)(fs, find_ctx);
    ((void (*)(void *))FW_FIND_INFO_DTOR)(find_ctx + 0x18u);
}

static uint32_t fsls_check(kphb_ptp_op_t *op) {
    void *fs = fw_fs();
    if (!fs || !g_fs_path[0]) {
        ptp_set_resp(op, PTP_INVALID_PARAM, 0, 0, 0, 0);
        return 0;
    }
    g_ls_len = 0;
    fsls_scan(fs, 1u);   /* subdirectories first */
    fsls_scan(fs, 0u);   /* regular files */
    op->payload_len = g_ls_len;
    return 1;
}

static uint32_t fsls_send(kphb_ptp_op_t *op) {
    if (op->payload_len) {
        mem_copy((uint8_t *)op->tbuf[2] + 12u, g_ls_buf, op->payload_len);
    }
    return 1;
}

/* --- 0x9F07 KPHB_FS_READ (dir=2): P1=offset, P2=max_len --- */
static uint32_t fsread_check(kphb_ptp_op_t *op) {
    if (!g_fs_path[0]) {
        ptp_set_resp(op, PTP_INVALID_PARAM, 0, 0, 0, 0);
        return 0;
    }
    uint32_t h = 0, sz = 0;
    if (!api->file_open(g_fs_path, KPHB_O_RDONLY, &h)) {
        ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
        return 0;
    }
    api->file_size(h, &sz);
    api->file_close(h);

    uint32_t off = op->params[0];
    uint32_t req = op->params[1];
    uint32_t max_b = (op->tbuf && op->tbuf[0] > 12u) ? (op->tbuf[0] - 12u) : 0xFF00u;
    if (max_b > 0x80000u) max_b = 0x80000u;   /* cap per-call chunk to 512 KB */
    uint32_t len = 0;
    if (off < sz) {
        len = sz - off;
        if (req && req < len) len = req;
        if (len > max_b) len = max_b;
    }
    op->aux0 = off;
    op->aux1 = sz;
    op->payload_len = len;
    return 1;
}

static uint32_t fsread_send(kphb_ptp_op_t *op) {
    if (op->payload_len) {
        uint32_t h = 0;
        if (!api->file_open(g_fs_path, KPHB_O_RDONLY, &h)) {
            ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
            return 9;
        }
        if (op->aux0) api->file_seek(h, (int32_t)op->aux0, KPHB_SEEK_SET);
        int ok = api->file_read(h, (uint8_t *)op->tbuf[2] + 12u, op->payload_len);
        api->file_close(h);
        if (!ok) {
            ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
            return 9;
        }
    }
    ptp_set_resp(op, PTP_OK, 2, op->aux1, op->payload_len, 0);
    return 1;
}

/* --- 0x9F08 KPHB_FS_WRITE (dir=1): P1=mode (0=create/trunc, 1=append), P2=reserved --- */
/* A handle left open by a write that never finished (cable pulled during put): closed at the next FS_WRITE and at
 * the end of the PTP session */
static void fswrite_close_leftover(void) {
    if (g_fs_write_h) {
        api->file_close(g_fs_write_h);
        g_fs_write_h = 0;
        api->printf("[AGENT] closed a leftover FS_WRITE handle\n");
    }
}

static uint32_t fswrite_check(kphb_ptp_op_t *op) {
    fswrite_close_leftover();
    if (!path_write_ok(g_fs_path)) {
        ptp_set_resp(op, PTP_ACCESS_DENIED, 0, 0, 0, 0);
        return 0;
    }
    uint32_t mode = op->params[0];
    uint32_t h = 0;
    if (mode == 0u) {
        api->file_delete(g_fs_path);
        if (!api->file_open(g_fs_path, KPHB_O_CREATE, &h)) {
            ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
            return 0;
        }
    } else if (mode == 1u) {
        if (!api->file_open(g_fs_path, KPHB_O_APPEND, &h)) {
            ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
            return 0;
        }
    } else {
        ptp_set_resp(op, PTP_INVALID_PARAM, 0, 0, 0, 0);
        return 0;
    }
    g_fs_write_h = h;
    g_fs_write_err = 0;
    op->rx_done = 0;
    op->rx_rem = 0;
    return 1;
}

static void fswrite_finish(kphb_ptp_op_t *op) {
    if (g_fs_write_h) {
        api->file_close(g_fs_write_h);
        g_fs_write_h = 0;
    }
    if (g_fs_write_err) {
        ptp_set_resp(op, PTP_GENERAL_ERR, 1, op->rx_done, 0, 0);
    } else {
        ptp_set_resp(op, PTP_OK, 1, op->rx_done, 0, 0);
    }
}

static uint32_t fswrite_rx_first(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t total = op->rx_data[0];
    uint32_t pay = (total > 12u) ? (total - 12u) : 0u;
    uint32_t cap = op->tbuf[0] - 12u;
    uint32_t n = (pay > cap) ? cap : pay;
    op->rx_rem = pay - n;
    if (n && g_fs_write_h) {
        if (!api->file_write(g_fs_write_h, (const uint8_t *)op->tbuf[2] + 12u, n)) {
            g_fs_write_err = 1;
        } else {
            op->rx_done += n;
        }
    }
    if (op->rx_rem == 0u) fswrite_finish(op);
    return 1;
}

static uint32_t fswrite_rx_next(kphb_ptp_op_t *op, void *rd) {
    (void)rd;
    uint32_t cap = op->tbuf[0];
    uint32_t n = (op->rx_rem > cap) ? cap : op->rx_rem;
    op->rx_rem -= n;
    if (n && g_fs_write_h && !g_fs_write_err) {
        if (!api->file_write(g_fs_write_h, (const uint8_t *)op->tbuf[2], n)) {
            g_fs_write_err = 1;
        } else {
            op->rx_done += n;
        }
    }
    if (op->rx_rem == 0u) fswrite_finish(op);
    return 1;
}

/* --- 0x9F09 KPHB_LOG (dir=2): P1=since_seq, P2=max_len --- */
static uint32_t log_check(kphb_ptp_op_t *op) {
    /* the agent loop alone drains the firmware ring (every 50 ms): two tasks moving g_fwlog_pos garble lines */
    uint32_t since = op->params[0];
    uint32_t req   = op->params[1];
    uint32_t cur   = g_log_seq;
    uint32_t avail = cur - since;
    if (avail > LOG_RING_SIZE) {
        since = cur - LOG_RING_SIZE;
        avail = LOG_RING_SIZE;
    }
    uint32_t max_b = (op->tbuf && op->tbuf[0] > 12u) ? (op->tbuf[0] - 12u) : 0xFF00u;
    if (req && req < avail) avail = req;
    if (avail > max_b) avail = max_b;
    op->aux0 = since;
    op->aux1 = since + avail;
    op->payload_len = avail;
    return 1;
}

static uint32_t log_send(kphb_ptp_op_t *op) {
    uint8_t *dst = (uint8_t *)op->tbuf[2] + 12u;
    uint32_t s = op->aux0, n = op->payload_len;
    for (uint32_t i = 0; i < n; i++) {
        dst[i] = g_log_ring[(s + i) & LOG_RING_MASK];
    }
    ptp_set_resp(op, PTP_OK, 2, op->aux1, g_log_seq, 0);
    return 1;
}

/* --- 0x9F0A KPHB_FRAME (dir=2): P1=flags (1 LV, 2 OSD0, 4 OSD1, 8 RLE, 0x20 LV half size), P2/P3=client OSD0/OSD1 hash ---
 * Data: uint32_t hdr[12] = {magic "KFRM", flags_out, ticks_ms, gui_mode, lv_wh, lv_len,
 *        osd0_wh, osd0_hash, osd0_len, osd1_wh, osd1_hash, osd1_len}, then LV NV12 (Y then UV, stride
 *        stripped), OSD0, OSD1. flags_out: 1 lv, 2/4 osd0/osd1 sent, 8/16 osd0/osd1 RLE, 32/64 active,
 *        0x80 lv is half size (every other pixel of every other row of Y and of UV; lv_wh is the sent size).
 * OSD RLE: uint32_t tags; bit31 set = run of (tag & 0x7FFFFFFF) transparent pixels (decoded as 0), else
 * tag literal words follow. Transparent = 0x00000000 or 0x01000000 (the firmware clears OSD layers to
 * 0x01000000, alpha 1), so RLE only turns alpha 1 into 0 on black. All work is done in check: the firmware
 * calls GetLength (vt[7]) after check and before send (FUN_40a2aa38). */
#define FRAME_MAGIC 0x4D52464Bu   /* "KFRM" */

static void wr32(uint8_t *p, uint32_t v) {
    if (!((uint32_t)p & 3u)) { *(uint32_t *)p = v; return; }
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void copy_plane(uint8_t *dst, uint32_t src, uint32_t w, uint32_t stride, uint32_t rows) {
    if ((((uint32_t)dst) | src | w | stride) & 3u) {
        for (uint32_t y = 0; y < rows; y++, src += stride, dst += w) mem_copy(dst, (const void *)src, w);
        return;
    }
    if (stride == w) { w *= rows; rows = 1u; }   /* no stride padding: one block */
    for (uint32_t y = 0; y < rows; y++, src += stride, dst += w) copy_words((uint32_t *)dst, (const uint32_t *)src, w >> 2);
}

/* Half size NV12 plane: every other row, read in bursts, and every other pixel (Y) or Cb/Cr pair (UV) of it.
 * Reads half of the plane's words and sends a quarter of its bytes (w % 8 == 0, word-aligned rows). */
static void copy_half(uint8_t *dst, uint32_t src, uint32_t w, uint32_t stride, uint32_t rows, int uv) {
    for (uint32_t y = 0; y < rows; y++, src += stride << 1) {
        const uint32_t *s = osd_row(src, w >> 2);
        for (uint32_t x = 0; x < (w >> 3); x++, dst += 4, s += 2) {
            uint32_t a = s[0], b = s[1];
            wr32(dst, uv ? (a & 0xFFFFu) | (b << 16)
                         : (a & 0xFFu) | ((a >> 8) & 0xFF00u) | ((b & 0xFFu) << 16) | ((b << 8) & 0xFF000000u));
        }
    }
}

/* OSD change detection. A layer's hash is FNV-1a over 8 phase hashes; phase k is FNV-1a over the pixel words of rows
 * k, k+8, k+16, ... Each frame re-reads one phase (1/8 of the layer). When that phase changed, or client_hash == 0,
 * a SINGLE pass over the uncached OSD simultaneously RLE-encodes it AND refreshes all 8 phase hashes (halving uncached
 * DRAM reads on real KP silicon when panning!). During active compressed/half LV, OSD polling is capped at ~5 Hz
 * (200 ms) so exposure-meter/horizon updates while moving the camera don't stall the LV feed. */
typedef struct { uint32_t sa, w, h, pitch, hash, phase, last_chk_ms, ph[8]; } osd_state_t;
static osd_state_t g_osd[2];

static uint32_t osd_phase_hash(uint32_t sa, uint32_t w, uint32_t h, uint32_t pitch, uint32_t y) {
    uint32_t hs = 0x811C9DC5u;
    for (sa += y * pitch; y < h; y += 8u, sa += pitch << 3) hs = fnv_words(hs, osd_row(sa, w), w);
    return hs;
}

/* Single-pass OSD copy or RLE + simultaneous 8-phase hash update (reads uncached OSD once instead of twice). */
static uint32_t osd_encode_and_hash(osd_state_t *s, uint8_t *dst, uint32_t sa, uint32_t w, uint32_t h,
                                    uint32_t pitch, uint32_t raw_cap, int rle_on, int *used_rle_out) {
    uint32_t capw = raw_cap >> 2, o = 0, tag = 0, run = 0;
    int kind = -1, rle_ok = rle_on;
    for (uint32_t k = 0; k < 8u; k++) s->ph[k] = 0x811C9DC5u;
    s->sa = sa; s->w = w; s->h = h; s->pitch = pitch;

    uint32_t src = sa;
    for (uint32_t y = 0; y < h; y++, src += pitch) {
        const uint32_t *row = osd_row(src, w);
        s->ph[y & 7u] = fnv_words(s->ph[y & 7u], row, w);
        if (rle_ok) {
            for (uint32_t x = 0; x < w; x++) {
                uint32_t px = row[x];
                int k = (px & 0xFEFFFFFFu) ? 1 : 0;
                if (k != kind) {
                    if (kind >= 0) wr32(dst + (tag << 2), kind ? run : (0x80000000u | run));
                    if (o >= capw) { rle_ok = 0; break; }
                    kind = k; run = 0; tag = o++;
                }
                if (k) {
                    if (o >= capw) { rle_ok = 0; break; }
                    wr32(dst + (o << 2), px);
                    o++;
                }
                run++;
            }
        }
    }
    s->hash = fnv_words(0x811C9DC5u, s->ph, 8u);
    if (!s->hash) s->hash = 1u;

    if (rle_ok) {
        if (kind >= 0) wr32(dst + (tag << 2), kind ? run : (0x80000000u | run));
        if (o < capw) {
            *used_rle_out = 1;
            return o << 2;
        }
    }
    uint8_t *d = dst;
    src = sa;
    for (uint32_t y = 0; y < h; y++, src += pitch, d += w << 2) {
        if (!((uint32_t)d & 3u)) {
            copy_words((uint32_t *)d, (const uint32_t *)src, w);
        } else {
            const uint32_t *row = osd_row(src, w);
            for (uint32_t x = 0; x < w; x++) wr32(d + (x << 2), row[x]);
        }
    }
    *used_rle_out = 0;
    return raw_cap;
}

static int frame_osd(uint32_t *hdr, uint8_t *base, uint32_t *off, uint32_t cap, uint32_t idx, uint32_t flags,
                     uint32_t client_hash, uint32_t sa, uint32_t w, uint32_t h, uint32_t pitch) {
    if (!sa || !w || !h || w > 1024u || h > 768u || pitch < (w << 2) || ((sa | pitch) & 3u)) {
        g_osd[idx].hash = 0;   /* inactive: read it whole when it comes back */
        return 1;
    }
    uint32_t *f = &hdr[6u + idx * 3u];   /* wh, hash, len */
    hdr[1] |= 0x20u << idx;
    f[0] = (h << 16) | w;
    if (!(flags & (2u << idx))) return 1;

    osd_state_t *s = &g_osd[idx];
    uint32_t now = hdr[2];
    int regs_same = (s->hash != 0u && s->sa == sa && s->w == w && s->h == h && s->pitch == pitch);
    /* During active compressed/half LV streaming, cap OSD polling (400 ms for HW-JPEG, 200 ms for half) so
     * metering/level HUD updates while panning don't trigger 1.38 MB uncached OSD reads on every frame. */
    uint32_t min_gap = (flags & 0x40u) ? 400u : 200u;
    if (regs_same && client_hash == s->hash && (hdr[1] & 1u) && (flags & 0x60u) && (now - s->last_chk_ms) < min_gap) {
        f[1] = s->hash;
        return 1;
    }
    s->last_chk_ms = now;

    if (regs_same) {
        s->phase = (s->phase + 1u) & 7u;
        if (osd_phase_hash(sa, w, h, pitch, s->phase) == s->ph[s->phase]) {
            f[1] = s->hash;
            if (f[1] == client_hash) return 1;
        }
    }
    uint32_t raw = (w * h) << 2;
    if (*off + raw > cap) return 0;
    int used_rle = 0;
    uint32_t n = osd_encode_and_hash(s, base + *off, sa, w, h, pitch, raw, (flags & 8u) != 0u, &used_rle);
    f[1] = s->hash;
    if (f[1] == client_hash) return 1;
    if (used_rle) hdr[1] |= 8u << idx;
    hdr[1] |= 2u << idx;
    f[2] = n;
    *off += n;
    return 1;
}

/* Hardware JPEG compression of the live LCD_MAIN NV12 buffer via stock JpegCodecPipeService
 * (opcode 0x00C00001, serialized through JpegPipeSrv's REALOS Mailbox so it shares the M-7M
 * JPEG codec cleanly with still capture, playback, and movie without touching GUI Mode 3).
 * Uses eCacheFlush=2 (matching stock Remote LV FUN_409c8b98: skips full L1 svc #10),
 * range-only PL310+L1 invalidation (zero full-cache flushes), and EventFlag instant wakeup. */
#define JPG_BUF_ALLOC   0x20040u    /* 128 KiB + 64 B alignment slack */
#define JPG_MAX_SIZE    122880u     /* 120 KiB ceiling (matches stock GetMaxRemoteLiveViewSize) */
#define JPG_TARGET_SIZE 38912u      /* ~38 KiB target for closed-loop 1-pass adaptive Q */

static volatile uint32_t g_jpg_busy;
static volatile uint32_t g_jpg_off;     /* set on the first timeout: the KP's codec did not answer, raw LV from then on */
static volatile uint32_t g_jcs_off;     /* set if direct 1-pass JpegCodecService ever fails: fall back to 0x00C00001 */
static volatile uint32_t g_jpg_done;
static volatile uint32_t g_jpg_seq;
static volatile uint32_t g_jcs_done;
static volatile uint32_t g_jcs_len;
static uint32_t g_jpg_path;            /* diag: 1 = 1-pass, 2 = mailbox fallback (last frame) */
static uint32_t g_jpg_q = 720u;         /* closed-loop 1-pass Q (100..900), updated gently between frames */
static uint8_t  *g_jpg_buf;             /* 64-byte aligned DMA output buffer in Pool 0 */
static uint32_t  g_jpg_eflg[4];         /* stock EventFlag object for zero-latency completion wakeup */
static int       g_jpg_eflg_ok;
static uint32_t  g_jpg_msg[6];          /* static lifetime: safe even if a job ever timed out */
static uint32_t  g_jpg_cfg[12];         /* 48-byte 0x00C00001 encode request/result struct */
static uint32_t  g_jcs_cfg[11];         /* 44-byte JpegCodecService::EncodeProcess struct */

static void jpg_on_done(void *self, uint32_t msg_id, uint32_t cookie) {
    (void)self;
    (void)msg_id;
    if (cookie == g_jpg_seq) g_jpg_done = 1u;
    g_jpg_busy = 0u;
    if (g_jpg_eflg_ok) ((uint32_t (*)(void *, uint32_t))FW_EFLG_SET)(g_jpg_eflg, 1u);
}

static uint32_t jcs_on_done(void *self, uint32_t msg_id, uint32_t arg) {
    (void)self;
    g_jcs_len = (msg_id == 0x00E00001u) ? arg : 0u;
    g_jcs_done = 1u;
    if (g_jpg_eflg_ok) ((uint32_t (*)(void *, uint32_t))FW_EFLG_SET)(g_jpg_eflg, 1u);
    return 0u;
}

static const uint32_t g_jpg_listener_vt[4] = { 0u, 0u, (uint32_t)jpg_on_done, 0u };
static const uint32_t *g_jpg_listener = g_jpg_listener_vt;
static const uint32_t g_jcs_listener_vt[4] = { 0u, 0u, (uint32_t)jcs_on_done, 0u };
static const uint32_t *g_jcs_listener = g_jcs_listener_vt;

/* Direct 1-pass hardware JPEG via JpegCodecService::EncodeProcess (0x40508AC4):
 * mutex-serialized with stock still/playback/movie via jcs+0x20, skips the 2 extra
 * probe passes and the low-priority JpegPipeSrv mailbox hop (~1-2 ms instead of 5-16 ms). */
static uint32_t hw_jpeg_encode_1pass(uint32_t jcs, uint32_t ysa, uint32_t csa, uint32_t w, uint32_t h,
                                     uint32_t pitch, uint32_t max_sz, uint32_t target_sz) {
    if (!jcs || g_jcs_off || !g_jpg_eflg_ok) return 0u;
    uint8_t *cfg = (uint8_t *)g_jcs_cfg;
    mem_zero(g_jcs_cfg, sizeof(g_jcs_cfg));
    g_jcs_cfg[0] = ysa;
    g_jcs_cfg[1] = csa;
    g_jcs_cfg[2] = 0u;
    g_jcs_cfg[3] = (uint32_t)g_jpg_buf;
    *(uint16_t *)(cfg + 0x10u) = (uint16_t)pitch;
    *(uint16_t *)(cfg + 0x12u) = (uint16_t)w;
    *(uint16_t *)(cfg + 0x14u) = (uint16_t)h;
    *(uint16_t *)(cfg + 0x16u) = 4u;
    g_jcs_cfg[6] = max_sz;
    g_jcs_cfg[8] = g_jpg_q;
    cfg[0x24u] = 0u;    /* real encode, not probe */
    cfg[0x25u] = 0u;    /* full resolution */
    cfg[0x26u] = 2u;    /* 4:2:0 NV12 */
    cfg[0x27u] = 0u;
    cfg[0x28u] = 2u;    /* eCacheFlush = 2: skip full L1 svc #10 */

    g_jcs_done = 0u;
    g_jcs_len = 0u;
    ((uint32_t (*)(void *, uint32_t))FW_EFLG_CLEAR)(g_jpg_eflg, 1u);
    ((uint32_t (*)(uint32_t, const void *, void *))FW_JCS_ENCODE)(jcs, &g_jcs_listener, g_jcs_cfg);

    uint32_t ptn = 0u;
    ((uint32_t (*)(void *, uint32_t, uint32_t *, int))FW_EFLG_WAIT_OR)(g_jpg_eflg, 1u, &ptn, 200);
    ((void (*)(uint32_t))FW_JCS_FINISH)(jcs);

    if (!g_jcs_done) {
        g_jcs_off = 1u;
        api->printf("[AGENT] HW JPEG 1-pass timeout, falling back to mailbox\n");
        return 0u;
    }
    uint32_t n = g_jcs_len;
    /* Closed-loop adaptive Q for the next frame (zero retries on the current frame!) */
    if (n == 0u || n > max_sz) {
        g_jpg_q = (g_jpg_q > 260u) ? (g_jpg_q - 160u) : 100u;
        return 0u;
    }
    if (n > target_sz + 16384u && g_jpg_q > 200u) g_jpg_q -= 45u;
    else if (n < target_sz - 10240u && g_jpg_q < 880u) g_jpg_q += 25u;
    return n;
}

static void jpg_buf_init(void) {
    if (g_jpg_buf) return;
    void *raw = api->alloc(JPG_BUF_ALLOC);
    if (!raw) return;
    g_jpg_buf = (uint8_t *)(((uint32_t)raw + 63u) & ~63u);
    /* Clean+invalidate once at allocation so no dirty cache lines ever remain in g_jpg_buf */
    cache_sync_range((uint32_t)g_jpg_buf, JPG_MAX_SIZE);
}

static uint32_t hw_jpeg_encode_lv(uint32_t ysa, uint32_t csa, uint32_t w, uint32_t h,
                                  uint32_t pitch, uint8_t *dst, uint32_t dst_cap, uint32_t target_sz) {
    if (g_jpg_off || g_jpg_busy || !ysa || !csa || w < 16u || h < 16u || w > 1024u || h > 768u
        || (w & 15u) || (h & 15u) || pitch < w || pitch > 4096u || dst_cap < 4096u) {
        return 0u;
    }
    uint32_t bp = ((uint32_t (*)(void))FW_GET_BACKEND_PIPE)();
    if (!bp) return 0u;
    uint32_t pipe = *(const volatile uint32_t *)(bp + 0x18u);
    if (!pipe) return 0u;

    jpg_buf_init();
    if (!g_jpg_buf) return 0u;
    if (!g_jpg_eflg_ok) {
        mem_zero(g_jpg_eflg, sizeof(g_jpg_eflg));
        g_jpg_eflg[2] = (uint32_t)"KphbJpg";
        if (((int (*)(void *, uint32_t))FW_EFLG_CREATE)(g_jpg_eflg, 0u) > 0) g_jpg_eflg_ok = 1;
    }

    uint32_t max_sz = (dst_cap < JPG_MAX_SIZE) ? dst_cap : JPG_MAX_SIZE;
    if (target_sz < 8192u) target_sz = 8192u;
    if (target_sz > max_sz - 4096u) target_sz = max_sz - 4096u;

    /* Fast path: direct 1-pass JpegCodecService encode (~1-2 ms, zero retries).
     * Falls back to 3-pass 0x00C00001 mailbox if jcs is unavailable or frame overflowed. */
    uint32_t jcs = *(const volatile uint32_t *)(pipe + 0x54u);
    uint32_t n = hw_jpeg_encode_1pass(jcs, ysa, csa, w, h, pitch, max_sz, target_sz);
    g_jpg_path = n ? 1u : 2u;
    if (!n) {
        uint8_t *cfg = (uint8_t *)g_jpg_cfg;
        mem_zero(g_jpg_cfg, sizeof(g_jpg_cfg));
        g_jpg_cfg[0] = ysa;
        g_jpg_cfg[1] = csa;
        g_jpg_cfg[2] = 0u;
        g_jpg_cfg[3] = (uint32_t)g_jpg_buf;
        *(uint16_t *)(cfg + 0x10u) = (uint16_t)pitch;
        *(uint16_t *)(cfg + 0x12u) = (uint16_t)w;
        *(uint16_t *)(cfg + 0x14u) = (uint16_t)h;
        *(uint16_t *)(cfg + 0x16u) = 4u;        /* restart/option, matches FUN_40600f18 */
        g_jpg_cfg[6] = max_sz;
        *(uint16_t *)(cfg + 0x1Eu) = 1u;        /* matches FUN_409b7144 local_42 */
        cfg[0x22u] = 2u;                        /* sampling = 4:2:0 (NV12) */
        g_jpg_cfg[9] = target_sz;
        g_jpg_cfg[10] = 0u;                     /* OUT: encoded JPEG byte count */
        cfg[0x2Cu] = 2u;                        /* eCacheFlush = 2 (skips svc #10) */

        uint32_t seq = g_jpg_seq + 1u;
        if (!seq) seq = 1u;
        g_jpg_seq = seq;
        g_jpg_done = 0u;
        g_jpg_busy = 1u;
        if (g_jpg_eflg_ok) ((uint32_t (*)(void *, uint32_t))FW_EFLG_CLEAR)(g_jpg_eflg, 1u);

        ((void (*)(void *))FW_MSG_INIT)(g_jpg_msg);
        g_jpg_msg[1] = (uint32_t)&g_jpg_listener;
        g_jpg_msg[2] = (uint32_t)g_jpg_cfg;
        g_jpg_msg[3] = JPEG_OP_ENCODE;
        g_jpg_msg[4] = seq;

        ((void (*)(uint32_t, void *, uint32_t))FW_MBOX_SEND)(pipe + 8u, g_jpg_msg, 2u);

        if (g_jpg_eflg_ok) {
            uint32_t ptn = 0u;
            ((uint32_t (*)(void *, uint32_t, uint32_t *, int))FW_EFLG_WAIT_OR)(g_jpg_eflg, 1u, &ptn, 500);
            if (!g_jpg_done) {
                g_jpg_off = 1u;
                api->printf("[AGENT] HW JPEG: no answer in 500 ms, JPEG off until reboot\n");
                return 0u;
            }
        } else {
            uint32_t t0 = api->ticks_ms();
            while (!g_jpg_done) {
                if (api->ticks_ms() - t0 >= 500u) {
                    g_jpg_off = 1u;
                    api->printf("[AGENT] HW JPEG: no answer in 500 ms, JPEG off until reboot\n");
                    return 0u;
                }
                api->sleep_ms(1u);
            }
        }
        n = *(const volatile uint32_t *)&g_jpg_cfg[10];
    }

    if (n < 64u || n > max_sz || n > dst_cap) return 0u;

    /* Range-only L1+PL310 invalidation on just the encoded JPEG bytes (~35 KB) */
    cache_inv_dma_range((uint32_t)g_jpg_buf, n);
    if (g_jpg_buf[0] != 0xFFu || g_jpg_buf[1] != 0xD8u) return 0u;

    if (dst) {
        if (!(((uint32_t)dst) & 3u)) {
            uint32_t nw = n >> 2;
            copy_words((uint32_t *)dst, (const uint32_t *)g_jpg_buf, nw);
            if (n & 3u) mem_copy(dst + (nw << 2), g_jpg_buf + (nw << 2), n & 3u);
        } else {
            mem_copy(dst, g_jpg_buf, n);
        }
    }
    return n;
}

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

/* Pack 28-byte live exposure/level/HUD snapshot directly from RAM (~2 us, zero extra USB RTT). */
static int frame_pack_exp(uint8_t out[28]) {
    mem_zero(out, 28u);
    if (*(const volatile uint32_t *)FW_CAM_INFO_REG != FW_CAM_INFO_VT) return 0;
    uint8_t mask = 0u;
    const uint8_t *ae = info_svc_buf(FW_CAM_INFO_REG, 0x14u, FW_VT_AE, 0x0Cu);
    if (ae) {
        mask |= 1u;
        for (int i = 0; i < 5; i++) out[1 + i] = ae[0x10 + i];
    }
    const uint8_t *md = info_svc_buf(FW_CAM_INFO_REG, 0x10u, FW_VT_MODE, 0x0Cu);
    if (md) {
        mask |= 2u;
        out[6] = md[0x00];
        out[7] = md[0x12];
        out[8] = md[0x02];
        out[9] = md[0x04];
        out[10] = md[0x0C];
        out[11] = md[0x13];
        out[12] = md[0x14];
    }
    const uint8_t *bt = info_svc_buf(FW_CAM_INFO_REG, 0x1Cu, FW_VT_BATT, 4u);
    if (bt) {
        mask |= 4u;
        out[13] = bt[0];
        out[14] = bt[1];
    }
    const uint8_t *hz = info_svc_buf(FW_CAM_INFO_REG, 0x20u, FW_VT_HORIZ, 8u);
    if (hz) {
        mask |= 8u;
        out[15] = hz[0];
        out[16] = hz[1];
        out[17] = hz[2];
    }
    const uint8_t *sr = info_svc_buf(FW_CAM_INFO_REG, 0x48u, FW_VT_SR, 8u);
    if (sr) {
        mask |= 16u;
        out[18] = sr[5];
    }
    uint32_t ssvc = *(const volatile uint32_t *)(FW_SETTING_FACTORY + 4u);
    if (ram_ptr_ok(ssvc)) {
        /* UserModeInformation::GetUserModeMenuIndex (0x4031a2f0, table 0x40d9a15e):
         * for these 8 user settings, um 0..6 map to slots [0, 0, 2, 3, 4, 5, 6] (um=1 uses 0; um=6 is U5). */
        uint32_t um = *(const volatile uint8_t *)(ssvc + 0x58E0u);
        uint32_t slot = (um == 1u || um > 6u) ? 0u : um;
        const uint8_t *st = (const uint8_t *)(ssvc + 0x18u + slot * 0x70Eu + 0x97Au);
        mask |= 32u;
        out[19] = st[0x32];
        out[20] = st[0x69];
        out[21] = st[0x8F];
        out[22] = st[0xD2];
        out[23] = st[0xD3];
        out[24] = st[0xD6];
        out[25] = st[0xD7];
        out[26] = st[0xE6];
    }
    out[0] = mask;
    return mask != 0u;
}

static uint32_t g_last_lv_ysa;

/* Task id whose Task object (TCB +0x40) is named `name` (Task +0x18), 0 if none. */
static int find_task(uint32_t name) {
    uint32_t tcb = *(const volatile uint32_t *)FW_TCB_TABLE_LIT, pmax = *(const volatile uint32_t *)FW_TCB_MAXID_LIT;
    if (!ram_ptr_ok(tcb) || pmax < 0x40000000u || pmax >= 0x80000000u) return 0;
    int maxid = *(const volatile int16_t *)pmax;
    for (int t = 1; t <= maxid && t < 512; t++) {
        uint32_t r = tcb + (uint32_t)t * 0x44u;
        if (*(const volatile int16_t *)r == -2) continue;   /* no such task */
        uint32_t obj = *(const volatile uint32_t *)(r + 0x40u);   /* exinf: a Task object only for tasks made by Task::CreateTask */
        if (obj >= 0x41000000u && obj < 0x7FF00000u && !(obj & 3u) && *(const volatile int *)(obj + 4u) == t   /* m_iTaskId */
            && *(const volatile uint32_t *)(obj + 0x18u) == name) return t;
    }
    return 0;
}
static volatile uint32_t g_last_frame_ms;

static uint32_t frame_check(kphb_ptp_op_t *op) {
    /* ExtTransferSvc / PTP task defaults to priority 22 (below GuiApplicationBase=16),
     * so back-LCD OSD1 redraws while panning preempt USB LV for 25-30 ms. Boost to 15
     * (1 above GUI=16, still below ISP/AE/AF/codec tasks 4..14); yielding sleep_ms(1)
     * in the VSYNC wait still gives GUI ~13 ms per 16.6 ms frame. */
    if (!g_ptp_tid) {
        short tid = 0, pri = 0;
        ((void (*)(short *))FW_GET_TID)(&tid);
        ((int (*)(int, short *))FW_GET_PRI)(0, &pri);
        static int last_tid;
        if (tid != last_tid) g_ptp_pri0 = pri;   /* the same task after a USB restart is already boosted */
        last_tid = tid;
        g_ptp_cr = ((int (*)(int, int))FW_CHG_PRI)(0, 15);
        g_ptp_tid = tid ? tid : -1;
        /* ExtTransferSvc (22, below GUI and LV tasks) does the bulk-IN send after this op returns: starved while
         * the camera moves, it stalled frames 80-150 ms (~35 FPS); at 15 the feed holds 60 FPS (KP, 2026-11-26). */
        int xt = find_task(FW_NAME_EXTXFER);
        if (xt > 0) ((int (*)(int, int))FW_CHG_PRI)(xt, 15);
        if (diag_begin()) {
            diag_str("[AGENT] ExtTransferSvc tid ");
            diag_u32((uint32_t)xt);
            diag_str(" -> pri 15\n");
            diag_end();
        }
    }
    uint32_t flags = op->params[0];
    uint32_t cap = (op->tbuf && op->tbuf[0] > 12u + 48u) ? (op->tbuf[0] - 12u) : 0u;
    if (!cap) {
        ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
        return 0;
    }
    uint8_t *base = (uint8_t *)op->tbuf[2] + 12u;
    uint32_t hdr[12], off = 48u;
    mem_zero(hdr, sizeof(hdr));
    hdr[0] = FRAME_MAGIC;
    hdr[2] = api->ticks_ms();
    uint32_t d_in = hdr[2], d_wait = d_in, d_enc = d_in;   /* diag: slow-frame breakdown */
    g_jpg_path = 0u;
    g_last_frame_ms = hdr[2];
    hdr[3] = get_gui_mode_id();

    uint32_t isize = MMIO32(LCD_MAIN + 0x204u), w = isize & 0xFFFFu, h = isize >> 16;
    uint32_t ysa = MMIO32(LCD_MAIN + 0x210u), csa = MMIO32(LCD_MAIN + 0x220u), yhga = MMIO32(LCD_MAIN + 0x240u);
    if ((flags & 1u) && (MMIO32(LCD_MAIN + 0x100u) & 3u) == 3u && MMIO32(LCD_MAIN + 0x200u) == 4u
        && ysa && csa && w && h && w <= 1024u && h <= 768u && yhga >= w) {
        if (flags & 0x40u) {
            /* Yielding VSYNC wait (sleep_ms(1), max 16 ms) locks onto the 3-buffer LV ring flip
             * without burning CPU0 and starving ISP/AE/AF/accelerometer tasks while panning. */
            if (g_last_lv_ysa && ysa == g_last_lv_ysa) {
                uint32_t wt0 = api->ticks_ms();
                while (MMIO32(LCD_MAIN + 0x210u) == g_last_lv_ysa && (api->ticks_ms() - wt0) < 16u) {
                    api->sleep_ms(1u);
                }
            }
            /* Read (ysa, csa) atomically so luma and chroma always belong to the same buffer */
            for (int tries = 0; tries < 3; tries++) {
                uint32_t y1 = MMIO32(LCD_MAIN + 0x210u);
                uint32_t c1 = MMIO32(LCD_MAIN + 0x220u);
                if (y1 && c1 && MMIO32(LCD_MAIN + 0x210u) == y1) { ysa = y1; csa = c1; break; }
            }
            g_last_lv_ysa = ysa;
            hdr[2] = api->ticks_ms();
            d_wait = hdr[2];
            /* Refresh GUI mode after the up-to-16 ms VSYNC wait so a shutter press mid-wait never runs HW JPEG */
            hdr[3] = get_gui_mode_id();
        }
        /* The JPEG codec is the capture's too: an encode during a shot (GUI 259 capture, 4 review) took the codec from
         * it, the camera hung in WaitProcessMode (7) and wrote no file (QEMU, 2026-11-27). Encode only in live view:
         * GUI 3, or 12 (composition adjustment before live view, which shows the LV picture too). */
        uint32_t jn = ((flags & 0x40u) && (hdr[3] == 3u || hdr[3] == 12u))
            ? hw_jpeg_encode_lv(ysa, csa, w, h, yhga, base + off, cap - off, JPG_TARGET_SIZE)
            : 0u;
        d_enc = api->ticks_ms();
        if (jn) {
            hdr[1] |= 0x101u;   /* bit 0: has_lv, bit 8: LV body is HW-encoded JPEG */
            hdr[4] = (h << 16) | w;
            hdr[5] = jn;
            off += jn;
        } else {
            int half = (flags & 0x20u) && !(w & 7u) && !(h & 3u) && !((ysa | csa | yhga) & 3u);
            if (half) { w >>= 1; h >>= 1; }
            uint32_t ylen = w * h, n = ylen + w * (h >> 1);
            if (off + n > cap) {
                ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
                return 0;
            }
            if (half) {
                copy_half(base + off, ysa, w << 1, yhga, h, 0);
                copy_half(base + off + ylen, csa, w << 1, yhga, h >> 1, 1);
                hdr[1] |= 0x80u;
            } else {
                copy_plane(base + off, ysa, w, yhga, h);
                copy_plane(base + off + ylen, csa, w, yhga, h >> 1);
            }
            hdr[1] |= 1u;
            hdr[4] = (h << 16) | w;
            hdr[5] = n;
            off += n;
        }
    }
    uint32_t ow = 0, oh = 0, op1 = 0;
    uint32_t o1sa = api->osd_get_fb(&ow, &oh, &op1);
    uint32_t o0size = MMIO32(LCD_OSD0 + 0x400u);
    uint32_t o0sa = (MMIO32(LCD_OSD0 + 0x540u) & 1u) ? MMIO32(LCD_OSD0 + 0x440u) : 0u;
    if (!frame_osd(hdr, base, &off, cap, 0u, flags, op->params[1], o0sa, o0size & 0xFFFFu, o0size >> 16,
                   MMIO32(LCD_OSD0 + 0x4C0u))
        || !frame_osd(hdr, base, &off, cap, 1u, flags, op->params[2], o1sa, ow, oh, op1)) {
        ptp_set_resp(op, PTP_GENERAL_ERR, 0, 0, 0, 0);
        return 0;
    }
    if ((flags & 0x80u) && off + 28u <= cap && frame_pack_exp(base + off)) {
        hdr[1] |= 0x200u;
        off += 28u;
    }
    mem_copy(base, hdr, sizeof(hdr));
    op->payload_len = off;
    {   /* diag: one log line per slow LV frame (inside > 30 ms, or > 30 ms since the last frame left); without LV Studio
         * paces frames 40 ms apart on purpose, so those gaps are not logged */
        static uint32_t prev_out;
        uint32_t out = api->ticks_ms(), gap = prev_out ? d_in - prev_out : 0u;
        if ((hdr[1] & 1u) && (out - d_in > 30u || gap > 30u) && diag_begin()) {   /* into the mirrored log ring (printf goes to UART only) */
            const uint32_t v[7] = { gap, d_wait - d_in, d_enc - d_wait, g_jpg_path, g_jpg_q, out - d_enc, hdr[5] };
            static const char *const k[7] = { "[F] gap ", " wait ", " enc ", " p", " q", " tail ", " n " };
            for (int i = 0; i < 7; i++) { diag_str(k[i]); diag_u32(v[i]); }
            diag_str("\n");
            diag_end();
        }
        prev_out = out;
    }
    return 1;
}

static uint32_t frame_send(kphb_ptp_op_t *op) { (void)op; return 1; }

/* --- Static vtables and op instances for 0x9F00..0x9F0A --- */
#define MAKE_DIR2_VT(name, chk, snd) \
    static const uint32_t name[8] = { \
        (uint32_t)op_dtor_noop, (uint32_t)op_dtor_noop, \
        FW_PTP_DIR2_EXEC, (uint32_t)(chk), \
        FW_PTP_DIR2_PRE, (uint32_t)(snd), \
        (uint32_t)op_next_noop, (uint32_t)op_get_len \
    }

#define MAKE_DIR1_VT(name, chk, rx1, rx2) \
    static const uint32_t name[8] = { \
        (uint32_t)op_dtor_noop, (uint32_t)op_dtor_noop, \
        FW_PTP_DIR1_EXEC, (uint32_t)(chk), \
        FW_PTP_DIR1_PRE, (uint32_t)(rx1), \
        (uint32_t)(rx2), 0u \
    }

MAKE_DIR2_VT(vt_info,   info_check,   info_send);
MAKE_DIR2_VT(vt_peek,   peek_check,   peek_send);
MAKE_DIR1_VT(vt_poke,   poke_check,   poke_rx_first,    poke_rx_next);
MAKE_DIR1_VT(vt_cmd,    cmd_check,    cmd_rx_first,     op_next_noop);
MAKE_DIR2_VT(vt_cmdres, cmdres_check, cmdres_send);
MAKE_DIR2_VT(vt_fsls,   fsls_check,   fsls_send);
MAKE_DIR1_VT(vt_fspath, fspath_check, fspath_rx_first,  op_next_noop);
MAKE_DIR2_VT(vt_fsread, fsread_check, fsread_send);
MAKE_DIR1_VT(vt_fswr,   fswrite_check,fswrite_rx_first, fswrite_rx_next);
MAKE_DIR2_VT(vt_log,    log_check,    log_send);
MAKE_DIR2_VT(vt_frame,  frame_check,  frame_send);

static kphb_ptp_op_t g_ops[11];

static void reg_one(uint32_t holder, uint32_t *fac, int idx, uint16_t code,
                    uint8_t dir, const uint32_t *vt) {
    kphb_ptp_op_t *op = &g_ops[idx];
    mem_zero(op, sizeof(*op));
    ((void (*)(void *))FW_PTP_OP_CTOR)(op);
    op->vtable = vt;
    uint32_t buf   = (dir == 1u) ? fac[0x18 / 4] : fac[0x1C / 4];
    uint32_t xfer  = (dir == 1u) ? fac[0x3C / 4] : (dir == 2u ? fac[0x38 / 4] : 0u);
    ((void (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))FW_PTP_OP_SET_DEPS)(
        op, buf, fac[0x34 / 4], fac[0x30 / 4], fac[0x10 / 4], xfer);
    ((void (*)(uint32_t, uint16_t, void *, uint8_t))FW_PTP_OP_REG)(holder, code, op, dir);
}

static int register_ptp_ops(void) {
    if (g_ptp_registered) return 1;
    uint32_t *fac = (uint32_t *)FW_PTP_FACTORY;
    uint32_t holder = fac[0x04 / 4];
    if (!holder || !fac[0x18 / 4] || !fac[0x1C / 4] || !fac[0x34 / 4]) return 0;
    if (((uint32_t (*)(uint32_t, uint32_t))FW_PTP_OP_FIND)(holder, OP_KPHB_INFO) != 0u) {
        g_ptp_registered = 1;
        return 1;
    }
    reg_one(holder, fac, 0, OP_KPHB_INFO,     2u, vt_info);
    reg_one(holder, fac, 1, OP_KPHB_PEEK,     2u, vt_peek);
    reg_one(holder, fac, 2, OP_KPHB_POKE,     1u, vt_poke);
    reg_one(holder, fac, 3, OP_KPHB_CMD,      1u, vt_cmd);
    reg_one(holder, fac, 4, OP_KPHB_CMD_RES,  2u, vt_cmdres);
    reg_one(holder, fac, 5, OP_KPHB_FS_LS,    2u, vt_fsls);
    reg_one(holder, fac, 6, OP_KPHB_FS_PATH,  1u, vt_fspath);
    reg_one(holder, fac, 7, OP_KPHB_FS_READ,  2u, vt_fsread);
    reg_one(holder, fac, 8, OP_KPHB_FS_WRITE, 1u, vt_fswr);
    reg_one(holder, fac, 9, OP_KPHB_LOG,      2u, vt_log);
    reg_one(holder, fac, 10, OP_KPHB_FRAME,   2u, vt_frame);
    g_ptp_registered = 1;
    api->printf("[AGENT] registered 11 KPHB PTP ops (0x9F00..0x9F0A, total=%u)\n",
                (uint32_t)*(const volatile uint16_t *)(holder + 0x322u));
    return 1;
}

/* End-to-end in-guest self-test of all 11 custom KPHB PTP opcodes through the real firmware
 * PtpInstanceHolder, PtpOperationSend/Recv vtables, TranslateBuffer, and PtpResponse. */
#define FW_PTP_SESSION_STATE 0x41001760u  /* DAT_4069f63c? Checked dynamically via rx_data */

static int ptp_invoke_dir2(uint32_t holder, uint32_t *fac, uint16_t code,
                           uint32_t p0, uint32_t p1, uint32_t p2, uint32_t *len_out, uint16_t *resp_code_out) {
    uint32_t *op = (uint32_t *)((uint32_t (*)(uint32_t, uint32_t))FW_PTP_OP_FIND)(holder, code);
    if (!op) return -1;
    uint32_t *rxd = (uint32_t *)fac[0x30 / 4];
    uint32_t *rsp = (uint32_t *)fac[0x34 / 4];
    rxd[0] = 32u;
    rxd[1] = code;
    rxd[2] = 1u;  /* session open */
    rxd[3] = 0u;  /* tid=0 accepted when *DAT_4069f63c != 0, else force check bypass via CheckParams */
    rxd[5] = p0;
    rxd[6] = p1;
    rxd[7] = p2; rxd[8] = 0; rxd[9] = 0;
    /* Set op->params and reset response the same way FUN_40a2aa38 does */
    ((void (*)(void *))0x4069F478u)(op);
    ((void (*)(void *))0x4069F564u)(op);
    uint32_t *vt = (uint32_t *)op[0];
    uint32_t ok = ((uint32_t (*)(void *))vt[3])(op);
    uint32_t dlen = 0;
    if (ok) {
        dlen = ((uint32_t (*)(void *))vt[7])(op);
        ((void (*)(void *))vt[4])(op);
        ((uint32_t (*)(void *))vt[5])(op);
        ((void (*)(void *, uint16_t, uint32_t))0x4069F398u)(op, code, dlen + 12u);
    }
    if (len_out) *len_out = dlen;
    if (resp_code_out) *resp_code_out = *(const volatile uint16_t *)((uint8_t *)rsp + 0x10u);
    return ok ? 1 : 0;
}

static int ptp_invoke_dir1(uint32_t holder, uint32_t *fac, uint16_t code,
                           uint32_t p0, uint32_t p1, const void *data, uint32_t dlen,
                           uint16_t *resp_code_out) {
    uint32_t *op = (uint32_t *)((uint32_t (*)(uint32_t, uint32_t))FW_PTP_OP_FIND)(holder, code);
    if (!op) return -1;
    uint32_t *rxd = (uint32_t *)fac[0x30 / 4];
    uint32_t *rsp = (uint32_t *)fac[0x34 / 4];
    uint32_t *rxbuf = (uint32_t *)fac[0x18 / 4];
    rxd[0] = 32u; rxd[1] = code; rxd[2] = 1u; rxd[3] = 0u;
    rxd[5] = p0; rxd[6] = p1; rxd[7] = 0; rxd[8] = 0; rxd[9] = 0;
    ((void (*)(void *))0x4069F478u)(op);
    ((void (*)(void *))0x4069F564u)(op);
    uint32_t *vt = (uint32_t *)op[0];
    uint32_t ok = ((uint32_t (*)(void *))vt[3])(op);
    if (ok) {
        rxd[0] = dlen + 12u;
        if (dlen) mem_copy((uint8_t *)rxbuf[2] + 12u, data, dlen);
        ((uint32_t (*)(void *, void *))vt[5])(op, (void *)fac[0x3C / 4]);
    }
    if (resp_code_out) *resp_code_out = *(const volatile uint16_t *)((uint8_t *)rsp + 0x10u);
    return ok ? 1 : 0;
}

static int frame_dump(const char *path, const void *p, uint32_t n) {
    uint32_t h = 0;
    api->file_delete(path);
    if (!api->file_open(path, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, p, n);
    api->file_close(h);
    return ok;
}

static int run_ptp_selftest(void) {
    if (!register_ptp_ops()) return -1;
    uint32_t *fac = (uint32_t *)FW_PTP_FACTORY;
    uint32_t holder = fac[0x04 / 4];
    uint32_t *txbuf = (uint32_t *)fac[0x1C / 4];
    uint32_t *rsp = (uint32_t *)fac[0x34 / 4];
    uint32_t dlen = 0;
    uint16_t rc = 0;

    /* 1. KPHB_INFO (0x9F00) */
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_INFO, 0, 0, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen != sizeof(kphb_info_t)) return -10;
    const kphb_info_t *inf = (const kphb_info_t *)((const uint8_t *)txbuf[2] + 12u);
    if (inf->magic != KPHB_MAGIC || inf->proto_ver != 2u) return -11;

    /* 2. KPHB_PEEK (0x9F01) & KPHB_POKE (0x9F02) */
    static volatile uint32_t poke_target = 0x11223344u;
    uint32_t new_val = 0xCAFEBABEu;
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_POKE, (uint32_t)&poke_target, 1u, &new_val, 4u, &rc) != 1 || rc != PTP_OK) return -20;
    if (poke_target != 0xCAFEBABEu) return -21;
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_PEEK, (uint32_t)&poke_target, 4u, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen != 4u) return -22;
    if (*(const uint32_t *)((const uint8_t *)txbuf[2] + 12u) != 0xCAFEBABEu) return -23;

    /* 3. KPHB_FS_PATH (0x9F06) safety guard: refuse deleting C:\FWDC232B.BIN */
    static const char bad_fw[] = "C:\\FWDC232B.BIN";
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_PATH, 1u, 0, bad_fw, sizeof(bad_fw) - 1u, &rc) != 1 || rc != PTP_ACCESS_DENIED) return -30;

    /* 4. KPHB_FS_PATH + KPHB_FS_WRITE (0x9F08) + stat + KPHB_FS_READ (0x9F07) + KPHB_FS_LS (0x9F05) + delete */
    static const char tf[] = "C:\\KPHB\\PTPTEST.TXT";
    static const char body[] = "HelloKP-PTP-9F08!";
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_PATH, 0u, 0, tf, sizeof(tf) - 1u, &rc) != 1 || rc != PTP_OK) return -40;
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_WRITE, 0u, 0, body, sizeof(body) - 1u, &rc) != 1 || rc != PTP_OK) return -41;
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_PATH, 3u, 0, tf, sizeof(tf) - 1u, &rc) != 1 || rc != PTP_OK) return -42;
    if (rsp[0x1C / 4] != 1u || rsp[0x20 / 4] != sizeof(body) - 1u) return -43;
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_FS_READ, 0u, 1024u, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen != sizeof(body) - 1u) return -44;
    const uint8_t *rdp = (const uint8_t *)txbuf[2] + 12u;
    for (uint32_t i = 0; i < dlen; i++) if (rdp[i] != (uint8_t)body[i]) return -45;

    static const char kdir[] = "C:\\KPHB";
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_PATH, 0u, 0, kdir, sizeof(kdir) - 1u, &rc) != 1 || rc != PTP_OK) return -50;
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_FS_LS, 0u, 0u, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen == 0u) return -51;

    if (ptp_invoke_dir1(holder, fac, OP_KPHB_FS_PATH, 1u, 0, tf, sizeof(tf) - 1u, &rc) != 1 || rc != PTP_OK) return -52;

    /* 5. KPHB_LOG (0x9F09): must contain firmware Log() lines (e.g. New Mode Id) */
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_LOG, 0u, 4096u, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen == 0u) return -60;

    /* 6. KPHB_CMD (0x9F03, async=1) + execute + KPHB_CMD_RES (0x9F04) */
    /* Save current res/rlen because ptptest runs inside run_script_buf */
    static char saved_res[256];
    uint32_t saved_rlen = rlen;
    uint32_t save_n = (saved_rlen < sizeof(saved_res)) ? saved_rlen : sizeof(saved_res);
    mem_copy(saved_res, res, save_n);
    static const char rcmd[] = "ping\r\n";
    if (ptp_invoke_dir1(holder, fac, OP_KPHB_CMD, 1u, 0u, rcmd, sizeof(rcmd) - 1u, &rc) != 1 || rc != PTP_OK) return -70;
    process_rpc_if_pending();
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_CMD_RES, 0u, 1024u, 0u, &dlen, &rc) != 1 || rc != PTP_OK || dlen < 7u) return -71;
    const char *cr = (const char *)txbuf[2] + 12u;
    if (cr[0] != 'p' || cr[1] != 'i' || cr[2] != 'n' || cr[3] != 'g') return -72;
    mem_copy(res, saved_res, save_n);
    rlen = saved_rlen;

    /* 7. KPHB_FRAME (0x9F0A): raw OSD, RLE OSD (both saved for the host-side decode check), then the
     *    returned hashes must send 0 OSD bytes */
    const uint32_t *fh = (const uint32_t *)((const uint8_t *)txbuf[2] + 12u);
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_FRAME, 0x07u, 0u, 0u, &dlen, &rc) != 1 || rc != PTP_OK
        || fh[0] != FRAME_MAGIC || !(fh[1] & 0x60u) || (fh[1] & 0x18u)) return -80;
    if (!frame_dump("C:\\KPHB\\FRAMERAW.BIN", fh, dlen)) return -81;
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_FRAME, 0x0Fu, 0u, 0u, &dlen, &rc) != 1 || rc != PTP_OK
        || fh[0] != FRAME_MAGIC || !(fh[1] & 0x06u)) return -82;
    if (!frame_dump("C:\\KPHB\\FRAMERLE.BIN", fh, dlen)) return -83;
    uint32_t h0 = fh[7], h1 = fh[10], lv = fh[5];
    if (ptp_invoke_dir2(holder, fac, OP_KPHB_FRAME, 0x0Fu, h0, h1, &dlen, &rc) != 1 || rc != PTP_OK
        || fh[8] != 0u || fh[11] != 0u || (fh[1] & 0x06u) || dlen != 48u + lv) return -84;

    return 0;
}

/* --- Emulator link (QEMU only; qemu/hw/misc/kp-hostlink.c, docs/usb-live.md "Emulator link") ---
 * The same PTP containers as USB bulk, through a mailbox QEMU maps at HL_BASE. The real KP has nothing there and an
 * access could hang it, so hostlink_enabled() reads the device only after the RAM marker the QEMU kp machine writes
 * and C:\KPHB\HOSTLINK.ON were both found. On the real KP the marker check (16 bytes of RAM) is all that runs. */
#define HL_BASE             0x3BFF0000u
#define HL_MARK_ADDR        0x48FFFFF0u   /* top of the KPHB app slots (qemu/hw/arm/kp.c) */
#define HL_MAGIC            0x4C48504Bu   /* "KPHL" */
#define HL_REG(off)         (*(volatile uint32_t *)(HL_BASE + (off)))
#define HL_STATUS           0x04u         /* bit 0 message pending, bit 1 host connected */
#define HL_RX_LEN           0x08u
#define HL_ADDR             0x0Cu
#define HL_LEN              0x10u
#define HL_OFF              0x14u
#define HL_CMD              0x18u         /* 1 copy from OFF, 2 drop, 3 send */
#define HOSTLINK_PATH       "C:\\KPHB\\HOSTLINK.ON"
#define FW_PTP_SESSION_TID  0x41001764u   /* last transaction ID FUN_4069f4c8 accepted */
#define PTP_NOT_SUPPORTED   0x2005u

static const char hl_mark[16] = "KPHB QEMU LINK1";
static int g_hl_on;
static int g_hl_tid;

static int hostlink_enabled(void) {
    const volatile uint8_t *m = (const volatile uint8_t *)HL_MARK_ADDR;
    for (uint32_t i = 0; i < sizeof(hl_mark); i++) {
        if (m[i] != (uint8_t)hl_mark[i]) return 0;
    }
    uint32_t h = 0;
    if (!api->file_open(HOSTLINK_PATH, KPHB_O_RDONLY, &h)) return 0;
    api->file_close(h);
    return HL_REG(0) == HL_MAGIC;
}

static void hl_copy(void *dst, uint32_t off, uint32_t len) {
    HL_REG(HL_ADDR) = (uint32_t)dst;
    HL_REG(HL_OFF) = off;
    HL_REG(HL_LEN) = len;
    __asm__ volatile("dsb" ::: "memory");   /* the device reads and writes RAM behind the compiler's back */
    HL_REG(HL_CMD) = 1u;
    __asm__ volatile("dsb" ::: "memory");
}

static void hl_send(const void *src, uint32_t len) {
    HL_REG(HL_ADDR) = (uint32_t)src;
    HL_REG(HL_LEN) = len;
    __asm__ volatile("dsb" ::: "memory");
    HL_REG(HL_CMD) = 3u;
}

static void hl_resp(uint32_t code, uint32_t tid, uint32_t n, const uint32_t *p) {
    uint32_t c[8];
    c[0] = 12u + 4u * n;
    c[1] = 3u | (code << 16);
    c[2] = tid;
    for (uint32_t i = 0; i < n; i++) c[3 + i] = p[i];
    hl_send(c, c[0]);
}

/* Host -> camera data phase: the data container goes straight into the op's receive buffer, in chunks of its size,
 * as the USB path hands it over (vt[5] the first chunk with the 12-byte header, vt[6] the rest). */
static int hl_recv_data(uint32_t *op, uint32_t ok, uint32_t *fac, uint32_t tid) {
    while ((HL_REG(HL_STATUS) & 3u) == 2u) api->sleep_ms(1);
    uint32_t total = HL_REG(HL_RX_LEN), h[3] = {0, 0, 0};
    hl_copy(h, 0, 12u);
    if (!total || (h[1] & 0xFFFFu) != 2u || h[2] != tid) return 0;   /* no data phase: leave it for the next command */
    uint32_t *vt = (uint32_t *)op[0], *rb = (uint32_t *)op[4], cap = rb[0];
    if (ok) {
        ((uint32_t *)fac[0x30 / 4])[0] = total;
        for (uint32_t off = 0; off < total;) {
            uint32_t n = (total - off > cap) ? cap : total - off;
            hl_copy((void *)rb[2], off, n);
            ((uint32_t (*)(void *, void *))vt[off ? 6 : 5])(op, (void *)fac[0x3C / 4]);
            off += n;
        }
    }
    HL_REG(HL_CMD) = 2u;
    return 1;
}

/* One transaction through the stock PtpInstanceHolder: data-phase ops step by step as ptp_invoke_dir1/dir2 do,
 * no-data ops through their own Execute; OpenSession/CloseSession are answered here (no USB session behind them). */
static void hl_transaction(void) {
    uint32_t cmd[8], len = HL_REG(HL_RX_LEN);
    mem_zero(cmd, sizeof(cmd));
    hl_copy(cmd, 0, len < sizeof(cmd) ? len : sizeof(cmd));
    HL_REG(HL_CMD) = 2u;
    uint32_t code = cmd[1] >> 16, tid = cmd[2];
    if ((cmd[1] & 0xFFFFu) != 1u || len > sizeof(cmd)) return;   /* a stray data container */
    if (code == 0x1002u || code == 0x1003u) {
        hl_resp(PTP_OK, tid, 0, 0);
        return;
    }
    uint32_t *fac = (uint32_t *)FW_PTP_FACTORY, holder = fac[0x04 / 4];
    uint32_t *op = holder ? (uint32_t *)((uint32_t (*)(uint32_t, uint32_t))FW_PTP_OP_FIND)(holder, code) : 0;
    if (!op) {
        hl_resp(PTP_NOT_SUPPORTED, tid, 0, 0);
        return;
    }
    uint8_t dir = *((const uint8_t *)op + 0x1Au);
    uint32_t *rxd = (uint32_t *)fac[0x30 / 4], *rsp = (uint32_t *)fac[0x34 / 4], *vt = (uint32_t *)op[0];
    rxd[0] = len;
    rxd[1] = code;
    if (!rxd[2]) rxd[2] = 1u;                                     /* session open */
    rxd[3] = *(const volatile uint32_t *)FW_PTP_SESSION_TID + 1u;   /* the ID FUN_4069f4c8 expects next */
    for (uint32_t i = 0; i < 5u; i++) rxd[5 + i] = cmd[3 + i];
    uint32_t *tb = (uint32_t *)op[4], dlen = 0;
    int data_out = 0;
    if (dir == 0u) {
        ((uint32_t (*)(void *, void *, void *))vt[2])(op, rxd, 0);
    } else {
        ((void (*)(void *))0x4069F478u)(op);
        ((void (*)(void *))0x4069F564u)(op);
        uint32_t ok = ((uint32_t (*)(void *))vt[3])(op);
        if (dir == 1u) {
            if (ok) {
                uint32_t *xfer = (uint32_t *)op[5];
                *(uint16_t *)((uint8_t *)xfer + 8u) = (uint16_t)code;   /* as PtpOperationRecv::Execute */
                xfer[0x10 / 4] = rxd[3];
                ((void (*)(void *))vt[4])(op);
            }
            hl_recv_data(op, ok, fac, tid);
        } else if (ok) {
            dlen = ((uint32_t (*)(void *))vt[7])(op);
            ((void (*)(void *))vt[4])(op);
            if (dlen + 12u > tb[0] && (code & 0xFF00u) == 0x9F00u) {
                /* KPHB ops cap their data to the buffer; only stock senders have the vt[6] next-block step used below */
                ((void (*)(void *, uint32_t))FW_PTP_SET_RESP)(op, PTP_GENERAL_ERR);
            } else if (((uint32_t (*)(void *))vt[5])(op) == 9u) {
                if (*(const volatile uint16_t *)((uint8_t *)rsp + 0x10u) == PTP_OK)
                    ((void (*)(void *, uint32_t))FW_PTP_SET_RESP)(op, PTP_GENERAL_ERR);
            } else {
                ((void (*)(void *, uint16_t, uint32_t))0x4069F398u)(op, (uint16_t)code, dlen + 12u);
                data_out = 1;
            }
        }
    }
    if (data_out) {
        uint32_t *d = (uint32_t *)tb[2];
        d[0] = dlen + 12u;
        d[1] = 2u | (code << 16);
        d[2] = tid;
        /* Stock sender chunks (PtpGetObject vt[5] first block = cap-12 bytes, vt[6] next block = cap bytes): the file
         * read is asynchronous (PtpBackgroundFileAccess, FUN_40a0d3d0 waits for it). One container header, then the
         * continuation bytes raw, as USB bulk-in carries them. A failed block ends the data short (host times out). */
        uint32_t cap = tb[0], first = dlen + 12u > cap ? cap : dlen + 12u, rem = dlen + 12u - first;
        void *bg = (void *)((uint32_t (*)(void))0x40A0D388u)();
        if (rem) ((void (*)(void *))0x40A0D3D0u)(bg);
        hl_send(d, first);
        while (rem) {
            if (((uint32_t (*)(void *))vt[6])(op) == 9u) break;
            ((void (*)(void *))0x40A0D3D0u)(bg);
            uint32_t n = rem > cap ? cap : rem;
            hl_send((void *)tb[2], n);
            rem -= n;
        }
    }
    uint32_t n = rsp[0x30 / 4];
    hl_resp(*(const volatile uint16_t *)((uint8_t *)rsp + 0x10u), tid, n > 5u ? 5u : n, &rsp[0x1C / 4]);
}

static void hostlink_task(uint32_t exinf) {
    (void)exinf;
    for (;;) {
        if (HL_REG(HL_STATUS) & 1u) hl_transaction();
        else api->sleep_ms(1);
    }
}

/* Agent loop: start the link task once, and the PTP session (big send buffer) the way usbstart does */
static void hostlink_tick(void) {
    if (!g_hl_tid) {
        static t_ctsk_t c;
        void *stk = api->alloc(0x4000u);
        if (!stk) return;
        c.tskatr = 2u;   /* TA_ACT */
        c.task = (uint32_t)hostlink_task;
        c.itskpri = 16u;
        c.stksz = 0x4000u;
        c.stk = (uint32_t)stk;
        g_hl_tid = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&c);
        if (g_hl_tid <= 0) {
            api->free(stk);
            g_hl_tid = 0;
            return;
        }
        api->printf("[AGENT] hostlink on (task %d)\n", g_hl_tid);
    }
    static int usb_tried;
    if (!usb_tried && g_usb_state == 0 && get_gui_mode_id() == 1u) {
        usb_tried = 1;
        usb_start();
    }
}

/* Boot-ROM window reader: L1 entry 0x120 (VA = PA 0x12000000) exists on the KP with AP=00 (0x12004026). It is opened to
 * AP=3 for the copy and put back after. No TLB maintenance from User mode; the entry was never accessed (same reasoning
 * as init_rw_window()). A read the bus never answers hangs the camera (seen at 0xFFFE0000), so each 4 KiB chunk is
 * appended to the card before the next is read. first[0] = old L1 entry, first[1..3] = first ROM words read. */
#define ROMWIN_IX    0x120u
#define ROM_OUT      "C:\\ROMTAIL.BIN"

static int rom_dump(uint32_t a, uint32_t n, uint32_t *first) {
    static uint32_t buf[1024];
    volatile uint32_t *l1 = (volatile uint32_t *)api->mmu_l1_table;
    if (!l1) return -1;
    const uint32_t old = l1[ROMWIN_IX];
    first[0] = old;
    if ((old & 3u) != 2u || (old & 0xFFF00000u) != 0x12000000u) return -2;   /* not the expected section: do nothing */
    l1[ROMWIN_IX] = old | 0xC00u;
    api->dcache_clean((const void *)&l1[ROMWIN_IX], 4u);
    __asm__ volatile("dsb\n\tisb" ::: "memory");
    const volatile uint32_t *src = (const volatile uint32_t *)a;
    for (int i = 1; i < 4; i++) first[i] = src[i - 1];
    api->file_delete(ROM_OUT);
    uint32_t done = 0;
    int rc = 0;
    while (done < n) {
        uint32_t c = (n - done > sizeof(buf)) ? (uint32_t)sizeof(buf) : (n - done);
        const volatile uint32_t *p = (const volatile uint32_t *)(a + done);
        for (uint32_t i = 0; i < c / 4u; i++) buf[i] = p[i];
        uint32_t h = 0;
        if (!(api->file_open(ROM_OUT, KPHB_O_APPEND, &h) || api->file_open(ROM_OUT, KPHB_O_CREATE, &h))) { rc = -3; break; }
        api->file_write(h, buf, c);
        api->file_close(h);
        done += c;
        api->printf("[AGENT] romtail: %u / %u\n", done, n);
    }
    l1[ROMWIN_IX] = old;                                  /* put the entry back */
    api->dcache_clean((const void *)&l1[ROMWIN_IX], 4u);
    __asm__ volatile("dsb\n\tisb" ::: "memory");
    return rc < 0 ? rc : (int)done;
}

/* --- Colour look: C:\KPHB\LOOK.BIN = "KLK1", u32 count, count x (u32 addr, u32 value), little endian ---
 * Writes the multi-axis colour (MC) data the firmware refills the MC object from on every shot: the 12 sector
 * matrices in ROM (0x40B9D358..) and the static parameter sets (MCB, MCID, tail table). Applied once, after the
 * firmware has built the sets (they are rebuilt from ROM at boot and would overwrite an earlier write). RAM only:
 * a power cycle without the file gives the stock look. Every record must lie inside the two windows below. */
#define LOOK_PATH       "C:\\KPHB\\LOOK.BIN"
#define LOOK_LOG        "C:\\KPHB\\LOOK.LOG"
#define LOOK_MAGIC      0x314B4C4Bu     /* "KLK1" */
#define LOOK_MAX        512u
#define LOOK_MAT0       0x40B9D358u     /* 12 sector matrices, then the limits (12 x 6) */
#define LOOK_MAT1       0x40B9D628u
#define LOOK_SET0       0x41056928u     /* parameter sets 1, 2, 3 (0x70 B each) */
#define LOOK_SET1       0x41056A78u
#define LOOK_SET_RDY1   (0x41056928u + 0x58u)   /* S+0x58 = 0x41008D54 once the boot code has built set 1 */
#define LOOK_SET_RDY2   (0x41056998u + 0x58u)
#define LOOK_SET_PTR    0x41008D54u
#define LOOK_CC0        0x40B76620u     /* Custom Image ROM matrices: 11 x 18 B at 0x40B76622 (read on preset select) */
#define LOOK_CC1        0x40B766E8u

static uint32_t g_look_buf[2u + 2u * LOOK_MAX];
static int g_look_pending;
static uint32_t g_look_t0;

static int look_addr_ok(uint32_t a) {
    if (a & 3u) return 0;
    return (a >= LOOK_MAT0 && a < LOOK_MAT1) || (a >= LOOK_SET0 && a < LOOK_SET1) ||
           (a >= LOOK_CC0 && a < LOOK_CC1);
}

static int look_sets_ready(void) {
    return *(volatile uint32_t *)LOOK_SET_RDY1 == LOOK_SET_PTR && *(volatile uint32_t *)LOOK_SET_RDY2 == LOOK_SET_PTR;
}

static void look_log(const char *msg, uint32_t a, uint32_t b) {
    char line[96];
    uint32_t n = 0;
    while (msg[n] && n < 60u) { line[n] = msg[n]; n++; }
    const char *hx = "0123456789abcdef";
    for (int k = 0; k < 2; k++) {
        uint32_t v = k ? b : a;
        line[n++] = ' ';
        for (int i = 7; i >= 0; i--) line[n++] = hx[(v >> (4 * i)) & 15u];
    }
    line[n++] = '\n';
    line[n] = 0;
    api->printf("[AGENT] look: %s", line);
    uint32_t h = 0;
    if (api->file_open(LOOK_LOG, KPHB_O_APPEND, &h) || api->file_open(LOOK_LOG, KPHB_O_CREATE, &h)) {
        api->file_write(h, line, n);
        api->file_close(h);
    }
}

/* returns the number of words written, or -1 (nothing written) */
/* --- Look sets and strength (launcher menu rows, `style`) ---
 * C:\KPHB\STYLE.CFG = "<set> <strength>\r\n", set = stock | film | modern | adobe | kf; no file = film 100 (what a card
 * without the file always did). film = C:\KPHB\FILMS + LOOK.BIN, modern / adobe / kf = their own folder with Pnn.LK / .TN /
 * .LUT and MATRIX.BIN (kp2 tools/kpsets.py), stock = the camera's own looks. Strength blends every stage from stock:
 * matrix slots (from FILMS\STOCK.MX), hue sector matrices (from identity), tone table (from FILMS\STOCK.TN) and the
 * 3D LUT's deltas. A matrix slot is read by the firmware when a preset is selected. */
#define STYLE_CFG       "C:\\KPHB\\STYLE.CFG"
#define STYLE_N         5u
#define STYLE_STOCK     0u
#define STYLE_FILM      1u
static const char *const STYLE_NAME[STYLE_N] = { "stock", "film", "modern", "adobe", "kf" };
static const char *const STYLE_DIR[STYLE_N]  = { "", "C:\\KPHB\\FILMS\\", "C:\\KPHB\\MODERN\\", "C:\\KPHB\\ADOBE\\",
                                                "C:\\KPHB\\KF\\" };
static uint32_t g_style = STYLE_FILM, g_pct = 100u;

/* p: 40 bytes. The set's folder + name */
static char *style_path(char *p, uint32_t set, const char *name) {
    int n = 0;
    for (const char *d = STYLE_DIR[set]; *d; d++) p[n++] = *d;
    while (*name && n < 39) p[n++] = *name++;
    p[n] = 0;
    return p;
}

/* "Pnn.EXT" in the set's folder; ext is 2 or 3 chars */
static char *style_preset(char *p, uint32_t set, uint32_t id, const char *ext) {
    char name[8] = { 'P', (char)('0' + id / 10u), (char)('0' + id % 10u), '.', ext[0], ext[1], ext[2], 0 };
    return style_path(p, set, name);
}

/* a + (b - a) * pct / 100, rounded */
static int blend(int a, int b, int pct) {
    int d = (b - a) * pct;
    return a + (d >= 0 ? d + 50 : d - 50) / 100;
}

/* The 108 hue-sector words of the look in g_look_buf (n records) pulled towards identity; the diagonal takes the
 * rounding so that each row keeps its blended sum. */
static void look_blend_sectors(uint32_t n, int pct) {
    for (uint32_t i = 0; i + 2u < n; i++) {
        uint32_t a = g_look_buf[2u + 2u * i];
        if (a < LOOK_MAT0 || a >= LOOK_MAT0 + 108u * 4u) continue;
        uint32_t k = (a - LOOK_MAT0) / 4u;
        if (k % 3u) continue;                                        /* first word of a row */
        if (g_look_buf[2u + 2u * (i + 1u)] != a + 4u || g_look_buf[2u + 2u * (i + 2u)] != a + 8u) continue;
        uint32_t diag = (k / 3u) % 3u;
        int sum = 0, out_sum = 0, v[3];
        for (uint32_t c = 0; c < 3u; c++) {
            int w = (int)g_look_buf[3u + 2u * (i + c)];
            v[c] = blend(c == diag ? 1024 : 0, w, pct);
            sum += w;
            out_sum += v[c];
        }
        v[diag] += blend(1024, sum, pct) - out_sum;
        for (uint32_t c = 0; c < 3u; c++) g_look_buf[3u + 2u * (i + c)] = (uint32_t)v[c];
    }
}

static int look_apply_pct(const char *path, int pct);
static int look_apply(const char *path) { return look_apply_pct(path, 100); }

static int look_apply_pct(const char *path, int pct) {
    uint32_t h = 0, size = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) { look_log("cannot open file", 0, 0); return -1; }
    api->file_size(h, &size);
    if (size < 8u || size > sizeof(g_look_buf)) { api->file_close(h); look_log("bad size", size, 0); return -1; }
    int ok = api->file_read(h, g_look_buf, size);
    api->file_close(h);
    if (!ok) { look_log("read failed", size, 0); return -1; }
    uint32_t n = g_look_buf[1];
    if (g_look_buf[0] != LOOK_MAGIC || n == 0u || n > LOOK_MAX || size != 8u + 8u * n) {
        look_log("bad header", g_look_buf[0], n);
        return -1;
    }
    for (uint32_t i = 0; i < n; i++) {          /* validate everything before the first write */
        if (!look_addr_ok(g_look_buf[2u + 2u * i])) { look_log("address refused", g_look_buf[2u + 2u * i], i); return -1; }
    }
    if (pct != 100) look_blend_sectors(n, pct);
    init_rw_window();
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = g_look_buf[2u + 2u * i], w = g_look_buf[3u + 2u * i];
        uint32_t dst = (v >= RAM_BASE && v < RAM_RO_END) ? ((v - RAM_BASE) + g_rw_base) : v;
        *(volatile uint32_t *)dst = w;
        cache_sync_range(v, 4u);
    }
    return (int)n;
}

#define MX_WORDS        ((LOOK_CC1 - LOOK_CC0) / 4u)
static uint32_t g_mx_stock[MX_WORDS], g_mx_set[MX_WORDS];

/* the words of a KLK1 file that fall in the matrix window, into w[]; returns how many */
static int mx_read(const char *path, uint32_t *w) {
    uint32_t h = 0, size = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    api->file_size(h, &size);
    int ok = size >= 8u && size <= sizeof(g_look_buf) && api->file_read(h, g_look_buf, size);
    api->file_close(h);
    if (!ok || g_look_buf[0] != LOOK_MAGIC || g_look_buf[1] > LOOK_MAX || size != 8u + 8u * g_look_buf[1]) return 0;
    int got = 0;
    for (uint32_t i = 0; i < g_look_buf[1]; i++) {
        uint32_t a = g_look_buf[2u + 2u * i];
        if (a < LOOK_CC0 || a >= LOOK_CC1 || (a & 3u)) continue;
        w[(a - LOOK_CC0) / 4u] = g_look_buf[3u + 2u * i];
        got++;
    }
    return got;
}

/* The Custom Image matrix slots of the current set at the current strength. Only slots the set changes (against
 * FILMS\\STOCK.MX, the firmware's own) are written; the value such a slot held before the first write is kept and is
 * what the strength blends from and what comes back when a set leaves the slot alone. So the patcher's matrix mods
 * on other slots stay. Without STOCK.MX (a card from before the sets) the film set's LOOK.BIN is applied as it is. */
static int16_t g_mx_orig[11][9];
static uint32_t g_mx_mask;

static int style_matrix(void) {
    char p[40];
    if (mx_read("C:\\KPHB\\FILMS\\STOCK.MX", g_mx_stock) != (int)MX_WORDS)
        return g_style == STYLE_FILM ? look_apply(LOOK_PATH) : 0;
    for (uint32_t i = 0; i < MX_WORDS; i++) g_mx_set[i] = g_mx_stock[i];
    if (g_style == STYLE_FILM) mx_read(LOOK_PATH, g_mx_set);
    else if (g_style != STYLE_STOCK) mx_read(style_path(p, g_style, "MATRIX.BIN"), g_mx_set);
    const uint8_t *s = (const uint8_t *)g_mx_stock, *t = (const uint8_t *)g_mx_set;
    init_rw_window();
    volatile int16_t *live = (volatile int16_t *)((LOOK_CC0 + 2u - RAM_BASE) + g_rw_base);
    for (uint32_t m = 0; m < 11u; m++) {
        uint32_t at = 2u + 18u * m;                     /* the first slot is at LOOK_CC0 + 2 */
        int changes = 0;
        for (uint32_t b = 0; b < 18u; b++) changes |= s[at + b] != t[at + b];
        if (!changes) {
            if (g_mx_mask & (1u << m))
                for (uint32_t k = 0; k < 9u; k++) live[9u * m + k] = g_mx_orig[m][k];
            g_mx_mask &= ~(1u << m);
            continue;
        }
        if (!(g_mx_mask & (1u << m)))
            for (uint32_t k = 0; k < 9u; k++) g_mx_orig[m][k] = live[9u * m + k];
        g_mx_mask |= 1u << m;
        for (uint32_t row = 0; row < 3u; row++) {
            int v[3], sum = 0, orig = 0;
            for (uint32_t c = 0; c < 3u; c++) {
                uint32_t k = 3u * row + c;
                int b = (int16_t)(t[at + 2u * k] | (t[at + 2u * k + 1u] << 8));
                v[c] = blend(g_mx_orig[m][k], b, (int)g_pct);
                orig += g_mx_orig[m][k];
                sum += b;
            }
            v[row] += blend(orig, sum, (int)g_pct) - (v[0] + v[1] + v[2]);   /* rounding goes to the diagonal */
            for (uint32_t c = 0; c < 3u; c++) live[9u * m + 3u * row + c] = (int16_t)v[c];
        }
    }
    cache_sync_range(LOOK_CC0, MX_WORDS * 4u);
    return (int)MX_WORDS;
}

/* app_main loop: apply once as soon as the sets exist (give up after 30 s) */
static void look_tick(void) {
    if (!g_look_pending) return;
    if (!look_sets_ready()) {
        if (api->ticks_ms() - g_look_t0 > 30000u) { g_look_pending = 0; look_log("sets never ready", 0, 0); }
        return;
    }
    g_look_pending = 0;
    int n = style_matrix();
    if (n > 0) look_log("applied words", (uint32_t)n, api->ticks_ms() - g_look_t0);
}

static void look_boot(void) {
    uint32_t h = 0;
    if (!api->file_open(LOOK_PATH, KPHB_O_RDONLY, &h)) return;
    api->file_close(h);
    g_look_t0 = api->ticks_ms();
    g_look_pending = 1;
}

/* --- Tone post-curve (fw 1.31, Session 13u) ---
 * 0x4032c848 builds the 8-bit gamma LUTs as min(255, src[k] >> 6), or min(255, T[src[k]] >> 6) through the ROM u16
 * table T (16385 entries, 14-bit in and out) when byte +0x56 of the pass's parameter struct is set. The B2Y object
 * (vtable 0x40E12560, singleton slot 0x41055678) holds pass 1 at +0xC4 (set 1) and pass 2 at +0x11C (set 2); the
 * flags stay set across shots. RAM only: a power cycle restores the stock table and flags. */

/* the B2Y object, or 0 if anything does not look like fw 1.31's */
static uint32_t tone_obj(void) {
    uint32_t P = *(const volatile uint32_t *)TONE_SLOT;
    if (P < 0x42000000u || P >= 0x48000000u || (P & 3u)) return 0;
    if (*(const volatile uint32_t *)P != TONE_VTABLE) return 0;
    if (*(const volatile uint32_t *)(P + 0xC4u + 0x10u) != 0x41056928u) return 0;
    if (*(const volatile uint32_t *)(P + 0x11Cu + 0x10u) != 0x41056998u) return 0;
    return P;
}

static int tone_flags(uint32_t P, int on) {
    *(volatile uint8_t *)(P + TONE_FLAG1) = on ? 1u : 0u;
    *(volatile uint8_t *)(P + TONE_FLAG2) = on ? 1u : 0u;
    cache_sync_range(P + TONE_FLAG1, TONE_FLAG2 - TONE_FLAG1 + 1u);
    return 0;
}

static volatile uint16_t *tone_rw(void) {
    init_rw_window();
    return (volatile uint16_t *)((TONE_TABLE - RAM_BASE) + g_rw_base);
}

static int tone_table_inv(void) {
    volatile uint16_t *t = tone_rw();
    for (uint32_t i = 0; i < TONE_N; i++) t[i] = (uint16_t)(i < 16383u ? 16383u - i : 0u);
    cache_sync_range(TONE_TABLE, TONE_N * 2u);
    return 0;
}

/* whole file checked for size first; read in chunks through g_look_buf, so a short read leaves a partial table */
static uint32_t g_tn_stock[1024];
static int tone_table_file_pct(const char *path, int pct);
static int tone_table_file(const char *path) { return tone_table_file_pct(path, 100); }

/* pct < 100 blends from FILMS\STOCK.TN */
static int tone_table_file_pct(const char *path, int pct) {
    uint32_t h = 0, size = 0, done = 0, hs = 0, ssize = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return -1;
    api->file_size(h, &size);
    if (size != TONE_N * 2u) { api->file_close(h); return -1; }
    if (pct != 100) {
        if (!api->file_open("C:\\KPHB\\FILMS\\STOCK.TN", KPHB_O_RDONLY, &hs)) { api->file_close(h); return -1; }
        api->file_size(hs, &ssize);
        if (ssize != size) { api->file_close(hs); api->file_close(h); return -1; }
    }
    volatile uint16_t *t = tone_rw();
    while (done < size) {
        uint32_t c = size - done;
        if (c > 4096u) c = 4096u;
        if (!api->file_read(h, g_look_buf, c)) break;
        const uint16_t *s = (const uint16_t *)g_look_buf;
        if (pct != 100) {
            if (!api->file_read(hs, g_tn_stock, c)) break;
            const uint16_t *b = (const uint16_t *)g_tn_stock;
            for (uint32_t i = 0; i < c / 2u; i++) t[done / 2u + i] = (uint16_t)blend(b[i], s[i], pct);
        } else {
            for (uint32_t i = 0; i < c / 2u; i++) t[done / 2u + i] = s[i];
        }
        done += c;
    }
    api->file_close(h);
    if (pct != 100) api->file_close(hs);
    cache_sync_range(TONE_TABLE, TONE_N * 2u);
    return done == size ? 0 : -1;
}

/* --- Film looks (Session 13x): one film per Custom Image preset ---
 * C:\KPHB\FILMS\Pnn.LK (KLK1 words: MC sets + sector table) + Pnn.TN (tone table) for internal preset id nn (byte
 * 0x410848F6, follows the menu at once), STOCK.LK + STOCK.TN for presets without files. Enabled when STOCK.TN exists
 * at boot; the film matrices come from LOOK.BIN at boot (ROM slots, read when a preset is selected). The tone table
 * reaches the JPEG only with Shadow Correction on. Built by kp2/tools/kpfilms.py. */
#define FILM_ID         0x410848F6u
#define FILM_STOCK_LK   "C:\\KPHB\\FILMS\\STOCK.LK"
#define FILM_STOCK_TN   "C:\\KPHB\\FILMS\\STOCK.TN"
static int g_film_on;
static int g_film_last = -1;    /* preset id handled last, -1 = none yet */
static int g_film_stock = 1;    /* the camera holds the stock look */
static uint32_t g_film_t;
/* No film work in the first seconds after start: a KP hung at power-on with the card in (2026-12-13), after the boot
 * LOOK.BIN and before the first film was logged. Cause not proven. The step lines (id, ms) show where a hang stops. */
#define FILM_DELAY_MS   5000u
static uint32_t g_film_boot_t;

static int file_present(const char *path) {
    uint32_t h = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return 0;
    api->file_close(h);
    return 1;
}

/* STYLE.CFG, before the look, film and LUT boots */
static void style_boot(void) {
    char b[24];
    uint32_t h = 0, size = 0;
    if (!api->file_open(STYLE_CFG, KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size >= sizeof(b)) size = sizeof(b) - 1u;
    if (!api->file_read(h, b, size)) size = 0;
    api->file_close(h);
    b[size] = 0;
    char *v = b;
    while (*v && *v != ' ') v++;
    if (*v) *v++ = 0;
    for (uint32_t i = 0; i < STYLE_N; i++)
        if (streq(b, STYLE_NAME[i])) g_style = i;
    uint32_t pct = 0;
    int digits = 0;
    for (; *v >= '0' && *v <= '9' && digits < 3; v++, digits++) pct = pct * 10u + (uint32_t)(*v - '0');
    if (digits) g_pct = pct > 100u ? 100u : pct;
}

static void film_boot(void) {
    g_film_on = file_present(FILM_STOCK_TN);
    g_film_boot_t = api->ticks_ms();
}

static void film_tick(void) {
    if (!g_film_on || g_look_pending) return;          /* boot LOOK.BIN (matrices) first */
    uint32_t now = api->ticks_ms();
    if (now - g_film_boot_t < FILM_DELAY_MS) return;
    if (now - g_film_t < 100u) return;
    g_film_t = now;
    if (!look_sets_ready()) return;
    uint32_t id = *(const volatile uint8_t *)FILM_ID;
    if (id > 99u || (int)id == g_film_last) return;
    g_film_last = (int)id;
    char lk[40], tn[40];
    int styled = id < 100u && g_style != STYLE_STOCK && g_pct != 0u;
    if (styled) {
        style_preset(lk, g_style, id, "LK");
        style_preset(tn, g_style, id, "TN");
        styled = file_present(tn);
    }
    if (styled) {
        look_log("film load id/ms", id, api->ticks_ms());
        int n = look_apply_pct(lk, (int)g_pct);
        look_log("film tone id/ms", id, api->ticks_ms());
        int t = tone_table_file_pct(tn, (int)g_pct);
        g_film_stock = 0;
        look_log((n > 0 && t == 0) ? "film preset/words" : "film FAILED preset/words", id, (uint32_t)n);
    } else if (!g_film_stock) {
        look_log("stock load id/ms", id, api->ticks_ms());
        int n = look_apply(FILM_STOCK_LK);
        look_log("stock tone id/ms", id, api->ticks_ms());
        int t = tone_table_file(FILM_STOCK_TN);
        g_film_stock = (n > 0 && t == 0);
        look_log(g_film_stock ? "stock preset/words" : "stock FAILED preset/words", id, (uint32_t)n);
    } else {
        look_log("no film id/ms", id, api->ticks_ms());
    }
}

/* --- Residual 3D LUT on stills (fw 1.31, Session 16b/16c; kp2/tools/kplut.py writes LUT.BIN) ---
 * One code word is changed, once per power cycle: the pass-1 `bl JpegEncodeProcess` (0x403b28e4) at 0x403b2b08 inside
 * the 3-pass rate-control wrapper 0x403b2a9c becomes `bl` to a 2-word veneer in the zero cave (0x40F64964..0x41000000,
 * unused; the agent's pool block is out of `bl` range), which jumps to lut_shim. The shim saves the arguments, runs
 * lut_pre(source descriptor, destination, entry sp) and tail-calls the original with the stack untouched, so passes 2
 * and 3 and the encode itself see the graded planes. Source descriptor: Y +4, C +8, w +0x10, h +0x12, pitch +0x14;
 * destination sampling byte +0x10 (1 = 4:2:2, C = interleaved CbCr, same pitch, h rows). Each still encodes main,
 * preview and thumbnail from three buffers filled before the first encode, so each is graded once, at its pass 1.
 * `lut on|off` only flips g_lut_on: the patch stays. Without user-mode ICIALLU a rewritten code word can stay stale in
 * the I-cache; with the patch kept for the whole power cycle a stale line means only a stock shot, never a jump into
 * missing code. The wrapper's caller (its saved lr, entry sp + 0x54) gates the grading to the still path.
 * RAM only: a power cycle restores everything. */
#include "kplut.h"
#define LUT_PATH        "C:\\KPHB\\LUT.BIN"
/* Master switch (launcher menu row "3D LUTs", `lut master on|off`): this file on the card = LUT grading off, kept over
 * power cycles; no file = on (the behaviour before the switch). The hook and the per-preset loads stay as they are, so
 * switching back on needs no I-cache step and takes the current preset's LUT at once. */
#define LUT_OFF_PATH    "C:\\KPHB\\LUT.OFF"
#define LUT_SITE        0x403B2B08u   /* pass 1 `bl 0x403b28e4` in 0x403b2a9c */
#define LUT_SITE_OLD    0xEBFFFF75u
#define LUT_VENEER      0x40F80000u   /* zero cave */
#define LUT_D2ML_LEN    0x1040u
#define LUT_NEV         16u

static kplut_table g_lut_tab;
static uint8_t g_lut_raw[LUT_D2ML_LEN];
static char g_lut_tag[8];
static volatile uint32_t g_lut_master = 1u;
static volatile uint32_t g_lut_on, g_lut_ready, g_lut_hooked, g_lut_swap, g_lut_gate_any;
static volatile uint32_t g_lut_calls, g_lut_graded, g_lut_busy;
static int g_lut_global, g_lut_presets, g_lut_last = -1;   /* boot: LUT.BIN loaded, FILMS\Pnn.LUT present; preset handled last */
static uint32_t g_lut_t, g_lut_boot_t;
#define LUT_DELAY_MS    5000u   /* no preset LUT load in the first seconds after start (as the films: unexplained power-on hang) */
typedef struct { uint32_t lr, y, wh, pitch, samp, ms; } lut_ev_t;   /* ms bit 31 = graded */
static lut_ev_t g_lut_ev[LUT_NEV];

/* The still path: JpegPipeSrv message 0x00C00003 (handler 0x403b2c98) encodes main (flag +0x20, lr 0x403b2ed4), preview
 * (+0x21, 0x403b3068) and thumbnail (0x403b30d4) of one shot, each from its own buffer (QEMU). Left out: 0x403b2de0
 * (message 0x00C00001, the single-frame encode of live-view JPEG and the agent's fallback) and 0x403b2f84 (optional
 * 4th image, flag +0x23, never seen; its source may be the main buffer, which would grade it twice). */
static const uint32_t LUT_STILL_LR[] = { 0x403B2ED4u, 0x403B3068u, 0x403B30D4u };

static int lut_gate_ok(uint32_t lr) {
    if (g_lut_gate_any) return 1;
    for (uint32_t i = 0; i < sizeof LUT_STILL_LR / sizeof LUT_STILL_LR[0]; i++)
        if (lr == LUT_STILL_LR[i]) return 1;
    return 0;
}

static int lut_buf_ok(uint32_t a, uint32_t len) {
    return a >= 0x44000000u && a < 0x80000000u && len <= 0x80000000u - a;
}

/* Runs in the JpegPipeSrv task, on its stack: small frame, no file I/O, no allocation. */
__attribute__((used)) void lut_pre(uint32_t desc, uint32_t dst, const uint32_t *sp) {
    uint32_t lr = sp[0x54u / 4u];
    uint32_t y = *(const volatile uint32_t *)(desc + 4u), c = *(const volatile uint32_t *)(desc + 8u);
    uint32_t w = *(const volatile uint16_t *)(desc + 0x10u), h = *(const volatile uint16_t *)(desc + 0x12u);
    uint32_t pitch = *(const volatile uint16_t *)(desc + 0x14u), samp = *(const volatile uint8_t *)(dst + 0x10u);
    lut_ev_t *e = &g_lut_ev[g_lut_calls++ % LUT_NEV];
    e->lr = lr; e->y = y; e->wh = w | (h << 16); e->pitch = pitch; e->samp = samp; e->ms = 0u;
    g_lut_busy = 1u;                /* lut_load waits for 0 before it rewrites the table */
    __sync_synchronize();
    if (!g_lut_master || !g_lut_on || !g_lut_ready || samp != 1u || !lut_gate_ok(lr)) { g_lut_busy = 0u; return; }
    uint32_t len = pitch * h;
    if (!w || (w & 1u) || w > pitch || !h || !lut_buf_ok(y, len) || !lut_buf_ok(c, len)) { g_lut_busy = 0u; return; }
    uint32_t t0 = api->ticks_ms();
    cache_inv_dma_range(y, len);   /* the planes come from DMA; drop lines left from grading the last shot */
    cache_inv_dma_range(c, len);
    kplut_apply_422_fast((uint8_t *)y, (uint8_t *)c, (int)w, (int)h, (int)pitch, (int)pitch, &g_lut_tab, (int)g_lut_swap);
    cache_sync_range(y, len);      /* L1 clean+invalidate, PL310 clean: the encoder reads DRAM */
    cache_sync_range(c, len);
    e->ms = (api->ticks_ms() - t0) | 0x80000000u;
    g_lut_graded++;
    __sync_synchronize();
    g_lut_busy = 0u;
}

__attribute__((naked, target("arm"))) static void lut_shim(void) {
    __asm__ volatile(
        "push {r0-r4, lr}\n\t"     /* 24 bytes: sp stays 8-aligned */
        "add r2, sp, #24\n\t"      /* sp at the original call */
        "mov r0, r1\n\t"           /* source descriptor */
        "ldr r1, [sp, #8]\n\t"     /* destination (saved r2) */
        "bl lut_pre\n\t"
        "pop {r0-r4, lr}\n\t"
        "ldr pc, 1f\n\t"           /* JpegCodecPipeService::JpegEncodeProcess, lr = the wrapper's return */
        "1: .word 0x403B28E4\n\t");
}

static int lut_install(void) {
    if (g_lut_hooked) return 0;
    init_rw_window();
    volatile uint32_t *v = (volatile uint32_t *)((LUT_VENEER - RAM_BASE) + g_rw_base);
    volatile uint32_t *s = (volatile uint32_t *)((LUT_SITE - RAM_BASE) + g_rw_base);
    uint32_t bl = 0xEB000000u | (((LUT_VENEER - (LUT_SITE + 8u)) >> 2) & 0x00FFFFFFu);
    if (!((v[0] == 0u && v[1] == 0u) || v[0] == 0xE51FF004u)) return -1;   /* cave not free */
    if (*s != LUT_SITE_OLD && *s != bl) return -2;                          /* not fw 1.31's code */
    v[1] = (uint32_t)lut_shim;
    v[0] = 0xE51FF004u;            /* ldr pc, [pc, #-4] */
    cache_sync_range(LUT_VENEER, 8u);
    *s = bl;
    cache_sync_range(LUT_SITE, 4u);
    if (*(const volatile uint32_t *)LUT_SITE != bl) return -3;
    g_lut_hooked = 1;
    return 0;
}

static int lut_load(const char *path) {
    uint32_t h = 0, size = 0, done = 0;
    if (!api->file_open(path, KPHB_O_RDONLY, &h)) return -1;
    api->file_size(h, &size);
    if (size != LUT_D2ML_LEN) { api->file_close(h); return -2; }
    g_lut_ready = 0;
    __sync_synchronize();
    for (int i = 0; g_lut_busy && i < 1000; i++) api->sleep_ms(10);   /* a still being graded keeps its table */
    while (done < size) {
        uint32_t n = size - done;
        if (n > 4096u) n = 4096u;
        if (!api->file_read(h, g_lut_raw + done, n)) break;
        done += n;
    }
    api->file_close(h);
    if (done != size) return -1;
    if (g_lut_raw[0] != 'D' || g_lut_raw[1] != '2' || g_lut_raw[2] != 'M' || g_lut_raw[3] != 'L' || g_lut_raw[4] != 1u)
        return -2;                 /* unknown layout: stays not ready (= identity) */
    if (g_pct != 100u)
        for (uint32_t i = 0x10u; i < 0x10u + 17u * 9u * 9u * 3u; i++)
            g_lut_raw[i] = (uint8_t)(int8_t)blend(0, (int8_t)g_lut_raw[i], (int)g_pct);
    kplut_prepare(&g_lut_tab, (const int8_t *)(g_lut_raw + 0x10u));
    for (int i = 0; i < 7; i++) g_lut_tag[i] = (g_lut_raw[9 + i] >= 32 && g_lut_raw[9 + i] < 127) ? (char)g_lut_raw[9 + i] : 0;
    g_lut_tag[7] = 0;
    g_lut_ready = 1;
    return 0;
}

/* time the kernel over `rows` rows of a 6016-wide 4:2:2 frame in a pool buffer (pitch 6144, as the camera's main) */
static int lut_bench(uint32_t rows, uint32_t *ms) {
    uint32_t pitch = 6144u, len = pitch * rows;
    uint8_t *b = (uint8_t *)api->alloc(2u * len);
    if (!b) return -1;
    uint32_t r = 0x12345678u;
    for (uint32_t i = 0; i < 2u * len; i += 4u) { r = r * 1664525u + 1013904223u; *(uint32_t *)(b + i) = r; }
    uint32_t t0 = api->ticks_ms();
    kplut_apply_422_fast(b, b + len, 6016, (int)rows, (int)pitch, (int)pitch, &g_lut_tab, 0);
    *ms = api->ticks_ms() - t0;
    api->free(b);
    return 0;
}

static void lut_status(void) {
    out(g_lut_on ? "ok on" : "ok off");
    out(g_lut_master ? " master on" : " master off");
    out(" hook "); out_dec(g_lut_hooked); out(" ready "); out_dec(g_lut_ready);
    out(" tag "); out(g_lut_tag[0] ? g_lut_tag : "-");
    out(" calls "); out_dec(g_lut_calls); out(" graded "); out_dec(g_lut_graded);
    out(" swap "); out_dec(g_lut_swap); out(g_lut_gate_any ? " gate any" : " gate still");
    out(" preset "); out_sdec(g_lut_last); out(g_lut_presets ? " per-preset" : "");
}

static void lut_cmd(const char *a1, const char *a2) {
    int rc = 0;
    uint32_t v = 0;
    if (streq(a1, "on")) {
        rc = lut_install();
        if (rc == 0) g_lut_on = 1;
    } else if (streq(a1, "off")) {
        g_lut_on = 0;
    } else if (streq(a1, "file")) {
        rc = lut_load(*a2 ? a2 : LUT_PATH);
        if (rc == 0) rc = lut_install();
        else rc -= 10;
    } else if (streq(a1, "master") && (streq(a2, "on") || streq(a2, "off"))) {
        g_lut_master = streq(a2, "on");
        if (g_lut_master) {
            api->file_delete(LUT_OFF_PATH);
        } else if (!file_present(LUT_OFF_PATH)) {
            uint32_t h = 0;
            if (api->file_open(LUT_OFF_PATH, KPHB_O_CREATE, &h)) {
                api->file_write(h, "3D LUT grading off (launcher menu / agent `lut master`)\r\n", 57u);
                api->file_close(h);
            }
        }
    } else if (streq(a1, "swap") && number(a2, &v)) {
        g_lut_swap = v ? 1u : 0u;
    } else if (streq(a1, "gate") && (streq(a2, "any") || streq(a2, "still"))) {
        g_lut_gate_any = streq(a2, "any");
    } else if (streq(a1, "log")) {
        out("ok");
        uint32_t n = g_lut_calls, k = n < LUT_NEV ? n : LUT_NEV;
        for (uint32_t i = n - k; i < n; i++) {
            const lut_ev_t *e = &g_lut_ev[i % LUT_NEV];
            out(" | lr "); out_hex(e->lr, 8); out(" "); out_dec(e->wh & 0xFFFFu); out("x"); out_dec(e->wh >> 16);
            out(" p "); out_dec(e->pitch); out(" s "); out_dec(e->samp); out(" y "); out_hex(e->y, 8);
            if (e->ms & 0x80000000u) { out(" graded ms "); out_dec(e->ms & 0x7FFFFFFFu); }
        }
        return;
    } else if (streq(a1, "bench")) {
        uint32_t rows = 64u, ms = 0;
        if (*a2 && (!number(a2, &rows) || !rows || rows > 4000u)) { out("err arg"); return; }
        if (lut_bench(rows, &ms) < 0) { out("err alloc"); return; }
        out("ok bench 6016x"); out_dec(rows); out(" ms "); out_dec(ms);
        return;
    } else if (*a1) {
        out("err arg");
        return;
    }
    if (rc <= -10) { out(rc == -11 ? "err file" : "err d2ml"); return; }
    if (rc < 0) { out("err hook "); out_sdec(rc); return; }
    lut_status();
}

/* Per preset, as the film looks (same preset id byte): C:\KPHB\FILMS\Pnn.LUT for preset nn, else LUT.BIN for every
 * preset, else off. The hook is patched at start (before the first still: I-cache) when any of these files exists.
 * A preset change after `lut on|off|file` overrides that command. */
static void lut_boot(void) {
    char p[40];
    g_lut_boot_t = api->ticks_ms();
    g_lut_master = !file_present(LUT_OFF_PATH);
    /* a LUT in any set: the hook is patched now (I-cache), whichever set is chosen */
    for (uint32_t set = STYLE_FILM; set < STYLE_N && !g_lut_presets; set++)
        for (uint32_t id = 0; id < 12u && !g_lut_presets; id++) g_lut_presets = file_present(style_preset(p, set, id, "LUT"));
    g_lut_global = lut_load(LUT_PATH) == 0;
    if (!g_lut_global && !g_lut_presets) return;
    if (lut_install() != 0) { g_lut_global = g_lut_presets = 0; g_lut_ready = 0; return; }
    g_lut_on = (uint32_t)(g_lut_global && g_style == STYLE_FILM && g_pct != 0u);   /* LUT.BIN belongs to film */
    api->printf("[AGENT] lut hook at boot, global %d per-preset %d, tag %s\n", g_lut_global, g_lut_presets, g_lut_tag);
}

static int g_style_changed;

static void lut_tick(void) {
    if (!(g_lut_presets || (g_lut_global && g_style_changed)) || !g_lut_hooked) return;
    uint32_t now = api->ticks_ms();
    if (now - g_lut_boot_t < LUT_DELAY_MS) return;
    if (now - g_lut_t < 100u) return;
    g_lut_t = now;
    uint32_t id = *(const volatile uint8_t *)FILM_ID;
    if (id > 99u || (int)id == g_lut_last) return;
    g_lut_last = (int)id;
    char p[40];
    int rc = -1;
    if (g_style != STYLE_STOCK && g_pct != 0u) {
        style_preset(p, g_style, id, "LUT");
        if (file_present(p)) rc = lut_load(p);
        else if (g_lut_global && g_style == STYLE_FILM) rc = lut_load(LUT_PATH);
    }
    g_lut_on = rc == 0;
    look_log(rc == 0 ? "lut preset/tag0" : "lut off preset/rc", id, rc == 0 ? (uint32_t)(uint8_t)g_lut_tag[0] : (uint32_t)(-rc));
}

static void style_status(void) {
    out("ok set "); out(STYLE_NAME[g_style]); out(" pct "); out_dec(g_pct);
}

static void style_cmd(const char *a1, const char *a2) {
    if (!*a1) { style_status(); return; }
    uint32_t set = STYLE_N, pct = g_pct;
    for (uint32_t i = 0; i < STYLE_N; i++)
        if (streq(a1, STYLE_NAME[i])) set = i;
    if (set == STYLE_N || (*a2 && (!number(a2, &pct) || pct > 100u))) { out("err arg"); return; }
    g_style = set;
    g_pct = pct;
    char b[24];
    int n = 0;
    for (const char *q = STYLE_NAME[set]; *q; q++) b[n++] = *q;
    b[n++] = ' ';
    if (pct >= 100u) b[n++] = '1';
    if (pct >= 10u) b[n++] = (char)('0' + (pct / 10u) % 10u);
    b[n++] = (char)('0' + pct % 10u);
    b[n++] = '\r';
    b[n++] = '\n';
    uint32_t h = 0;
    api->file_delete(STYLE_CFG);
    if (api->file_open(STYLE_CFG, KPHB_O_CREATE, &h)) {
        api->file_write(h, b, (uint32_t)n);
        api->file_close(h);
    }
    /* take it over: the matrix slots on the next look tick, tone / hue / LUT on the next film and LUT ticks */
    g_look_pending = 1;
    g_look_t0 = api->ticks_ms();
    g_film_last = -1;
    g_lut_last = -1;
    g_style_changed = 1;
    style_status();
}

/* --- File-based command fallback (C:\KPHB\AGENT.IN -> C:\KPHB\AGENT.OUT) --- */
static char cmdbuf[2048];

static void take_commands(void) {
    uint32_t h = 0, size = 0;
    if (!api->file_open(CMD_PATH, KPHB_O_RDONLY, &h)) return;
    api->file_size(h, &size);
    if (size >= sizeof(cmdbuf)) size = sizeof(cmdbuf) - 1u;
    if (!api->file_read(h, cmdbuf, size)) size = 0;
    api->file_close(h);
    api->file_delete(CMD_PATH);
    cmdbuf[size] = 0;
    api->printf("[AGENT] %u bytes of commands\n", size);
    run_script_buf(cmdbuf);
    api->file_delete(RES_PATH);
    if (api->file_open(RES_PATH, KPHB_O_CREATE, &h)) {
        api->file_write(h, res, rlen);
        api->file_close(h);
    }
    api->printf("[AGENT] done, %u bytes of results\n", rlen);
}

/* --- Hot-plug USB PTP supervisor --- */
static int g_plug_cnt;
static int g_unplug_cnt;

static int usb_cable_plugged(void) {
    /* Lock-free read of live CC switch block (sw_usb id 0x1a = byte 4, mask 0x10, active low).
     * Avoids taking SwitchService's mutex in the hot-plug poll loop (safe even while camera_pause(1)). */
    return api->key_is_down(0x1Au) ? 1 : 0;
}

static void usb_hotplug_tick(void) {
    int plugged = usb_cable_plugged();
    if (plugged) {
        g_unplug_cnt = 0;
        if (g_usb_state == 1) g_usb_seen_cable = 1;
        if (g_usb_auto && g_usb_state == 0) {
            if (++g_plug_cnt >= 3) {   /* ~300 ms debounce */
                g_plug_cnt = 0;
                api->printf("[AGENT] USB cable detected -> auto-starting PTP\n");
                usb_start();
            }
        }
    } else {
        g_plug_cnt = 0;
        if (g_usb_auto && g_usb_state == 1 && g_usb_seen_cable) {
            if (++g_unplug_cnt >= 10) {  /* ~1000 ms debounce */
                g_unplug_cnt = 0;
                api->printf("[AGENT] USB cable removed -> stopping PTP\n");
                usb_stop();
            }
        }
    }
}

/* --- Exception catcher (RAM hook on the firmware's handler pointer; docs/usb-live.md "Exception catcher") ---
 * The undef/prefetch/data-abort vectors (VBAR 0x01004000) push a 24-word frame on the abort stack and call
 * *(0x41011B80)(frame) in ABT mode with IRQ/FIQ off (stub at 0x4043DF78); the stock handler FUN_404757A8 prints a dump
 * and spins, so the whole camera hangs. Frame: [0] usr sp, [1] usr lr, [2] DFSR, [3] IFSR, [4] DFAR, [5] IFAR, [6] SPSR,
 * [7] CPSR, [8] cause (4 undef, 12 prefetch, 16 data), [9] CPSR, [10..20] r2..r12, [21] lr_abt, [22] r0, [23] r1.
 * A fault in a task (SPSR mode USR or SYS) is written to g_crash and that task is parked: an exception return into
 * exc_park, which sleeps forever, so the rest of the camera (USB, the agent) runs on. app_main logs the record and
 * writes C:\KPHB\CRASH.TXT. Faults outside a task (IRQ, SVC) and a fault while one is being handled go to the stock
 * handler. Only RAM changes: the pointer is set again by nothing but this agent. */
#define FW_EXC_HANDLER_PTR  0x41011B80u
#define FW_EXC_STOCK        0x404757A8u   /* fw 1.31; another value: not installed */
#define FW_CURR_TID_ADDR    0x410120B4u   /* int16 current task id (get_tid 0x40316954 literal; safe in ABT!) */
#define FW_TASK_NAME        0x407402C8u   /* const char *(int tid), as the stock dump uses it */
#define EXC_FRAME_BYTES     0x60u
#define CRASH_PATH          "C:\\KPHB\\CRASH.TXT"
#define CRASH_MAGIC         0x5352434Bu   /* "KCRS" in api->shared (KPHB_SH_CRASH_*): the menu reads the record */

static uint32_t g_exc_orig;
static volatile uint32_t *g_sh;
static volatile uint32_t g_exc_busy, g_crash_full;
static char g_crash[1024];
static uint32_t g_crash_len;

static void cr_str(const char *s) {
    while (*s && g_crash_len < sizeof(g_crash) - 1u) g_crash[g_crash_len++] = *s++;
}

static void cr_hex(uint32_t v) {
    char b[9];
    for (int i = 7; i >= 0; i--, v >>= 4) b[i] = "0123456789abcdef"[v & 15u];
    b[8] = 0;
    cr_str(b);
}

static void cr_dec(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    cr_str(b + i);
}

static void exc_park(void) {
    for (;;) api->sleep_ms(60000u);
}

/* Exception return to `pc` (Thumb, bit 0 clear) with `spsr`, the abort stack (and sp_und for UNDEF, cause==4)
 * restored to where the vector found it. */
__attribute__((naked)) static void exc_return(uint32_t pc, uint32_t spsr, uint32_t sp_abt, uint32_t cause) {
    __asm__ volatile(
        "clrex\n\t"
        "cmp r3, #4\n\t"
        "bne 1f\n\t"
        "cps #0x1b\n\t"
        "mov sp, r2\n\t"
        "cps #0x17\n\t"
        "1:\n\t"
        "msr spsr_cxsf, r1\n\t"
        "mov sp, r2\n\t"
        "mov lr, r0\n\t"
        "subs pc, lr, #0\n");
}

static void exc_hook(uint32_t *f) {
    uint32_t cause = f[8], spsr = f[6], mode = spsr & 0x1Fu, sp = f[0];
    uint32_t pc = f[21] - (cause == 16u ? 8u : cause == 12u ? 4u : (spsr & 0x20u) ? 2u : 4u);
    if (g_exc_busy || !(cause == 4u || cause == 12u || cause == 16u) || !(mode == 0x10u || mode == 0x1Fu)
        || sp < 0x40000000u || sp > 0x7FFFFF00u || (sp & 3u))
        ((void (*)(uint32_t *))g_exc_orig)(f);   /* never returns */
    g_exc_busy = 1;
    /* Read current TID directly: FW_GET_TID calls FUN_4073fdd8 which enables IRQ/FIQ in ABT mode! */
    short tid = *(const volatile int16_t *)FW_CURR_TID_ADDR;
    if (!g_crash_full) {
        /* Identify whether pc belongs to a loaded KPHB module in g_sh */
        const volatile uint32_t *hit_mod = 0;
        if (g_sh) {
            uint32_t nm = g_sh[KPHB_SH_MODS];
            for (uint32_t i = 0; i < nm && i < KPHB_SH_MAX_MODS; i++) {
                const volatile uint32_t *m = &g_sh[KPHB_SH_MOD0 + 4u * i];
                if (pc >= m[2] && pc < m[2] + m[3]) { hit_mod = m; break; }
            }
        }
        g_crash_len = 0;
        cr_str("[CRASH] ");
        cr_str(cause == 16u ? "data abort" : cause == 12u ? "prefetch abort" : "undefined instruction");
        cr_str(" at ");
        cr_hex(pc);
        cr_str((hit_mod || (pc >= 0x44000000u && pc < 0x80000000u)) ? " (KPHB module)" : " (firmware)");
        cr_str(" task ");
        cr_dec((uint32_t)tid);
        const char *name = ((const char *(*)(int))FW_TASK_NAME)(tid);
        if ((uint32_t)name >= 0x40000000u && (uint32_t)name < 0x7FFFFF00u) {
            cr_str(" ");
            for (int i = 0; i < 24 && name[i] >= ' ' && name[i] < 127; i++) { char c[2] = { name[i], 0 }; cr_str(c); }
        }
        cr_str(cause == 12u ? " ifar " : " dfar ");
        cr_hex(f[cause == 12u ? 5 : 4]);
        cr_str(cause == 12u ? " ifsr " : " dfsr ");
        cr_hex(f[cause == 12u ? 3 : 2]);
        if (hit_mod) {
            char mn[9];
            for (uint32_t k = 0; k < 8u; k++) mn[k] = (char)(hit_mod[k / 4u] >> (8u * (k % 4u)));
            mn[8] = 0;
            cr_str(" mod ");
            cr_str(mn);
            cr_str("+");
            cr_hex(pc - hit_mod[2]);
        }
        cr_str("\n[CRASH] r0 ");
        cr_hex(f[22]);
        cr_str(" r1 ");
        cr_hex(f[23]);
        for (uint32_t i = 0; i < 11u; i++) {
            cr_str(i == 2u || i == 8u ? "\n[CRASH] r" : " r");
            cr_dec(i + 2u);
            cr_str(" ");
            cr_hex(f[10u + i]);
        }
        cr_str("\n[CRASH] sp ");
        cr_hex(sp);
        cr_str(" lr ");
        cr_hex(f[1]);
        cr_str(" cpsr ");
        cr_hex(spsr);
        cr_str("\n[CRASH] stack");
        for (uint32_t i = 0; i < 16u; i++) {
            cr_str(i == 8u ? "\n[CRASH]      " : " ");   /* two rows of 8: the blue screen is 90 columns wide */
            cr_hex(((const volatile uint32_t *)sp)[i]);
        }
        cr_str("\n[CRASH] task ");
        cr_dec((uint32_t)tid);
        cr_str(" parked; the camera runs on without it, power-cycle it when done\n");
        g_crash[g_crash_len] = 0;
        __asm__ volatile("dmb" ::: "memory");
        g_crash_full = 1;
        g_sh[KPHB_SH_CRASH_SEQ]++;   /* the resident menu shows the record on the LCD */
    }
    g_exc_busy = 0;
    /* Clear IT bits and I/F mask (0xC0) so a SYS-mode task parked from a critical section sleeps with IRQs on */
    exc_return((uint32_t)exc_park & ~1u, (spsr & ~0x0600FCC0u) | 0x20u, (uint32_t)f + EXC_FRAME_BYTES, cause);
}

static void exc_install(void) {
    volatile uint32_t *p = (volatile uint32_t *)FW_EXC_HANDLER_PTR;
    if (*p != FW_EXC_STOCK) {
        api->printf("[AGENT] exception catcher off: handler 0x%08x is not the fw 1.31 one\n", *p);
        return;
    }
    volatile uint32_t *m = KPHB_HAS(api, shared) ? api->shared : 0;
    if (!m) {
        api->printf("[AGENT] exception catcher off: the loader has no shared words\n");
        return;
    }
    m[KPHB_SH_CRASH_SEQ] = 0;
    m[KPHB_SH_CRASH_TEXT] = (uint32_t)g_crash;
    m[KPHB_SH_CRASH_MAGIC] = CRASH_MAGIC;
    g_sh = m;
    g_exc_orig = *p;
    *p = (uint32_t)exc_hook;
    __asm__ volatile("dsb" ::: "memory");
    api->printf("[AGENT] exception catcher on\n");
}

static void crash_drain(void) {   /* app_main only */
    if (!g_crash_full) return;
    __asm__ volatile("dmb" ::: "memory");
    log_push_str(g_crash);
    api->printf("%s", g_crash);
    frame_dump(CRASH_PATH, g_crash, g_crash_len);
    g_crash_full = 0;
}

static void crash_task(uint32_t fw) {
    if (fw) ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(0x30u);   /* GuiModeManager* 0x30: the firmware reads near 0 */
    else (void)*(volatile uint32_t *)0x34u;
    exc_park();
}

static int crash_test(int fw) {
    static t_ctsk_t c;
    void *stk = api->alloc(0x1000u);
    if (!stk) return -1;
    c.tskatr = 2u;   /* TA_ACT */
    c.exinf = (uint32_t)fw;
    c.task = (uint32_t)crash_task;
    c.itskpri = 20u;
    c.stksz = 0x1000u;
    c.stk = (uint32_t)stk;
    int t = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&c);
    if (t <= 0) api->free(stk);
    return t;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    api->printf("[AGENT] resident, polling %s (PTP auto-connect=%d)\n", CMD_PATH, g_usb_auto);
    jpg_buf_init();   /* allocate once at boot so it never splits Pool 0 mid-session during LV */
    g_hl_on = hostlink_enabled();
    exc_install();
    style_boot();
    look_boot();
    film_boot();
    lut_boot();
    uint32_t tick = 0;
    for (;;) {
        api->sleep_ms(50);
        tick++;
        if (!g_ptp_registered) register_ptp_ops();
        uart_ring_drain();
        diag_drain();
        crash_drain();
        process_rpc_if_pending();
        look_tick();
        film_tick();
        lut_tick();
        dial_watch();
        usb_deferred_tick();
        if (g_hl_on) hostlink_tick();
        if ((tick & 1u) == 0u) usb_hotplug_tick();   /* every 100 ms */
        /* Skip 15 ms SD-card AGENT.IN lookup while KPHB_FRAME is actively streaming LV */
        if ((tick % 5u) == 0u && (!g_last_frame_ms || (api->ticks_ms() - g_last_frame_ms) >= 2000u)) {
            take_commands();                         /* every 250 ms when idle */
        }
    }
}
