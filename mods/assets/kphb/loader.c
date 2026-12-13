/*
 * Unified Pentax KP fw 1.31 Stage 4 dump + Stage 6 homebrew (KPHB) loader.
 *
 * Linked at 0x40ff0000 (inside the 636 KB unused executable zero cave
 * 0x40f64964..0x41000000 at the end of DC .text/.rodata).
 * Hooked via a single 4-byte `bl 0x40ff0000` replacing `bl 0x404e1770` at
 * 0x404aa268 (in FUN_404aa170, right after SchedulerCardControl::WaitRequest).
 *
 * No writable static data (.data/.bss) is used in this stub: everything lives
 * on the stack or in Pool 0 allocations, because 0x40300000..0x41000000 is
 * mapped read-only + executable in the MMU L1 table.
 */
#include <stdint.h>
#include "kphb_api.h"

#ifdef KPHB_RAM_LOADER
extern uint8_t __kphb_start[], __kphb_end[];   /* build.py: the image, then its relocation table */
#endif

/* --- Firmware 1.31 addresses (verified) --- */
#define FW_ORIG_HOOK       0x404E1770u  /* SchedulerDispatchControl developers check */
#define FW_GET_FILESVC     0x4073F0C0u  /* GetFileService() -> *(ret + 0x10) = FileSystemService* */
#define FW_FS_OPEN         0x40702BF4u
#define FW_FS_CLOSE        0x40702CE8u
#define FW_FS_READ         0x40702D74u
#define FW_FS_WRITE        0x40702E3Cu
#define FW_FS_SEEK         0x40702ED0u
#define FW_FS_SIZE         0x40702FE8u
#define FW_FS_DELETE       0x407030E0u
#define FW_FS_MKDIR        0x40703160u

#define FW_GET_MEMPOOL     0x4073D4E0u  /* FUN_4073d4e0() -> MemoryPool* */
#define FW_MEMPOOL_ALLOC   0x4073D680u  /* MemoryPool::Alloc_2(pool, size, pool_idx, lr) */
#define FW_MEMPOOL_FREE    0x4073D7D0u  /* FUN_4073d7d0(pool, ptr, pool_idx, lr) */

#define FW_ACRE_TSK        0x40326ECCu  /* acre_tsk(const T_CTSK *) -> tid */
#define FW_DLY_TSK         0x4046C478u  /* dly_tsk(ms) */
#define FW_EXT_TSK         0x40316B74u  /* ext_tsk() */
#define FW_DEL_TSK         0x403272F4u  /* del_tsk(tid): delete a dormant task */
#define FW_GET_TSK_NAME    0x407402C8u  /* const char *FUN_407402c8(int tid), tid=1..0x96 (real KP, Doom) */
#define FW_SUS_TSK         0x403C348Cu  /* int FUN_403c348c(int tid) -> 0 ok (real KP, Doom) */
#define FW_RSM_TSK         0x403E4690u  /* int rsm_tsk(int tid) -> 0 ok (real KP, Doom) */

#define FW_PRINTF          0x407425A4u  /* printf(fmt, ...) */
#define FW_SPRINTF         0x40740B4Du  /* sprintf(buf, fmt, ...) [Thumb] */
#define FW_NAND_READ_RAW   0x4062D5F8u  /* (block, page, count, buf) -> 0 ok */
#define FW_NAND_INIT_FLAG  0x41012110u  /* u8: non-zero when Denali NAND driver is initialized */
#define FW_NAND_GEO_BASE   0x4108F9BCu  /* +0x0C page_bytes, +0x18 pages_per_blk, +0x28 sectors_per_page */
#define FW_PL310_CLEAN_ALL 0x4031246Cu  /* clean all PL310 L2 ways (reg 0x7BC) */
#define FW_PL310_CLEAN_INV 0x403124A0u  /* clean+invalidate all PL310 L2 ways (reg 0x7FC) */
#define FW_SYS_MM_VA       0x4055D590u  /* SYS_mm shell command entry */
#define FW_SYS_MM_RW       0xC055D590u  /* RW non-cacheable DRAM alias of SYS_mm */
#define FW_SYS_MM_ORIG0    0xE92D4073u  /* stmdb sp!, {r0, r1, r4, r5, r6, lr} */
#define FW_SYS_MM_ORIG1    0xE24DD018u  /* sub sp, sp, #24 */
#define FW_SYS_MM_ORIG2    0xE1A04001u  /* mov r4, r1 */
#define FW_SYS_MM_ORIG3    0xE28D0018u  /* add r0, sp, #24 */

#define FW_SYSTEM_TIME     0x410120C8u  /* u64 ms tick counter */
#define FW_BOARD_VER       0x41011B61u  /* u8 cached board version */
#define FW_CHIP_MODE_REG   0xD0000000u  /* chip top: [2:0] mode pins, [31:28] chip ver */
#define FW_SWITCH_BLOCK    0x41300020u  /* 17-byte CC->DC switch block */
#define FW_SWITCH_TABLE    0x40AA74E0u  /* switch id -> (byte, mask) table */
#define FW_MMU_L1_TABLE    0x01000000u  /* 4096 x u32 section descriptors */

/* LCD OSD1 registers (disp base 0x200C0000, LCD=0x4000, OSD1=0x3000) */
#define LCD_OSD1_BASE      0x200C7000u
#define LCD_OSD1_TRG       (LCD_OSD1_BASE + 0x100u)
#define LCD_OSD1_RPGCTL    (LCD_OSD1_BASE + 0x110u)
#define LCD_OSD1_IDT       (LCD_OSD1_BASE + 0x200u)
#define LCD_OSD1_TISIZE    (LCD_OSD1_BASE + 0x204u)
#define LCD_OSD1_ISIZE0    (LCD_OSD1_BASE + 0x400u)
#define LCD_OSD1_SA0       (LCD_OSD1_BASE + 0x440u)
#define LCD_OSD1_HGA0      (LCD_OSD1_BASE + 0x4C0u)
#define LCD_OSD1_AREN      (LCD_OSD1_BASE + 0x540u)

#define NAND_PAGES_PER_BLK 64u
#define NAND_PAGE_BYTES    2048u
#define NAND_BLK_BYTES     (NAND_PAGES_PER_BLK * NAND_PAGE_BYTES)

typedef struct {
    uint32_t tskatr;
    uint32_t exinf;
    uint32_t task;
    int32_t  itskpri;
    uint32_t stksz;
    uint32_t stk;
} t_ctsk_t;

/* --- Firmware wrappers --- */

static void *fw_fs(void) {
    uint32_t pkg = ((uint32_t (*)(void))FW_GET_FILESVC)();
    return pkg ? *(void **)(pkg + 0x10u) : (void *)0;
}

static uint32_t api_ticks_ms(void) {
    return *(volatile uint32_t *)FW_SYSTEM_TIME;
}

static void api_sleep_ms(uint32_t ms) {
    ((void (*)(uint32_t))FW_DLY_TSK)(ms);
}

#ifdef KPHB_RAM_LOADER
static volatile int g_app_tid;    /* task of the app exec_kphb waits for, 0 = none */
static volatile int g_app_done;
#endif

static void api_exit_task(void) {
#ifdef KPHB_RAM_LOADER
    if (g_app_tid) g_app_done = 1;   /* one exec'd app at a time; the resident menu never exits */
#endif
    ((void (*)(void))FW_EXT_TSK)();
}

static void *api_alloc(uint32_t size) {
    uint32_t pool = ((uint32_t (*)(void))FW_GET_MEMPOOL)();
    if (!pool || size == 0) return (void *)0;
    return ((void *(*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_MEMPOOL_ALLOC)(pool, size, 0u, 0u);
}

static void api_free(void *ptr) {
    uint32_t pool = ((uint32_t (*)(void))FW_GET_MEMPOOL)();
    if (!pool || !ptr) return;
    ((void (*)(uint32_t, void *, uint32_t, uint32_t))FW_MEMPOOL_FREE)(pool, ptr, 0u, 0u);
}

static int api_file_open(const char *path, int mode, uint32_t *handle_out) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, const char *, int, uint32_t *))FW_FS_OPEN)(fs, path, mode, handle_out);
}

static int api_file_close(uint32_t handle) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, uint32_t))FW_FS_CLOSE)(fs, handle);
}

static int api_file_read(uint32_t handle, void *buf, uint32_t len) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, uint32_t, void *, uint32_t))FW_FS_READ)(fs, handle, buf, len);
}

static int api_file_write(uint32_t handle, const void *buf, uint32_t len) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, uint32_t, const void *, uint32_t))FW_FS_WRITE)(fs, handle, buf, len);
}

static int api_file_seek(uint32_t handle, int32_t offset, int whence) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, uint32_t, int32_t, int))FW_FS_SEEK)(fs, handle, offset, whence);
}

static int api_file_size(uint32_t handle, uint32_t *size_out) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, uint32_t, uint32_t *))FW_FS_SIZE)(fs, handle, size_out);
}

static int api_file_mkdir(const char *path) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, const char *))FW_FS_MKDIR)(fs, path);
}

static int api_file_delete(const char *path) {
    void *fs = fw_fs();
    if (!fs) return 0;
    return ((int (*)(void *, const char *))FW_FS_DELETE)(fs, path);
}

static int api_nand_read_raw(uint32_t block, uint32_t page, uint32_t count, void *buf) {
    return ((int (*)(uint32_t, uint32_t, uint32_t, void *))FW_NAND_READ_RAW)(block, page, count, buf);
}

static void api_dcache_clean(const void *addr, uint32_t len) {
    if (!len) return;
    /* SVC 12: Clean L1 D-cache range (r0=addr, r1=len) + DSB (USR-mode safe) */
    register uint32_t r0 __asm__("r0") = (uint32_t)addr & ~31u;
    register uint32_t r1 __asm__("r1") = len + ((uint32_t)addr & 31u);
    __asm__ volatile("svc #12" : "+r"(r0), "+r"(r1) :: "memory");
    /* Clean PL310 L2 cache all ways */
    ((void (*)(void))FW_PL310_CLEAN_ALL)();
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

static uint32_t api_osd_get_fb(uint32_t *w_out, uint32_t *h_out, uint32_t *pitch_out) {
    uint32_t isize = *(volatile uint32_t *)LCD_OSD1_ISIZE0;
    if (w_out) *w_out = isize & 0xFFFFu;
    if (h_out) *h_out = isize >> 16;
    if (pitch_out) *pitch_out = *(volatile uint32_t *)LCD_OSD1_HGA0;
    return *(volatile uint32_t *)LCD_OSD1_SA0;
}

static void api_osd_set_fb(uint32_t fb_addr, uint32_t w, uint32_t h, uint32_t pitch) {
    uint32_t isize = (h << 16) | (w & 0xFFFFu);
    *(volatile uint32_t *)LCD_OSD1_IDT = 0u;
    *(volatile uint32_t *)LCD_OSD1_TISIZE = isize;
    *(volatile uint32_t *)LCD_OSD1_ISIZE0 = isize;
    *(volatile uint32_t *)LCD_OSD1_HGA0 = pitch;
    *(volatile uint32_t *)LCD_OSD1_SA0 = fb_addr;
    *(volatile uint32_t *)LCD_OSD1_AREN = 1u;
    *(volatile uint32_t *)LCD_OSD1_TRG = 1u;
    *(volatile uint32_t *)LCD_OSD1_RPGCTL = 1u;
}

static uint32_t api_key_is_down(uint32_t sw_id) {
    if (sw_id > 0x34u) return 0u;
    /* Table at 0x40AA74E0: two u32s per switch id: [byte_idx, mask] (active low) */
    const uint32_t *entry = (const uint32_t *)(FW_SWITCH_TABLE + sw_id * 8u);
    uint32_t byte_idx = entry[0];
    uint32_t mask = entry[1];
    if (byte_idx >= 17u || mask == 0u) return 0u;
    uint8_t val = ((const volatile uint8_t *)FW_SWITCH_BLOCK)[byte_idx];
    return ((val & (uint8_t)mask) == 0u) ? 1u : 0u;
}

static int api_camera_pause(int pause);
static int api_exec_kphb(const char *path);
static int api_spawn_kphb(const char *path);
static int api_stop_requested(void);

#ifdef KPHB_RAM_LOADER
static uint32_t g_shared[KPHB_SH_WORDS];
#define SHARED g_shared
#else
#define SHARED 0   /* no writable statics in the flash loader */
#endif

/* Constant API table in .rodata */
static const kphb_api_t g_kphb_api = {
    .version        = KPHB_API_VER,
    .size           = sizeof(kphb_api_t),
    .printf         = (int (*)(const char *, ...))FW_PRINTF,
    .ticks_ms       = api_ticks_ms,
    .sleep_ms       = api_sleep_ms,
    .exit_task      = api_exit_task,
    .alloc          = api_alloc,
    .free           = api_free,
    .file_open      = api_file_open,
    .file_close     = api_file_close,
    .file_read      = api_file_read,
    .file_write     = api_file_write,
    .file_seek      = api_file_seek,
    .file_size      = api_file_size,
    .file_mkdir     = api_file_mkdir,
    .file_delete    = api_file_delete,
    .nand_read_raw  = api_nand_read_raw,
    .dcache_clean   = api_dcache_clean,
    .osd_get_fb     = api_osd_get_fb,
    .osd_set_fb     = api_osd_set_fb,
    .switch_block   = (const volatile uint8_t *)FW_SWITCH_BLOCK,
    .key_is_down    = api_key_is_down,
    .board_ver_addr = FW_BOARD_VER,
    .mmu_l1_table   = FW_MMU_L1_TABLE,
    .camera_pause   = api_camera_pause,
    .exec_kphb      = api_exec_kphb,
    .spawn_kphb     = api_spawn_kphb,
    .stop_requested = api_stop_requested,
    .shared         = SHARED,
};

/* --- Helpers --- */

static void zero_mem(uint8_t *dst, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) dst[i] = 0;
}

static uint32_t str_len(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static int write_new_file(const char *path, const void *buf, uint32_t len) {
    uint32_t h = 0;
    api_file_delete(path);
    if (!api_file_open(path, KPHB_O_CREATE, &h)) return 0;
    int ok = api_file_write(h, buf, len);
    api_file_close(h);
    return ok;
}

static int is_va_readable(uint32_t va) {
    uint32_t desc = ((const volatile uint32_t *)FW_MMU_L1_TABLE)[va >> 20];
    if ((desc & 3u) != 2u) return 0;      /* require 1 MB section */
    if ((desc & 0xC00u) == 0u) return 0;  /* AP[1:0] == 00 -> no access */
    return 1;
}

static uint32_t parse_u32(const char *s, uint32_t n, uint32_t defval) {
    uint32_t v = 0;
    int any = 0;
    for (uint32_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            v = v * 10u + (uint32_t)(c - '0');
            any = 1;
        } else if (any) {
            break;
        }
    }
    return any ? v : defval;
}

static int has_rom_flag(const char *s, uint32_t n) {
    for (uint32_t i = 0; i + 2u < n; i++) {
        char a = s[i] | 0x20, b = s[i + 1u] | 0x20, c = s[i + 2u] | 0x20;
        if (a == 'r' && b == 'o' && c == 'm') return 1;
    }
    return 0;
}

static void write_dump_info(uint32_t strm_blocks, int ok_b0, int ok_stm, int ok_low, int ok_rom,
                            uint32_t nand_init, uint32_t nand_ppb, uint32_t nand_pb,
                            int rc_b0, uint32_t b0_pages) {
    char info[640];
    uint32_t bver = *(const volatile uint8_t *)FW_BOARD_VER;
    uint32_t mode = *(const volatile uint32_t *)FW_CHIP_MODE_REG;
    uint32_t d_00 = ((const volatile uint32_t *)FW_MMU_L1_TABLE)[0x000u];
    uint32_t d_12 = ((const volatile uint32_t *)FW_MMU_L1_TABLE)[0x120u];
    uint32_t d_ff = ((const volatile uint32_t *)FW_MMU_L1_TABLE)[0xFFFu];
    ((int (*)(char *, const char *, ...))FW_SPRINTF)(
        info,
        "board_ver=0x%02x\r\n"
        "chip_top=0x%08x\r\n"
        "l1_0x000=0x%08x\r\n"
        "l1_0x120=0x%08x\r\n"
        "l1_0xfff=0x%08x\r\n"
        "nand_init=%u\r\n"
        "nand_geo=ppb=%u pb=%u\r\n"
        "nand_b0=%d (rc=%d pages=%u/%u)\r\n"
        "nand_stm=%d (%u blocks)\r\n"
        "lowram=%d\r\n"
        "bootrom=%d\r\n",
        bver, mode, d_00, d_12, d_ff,
        nand_init, nand_ppb, nand_pb,
        ok_b0, rc_b0, b0_pages, nand_ppb,
        ok_stm, strm_blocks, ok_low, ok_rom
    );
    write_new_file("C:\\DUMP\\INFO.TXT", info, str_len(info));
}

static int read_nand_block_by_page(uint32_t block, uint32_t ppb, uint32_t pb,
                                   uint8_t *blk_buf, uint32_t *ok_pages_out, int *first_rc_out) {
    uint32_t ok_pages = 0;
    int first_rc = 0;
    for (uint32_t i = 0; i < ppb * pb; i++) blk_buf[i] = 0xFFu;
    for (uint32_t p = 0; p < ppb; p++) {
        int rc = api_nand_read_raw(block, p, 1u, blk_buf + p * pb);
        if (rc == 0) {
            ok_pages++;
        } else if (first_rc == 0) {
            first_rc = rc;
        }
    }
    if (ok_pages_out) *ok_pages_out = ok_pages;
    if (first_rc_out) *first_rc_out = first_rc;
    return first_rc;
}

/* --- Stage 4: Read-only NAND + memory + boot ROM dump (triggered by C:\DUMP.REQ) --- */

static void run_stage4_dump(void) {
    uint32_t h = 0;
    if (!api_file_open("C:\\DUMP.REQ", KPHB_O_RDONLY, &h)) {
        return;  /* No request file -> 100% stock behaviour */
    }
    char req_buf[32];
    zero_mem((uint8_t *)req_buf, sizeof(req_buf));
    uint32_t req_sz = 0;
    if (api_file_size(h, &req_sz) && req_sz > 0) {
        if (req_sz > sizeof(req_buf) - 1u) req_sz = sizeof(req_buf) - 1u;
        api_file_read(h, req_buf, req_sz);
    }
    api_file_close(h);

    /* Default: 130 stream blocks (blocks 1..130 = 16.25 MB); C:\DUMP.REQ may specify a smaller count for tests,
     * and optionally "rom" to enable the 0xFFFF0000 BOOTROM.BIN probe. */
    uint32_t strm_blocks = parse_u32(req_buf, sizeof(req_buf), 130u);
    if (strm_blocks > 192u) strm_blocks = 192u;
    int want_rom = has_rom_flag(req_buf, sizeof(req_buf));

    uint32_t nand_init = *(const volatile uint8_t *)FW_NAND_INIT_FLAG;
    uint32_t nand_pb   = *(const volatile uint32_t *)(FW_NAND_GEO_BASE + 0x0Cu);
    uint32_t nand_ppb  = *(const volatile uint32_t *)(FW_NAND_GEO_BASE + 0x18u);
    if (nand_pb < 512u || nand_pb > 8192u) nand_pb = NAND_PAGE_BYTES;
    if (nand_ppb == 0u || nand_ppb > 256u) nand_ppb = NAND_PAGES_PER_BLK;
    uint32_t blk_bytes = nand_ppb * nand_pb;
    uint32_t alloc_bytes = (blk_bytes < 65536u) ? 65536u : blk_bytes;

    g_kphb_api.printf("[KPHB] Stage 4 dump start (blocks=0..%u rom=%d init=%u geo=%ux%u)\n",
                      strm_blocks, want_rom, nand_init, nand_ppb, nand_pb);
    api_file_mkdir("C:\\DUMP");

    uint8_t *blk_buf = (uint8_t *)api_alloc(alloc_bytes);
    if (!blk_buf) {
        g_kphb_api.printf("[KPHB] dump alloc failed\n");
        return;
    }

    /* 1. Raw NAND block 0 (FUJITSU! header, SDRAM.PAR, NAND.PAR, LUTs) — 1 page at a time like FUN_403576f4 */
    uint32_t b0_pages = 0;
    int rc_b0 = 0;
    read_nand_block_by_page(0u, nand_ppb, nand_pb, blk_buf, &b0_pages, &rc_b0);
    int ok_b0 = (b0_pages > 0u) ? write_new_file("C:\\DUMP\\NAND_B0.BIN", blk_buf, blk_bytes) : 0;

    /* 2. Raw NAND blocks 1..strm_blocks (sram code + 16 MB compressed stream slot).
     * Note: real KP Denali returns rc=-7 (INTR_STATUS bit 0, uncorrectable ECC) on some pages while still
     * transferring the DMA data; never abort the stream dump on page rc (docs/recovery-plan.md "The real block 0"). */
    int ok_stm = 0;
    uint32_t stm_written = 0;
    if (strm_blocks > 0u && b0_pages > 0u) {
        uint32_t sh = 0;
        api_file_delete("C:\\DUMP\\NAND_STM.BIN");
        if (api_file_open("C:\\DUMP\\NAND_STM.BIN", KPHB_O_CREATE, &sh)) {
            ok_stm = 1;
            for (uint32_t b = 1u; b <= strm_blocks; b++) {
                uint32_t pg_ok = 0;
                int b_rc = 0;
                read_nand_block_by_page(b, nand_ppb, nand_pb, blk_buf, &pg_ok, &b_rc);
                if (!api_file_write(sh, blk_buf, blk_bytes)) {
                    ok_stm = 0;
                    break;
                }
                stm_written++;
            }
            api_file_close(sh);
        }
    }
    (void)stm_written;

    /* 3. Low RAM (0x01000000, 32 KB: L1 MMU table + vectors/trampolines).
     * Copy via CPU into DRAM blk_buf first: verified on real KP hardware that SDHCI DMA
     * cannot read on-chip SRAM 0x01000000 directly (hangs FileSystemService::Write). */
    int ok_low = 0;
    if (is_va_readable(FW_MMU_L1_TABLE)) {
        const volatile uint32_t *src = (const volatile uint32_t *)FW_MMU_L1_TABLE;
        uint32_t *dst = (uint32_t *)blk_buf;
        for (uint32_t i = 0; i < (32768u / 4u); i++) dst[i] = src[i];
        ok_low = write_new_file("C:\\DUMP\\LOWRAM.BIN", blk_buf, 32768u);
    }

    /* 4. Always flush INFO.TXT BEFORE any optional 0xFFFF0000 probe */
    int ok_rom = 0;
    write_dump_info(strm_blocks, ok_b0, ok_stm, ok_low, ok_rom,
                    nand_init, nand_ppb, nand_pb, rc_b0, b0_pages);

    /* 5. Optional Boot ROM probe (only if C:\DUMP.REQ contains "rom") */
    uint32_t rom_va = 0xFFFF0000u;
    if (want_rom && is_va_readable(rom_va)) {
        const volatile uint32_t *src = (const volatile uint32_t *)rom_va;
        uint32_t *dst = (uint32_t *)blk_buf;
        for (uint32_t i = 0; i < (65536u / 4u); i++) dst[i] = src[i];
        ok_rom = write_new_file("C:\\DUMP\\BOOTROM.BIN", blk_buf, 65536u);
        write_dump_info(strm_blocks, ok_b0, ok_stm, ok_low, ok_rom,
                        nand_init, nand_ppb, nand_pb, rc_b0, b0_pages);
    }

    api_free(blk_buf);
    g_kphb_api.printf("[KPHB] Stage 4 dump done: b0=%d stm=%d low=%d rom=%d (rc=%d pg=%u/%u)\n",
                      ok_b0, ok_stm, ok_low, ok_rom, rc_b0, b0_pages, nand_ppb);
}

/* --- Stage 6: KPHB app loader --- */

/* Move an image by `delta` (a 64 KB multiple) with its KPHB_FLAG_RELOC table; build.py relocate() is the same. */
static void kphb_relocate(uint8_t *img, uint32_t delta, const uint32_t *rel, uint32_t n) {
    uint32_t hi = (delta >> 16) & 0xFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t kind = rel[i] >> 30;
        volatile uint16_t *h = (volatile uint16_t *)(img + (rel[i] & 0x3FFFFFFFu));
        uint32_t h0 = h[0], h1 = h[1];
        if (kind == KPHB_REL_THM_MOVT) {
            uint32_t imm = ((h0 & 0xFu) << 12) | (((h0 >> 10) & 1u) << 11) | (((h1 >> 12) & 7u) << 8) | (h1 & 0xFFu);
            imm = (imm + hi) & 0xFFFFu;
            h0 = (h0 & ~0x040Fu) | (imm >> 12) | (((imm >> 11) & 1u) << 10);
            h1 = (h1 & ~0x70FFu) | (((imm >> 8) & 7u) << 12) | (imm & 0xFFu);
        } else {
            uint32_t w = h0 | (h1 << 16);
            if (kind == KPHB_REL_ABS32) {
                w += delta;
            } else {
                uint32_t imm = (((w >> 16) & 0xFu) << 12) | (w & 0xFFFu);
                imm = (imm + hi) & 0xFFFFu;
                w = (w & ~0x000F0FFFu) | ((imm >> 12) << 16) | (imm & 0xFFFu);
            }
            h0 = w & 0xFFFFu;
            h1 = w >> 16;
        }
        h[0] = (uint16_t)h0;
        h[1] = (uint16_t)h1;
    }
}

#ifdef KPHB_RAM_LOADER
/* Where SYS_rcftb put the loader (startup.ttl loads 0x4000 B): it ran code there without allocating it, and no
 * firmware SVC invalidates the I-cache (docs/stage4-stage6.md), so no pool block for code may overlap it. */
static volatile uint32_t g_first_copy;   /* volatile: else clang keeps a flag and rereads the moved __kphb_start */
#define FIRST_COPY_SIZE 0x4000u
#endif

/* A 64 KB-aligned pool block of `size` bytes (*raw is the allocation), never freed once code ran there: code there
 * must not change within a power cycle (the A9 I-cache is not invalidated), so the RAM loader gives an app the block
 * it had before (by name and size). shortcut: the 64 KB alignment slack stays allocated with the block (at most
 * 24 x 64 KB of the 946 MB pool); pget_mpl has no aligned variant. */
static uint32_t pool_block(uint32_t size, uint32_t *raw) {
    for (;;) {
        *raw = (uint32_t)api_alloc(size + 0xFFFFu);
        if (!*raw) return 0u;
        uint32_t base = (*raw + 0xFFFFu) & ~0xFFFFu;
#ifdef KPHB_RAM_LOADER
        if (base < g_first_copy + FIRST_COPY_SIZE && base + size > g_first_copy) continue;   /* hold it for good */
#endif
        return base;
    }
}

#ifdef KPHB_RAM_LOADER
static uint32_t g_resident_base[6];
static uint32_t g_resident_n;
static volatile uint32_t g_bg_base;

static void resident_note(uint32_t base) {
    if (!base) return;
    for (uint32_t i = 0; i < g_resident_n; i++) {
        if (g_resident_base[i] == base) return;
    }
    if (g_resident_n < 6u) g_resident_base[g_resident_n++] = base;
}

static int is_active_base(uint32_t base) {
    for (uint32_t i = 0; i < g_resident_n; i++) {
        if (g_resident_base[i] == base) return 1;
    }
    if (g_bg_base && g_bg_base == base) return 1;
    return 0;
}

static void mod_name(const char *path, uint32_t out[2]) {
    const char *s = path;
    for (const char *p = path; *p; p++) {
        if (*p == '\\') s = p + 1;
    }
    out[0] = out[1] = 0;
    for (uint32_t i = 0; i < 8u && s[i] && s[i] != '.'; i++) {
        uint8_t ch = (uint8_t)s[i];
        if (ch >= 'a' && ch <= 'z') ch = (uint8_t)(ch - 32u);   /* case-insensitive FAT 8.3 name */
        out[i / 4u] |= (uint32_t)ch << (8u * (i % 4u));
    }
}

/* The module table in g_shared: the entry for `path` (by name), or 0. */
static volatile uint32_t *mod_find(const char *path) {
    uint32_t nm[2];
    mod_name(path, nm);
    for (uint32_t i = 0; i < g_shared[KPHB_SH_MODS]; i++) {
        uint32_t *m = &g_shared[KPHB_SH_MOD0 + 4u * i];
        if (m[0] == nm[0] && m[1] == nm[1]) return m;
    }
    return 0;
}

static void mod_note(const char *path, uint32_t base, uint32_t size) {
    volatile uint32_t *m = mod_find(path);
    if (m) {
        m[2] = base;
        m[3] = size;
        return;
    }
    uint32_t n = g_shared[KPHB_SH_MODS];
    if (n >= KPHB_SH_MAX_MODS) return;
    uint32_t *slot = &g_shared[KPHB_SH_MOD0 + 4u * n];
    mod_name(path, slot);
    slot[2] = base;
    slot[3] = size;
    g_shared[KPHB_SH_MODS] = n + 1u;
}

/* Cortex-A9 L1 I-cache is not invalidated between apps (user mode cannot ICIALLU): each load address may only
 * ever hold the same code in one power cycle. */
#ifndef MAX_SLOTS   /* tests/test_qemu_kphb_slots.py builds a variant with a few slots */
#define MAX_SLOTS KPHB_SH_MAX_MODS
#endif
static uint32_t g_slot_addr[MAX_SLOTS];
static uint32_t g_slot_sum[MAX_SLOTS];

static uint32_t image_sum(uint32_t base, uint32_t total) {
    uint32_t sum = 0;
    for (uint32_t a = base; a < base + total; a += 4u) sum = sum * 31u + *(const uint32_t *)a;
    return sum;
}

/* Entries fill in order and are never removed. */
static int slot_full(void) { return g_slot_addr[MAX_SLOTS - 1u] != 0u; }

/* 1 when `base` may run code with this sum: it held the same code, or it is new and slot_record has room for it. */
static int slot_matches_sum(uint32_t base, uint32_t sum) {
    for (uint32_t i = 0; i < MAX_SLOTS; i++) {
        if (g_slot_addr[i] == base) return g_slot_sum[i] == sum;
    }
    return !slot_full();
}

static void slot_record(uint32_t base, uint32_t sum) {
    for (uint32_t i = 0; i < MAX_SLOTS; i++) {
        if (g_slot_addr[i] == base) return;
    }
    for (uint32_t i = 0; i < MAX_SLOTS; i++) {
        if (!g_slot_addr[i]) {
            g_slot_addr[i] = base;
            g_slot_sum[i] = sum;
            return;
        }
    }
}
#else
static void resident_note(uint32_t base) { (void)base; }
static int is_active_base(uint32_t base) { (void)base; return 0; }
static volatile uint32_t *mod_find(const char *path) { (void)path; return 0; }
static void mod_note(const char *path, uint32_t base, uint32_t size) { (void)path; (void)base; (void)size; }
static uint32_t image_sum(uint32_t base, uint32_t total) { (void)base; (void)total; return 0; }
static int slot_full(void) { return 0; }
static int slot_matches_sum(uint32_t base, uint32_t sum) { (void)base; (void)sum; return 1; }
static void slot_record(uint32_t base, uint32_t sum) { (void)base; (void)sum; }
#endif

typedef struct {
    uint32_t base, total, entry, flags, stack;
    int dyn_alloc;
} kphb_image_t;

/* Read an app into memory and flush it for instruction fetch. 0 ok, -1 no file, -2 bad header/size/address. */
static int load_kphb(const char *path, kphb_image_t *img) {
    uint32_t h = 0;
    /* X.KPHB is tried as the 8.3 name X.KPH first: on a FAT32 card (the camera formats SDHC so) the firmware opens no
     * long name, not even through its ~1 alias (KP, 2026-12-11). The 8.3 file wins over a stale long-name copy; the
     * path keeps its .KPHB spelling as the module's identity (slots, logs). */
    char alt[80];
    uint32_t n = 0;
    while (n < sizeof(alt) - 1u && (alt[n] = path[n]) != 0) n++;
    alt[n] = 0;
    if (n > 5u && alt[n - 5u] == '.' && alt[n - 1u] == 'B') alt[n - 1u] = 0;   /* else alt == path: opened twice */
    if (!api_file_open(alt, KPHB_O_RDONLY, &h) && !api_file_open(path, KPHB_O_RDONLY, &h)) {
        return -1;
    }

    kphb_header_t hdr;
    zero_mem((uint8_t *)&hdr, sizeof(hdr));
    uint32_t fsize = 0;
    if (!api_file_size(h, &fsize) || fsize < sizeof(hdr) ||
        !api_file_read(h, &hdr, sizeof(hdr))) {
        api_file_close(h);
        return -2;
    }

    if (hdr.magic != KPHB_MAGIC || hdr.api_ver == 0u || hdr.api_ver > KPHB_API_VER ||
        hdr.image_size == 0u || hdr.image_size > fsize - sizeof(hdr) ||
        hdr.image_size > 0x04000000u || hdr.bss_size > 0x04000000u) {
        g_kphb_api.printf("[KPHB] %s: bad header magic=0x%08x ver=%u sz=%u\n",
                          path, hdr.magic, hdr.api_ver, hdr.image_size);
        api_file_close(h);
        return -2;
    }

    uint32_t total = hdr.image_size + hdr.bss_size;
    uint32_t base_va = hdr.load_addr;
    int dyn_alloc = 0;
    int reloc = (hdr.flags & KPHB_FLAG_RELOC) != 0u;
    volatile uint32_t *existing = reloc ? mod_find(path) : 0;
    uint8_t *stage = (uint8_t *)0;
    uint32_t raw = 0;   /* a new pool block, freed again if the load fails (no code ran there yet) */
    if (reloc) {
        if (hdr.load_addr & 0xFFFFu) {
            api_file_close(h);
            return -2;
        }
        if (existing && is_active_base(existing[2])) {
            /* Never overwrite a currently running resident or background module in place */
            g_kphb_api.printf("[KPHB] %s: 0x%08x running\n", path, existing[2]);
            api_file_close(h);
            return -3;
        }
        if (existing && existing[3] >= total) {
            /* Stage reload into a temporary buffer first so an updated binary on SD never corrupts the old
             * I-cached block; if its relocated hash matches we reuse existing[2], else allocate a fresh block. */
            stage = (uint8_t *)api_alloc((total + 3u) & ~3u);
            if (!stage) {
                api_file_close(h);
                return -2;
            }
            base_va = existing[2];
        } else if (slot_full()) {
            /* a new block could not be recorded, and a later changed binary would be copied over its code */
            g_kphb_api.printf("[KPHB] %s: slots full\n", path);
            api_file_close(h);
            return -3;
        } else {
            base_va = pool_block(total, &raw);
            if (!base_va) {
                api_file_close(h);
                return -2;
            }
        }
    } else if (base_va == 0u) {
        base_va = (uint32_t)api_alloc(total);
        if (!base_va) {
            api_file_close(h);
            return -2;
        }
        dyn_alloc = 1;
    } else if (base_va < 0x44000000u || base_va + total > 0x7FF00000u) {
        g_kphb_api.printf("[KPHB] unsafe load_addr=0x%08x\n", base_va);
        api_file_close(h);
        return -2;
    }

    uint8_t *load_dst = stage ? stage : (uint8_t *)base_va;
    int rd_ok = api_file_read(h, load_dst, hdr.image_size);
    uint32_t delta = reloc ? base_va - hdr.load_addr : 0u;
    uint32_t rel_n = 0;
    uint32_t *rel = (uint32_t *)0;
    if (rd_ok && reloc) {
        rd_ok = api_file_read(h, &rel_n, 4u) && rel_n <= hdr.image_size / 2u && fsize - sizeof(hdr) - hdr.image_size == 4u + 4u * rel_n;
        if (rd_ok && rel_n) {
            rel = (uint32_t *)api_alloc(4u * rel_n);
            rd_ok = rel && api_file_read(h, rel, 4u * rel_n);
            for (uint32_t i = 0; rd_ok && i < rel_n; i++) {
                uint32_t off = rel[i] & 0x3FFFFFFFu;
                rd_ok = (off & 1u) == 0u && off + 4u <= hdr.image_size && (rel[i] >> 30) <= KPHB_REL_ARM_MOVT;
            }
            if (rd_ok) kphb_relocate(load_dst, delta, rel, rel_n);
        }
    }
    api_file_close(h);
    if (!rd_ok) {
        if (rel) api_free(rel);
        if (stage) api_free(stage);
        if (raw) api_free((void *)raw);
        if (dyn_alloc) api_free((void *)base_va);
        g_kphb_api.printf("[KPHB] %s: read/reloc failed\n", path);
        return -2;
    }

    if (hdr.bss_size) {
        zero_mem(load_dst + hdr.image_size, hdr.bss_size);
    }

    if (stage) {
        uint32_t sum = image_sum((uint32_t)stage, total);
        if (!slot_matches_sum(base_va, sum)) {
            /* Binary on SD changed since last load: move into a fresh pool block instead of violating I-cache */
            uint32_t fresh = slot_full() ? 0u : pool_block(total, &raw);
            if (!fresh) {
                if (rel) api_free(rel);
                api_free(stage);
                return -3;
            }
            if (rel_n) kphb_relocate(stage, fresh - base_va, rel, rel_n);
            base_va = fresh;
            delta = base_va - hdr.load_addr;
        }
        uint32_t *d = (uint32_t *)base_va, *s = (uint32_t *)stage;
        for (uint32_t i = 0; i < ((total + 3u) >> 2); i++) d[i] = s[i];
        api_free(stage);
    }
    if (rel) api_free(rel);

    /* Flush D-cache + PL310 L2 so instruction fetch sees the loaded code */
    api_dcache_clean((const void *)base_va, total);

    img->base = base_va;
    img->total = total;
    img->entry = dyn_alloc ? (base_va + hdr.entry) : hdr.entry + delta;
    img->flags = hdr.flags;
    img->stack = ((hdr.stack_size ? hdr.stack_size : 65536u) + 7u) & ~7u;
    img->dyn_alloc = dyn_alloc;
    if (reloc) {
        mod_note(path, base_va, total);
        slot_record(base_va, image_sum(base_va, total));
    }
    g_kphb_api.printf("[KPHB] loaded %s %u+%u B at 0x%08x entry=0x%08x flags=%u\n",
                      path, hdr.image_size, hdr.bss_size, base_va, img->entry, hdr.flags);
    return 0;
}

/* Start an app task at priority 20; returns the task id (> 0) or <= 0. */
static int start_task(uint32_t task_fn, uint32_t exinf, uint32_t stksz, void **stk_out) {
    void *stk = api_alloc(stksz);
    if (!stk) return 0;
    t_ctsk_t ctsk;
    ctsk.tskatr  = 2u; /* TA_ACT: activate immediately */
    ctsk.exinf   = exinf;
    ctsk.task    = task_fn;
    ctsk.itskpri = 20;
    ctsk.stksz   = stksz;
    ctsk.stk     = (uint32_t)stk;
    int tid = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&ctsk);
    g_kphb_api.printf("[KPHB] task %d stk 0x%08x\n", tid, (uint32_t)stk);
    if (tid <= 0) {
        api_free(stk);
        stk = (void *)0;
    }
    if (stk_out) *stk_out = stk;
    return tid;
}

#ifdef KPHB_LOADER_LOG
/* Debug build only (build.py also writes loader_log.bin; it leaves the Stage 4 dump out to fit 12 KB):
 * C:\KPHB\LOADER.LOG, the boot chain step by step (printf only reaches the UART). Rewritten whole after every line,
 * so a hang or crash still leaves the lines before it on the card. Line: tag, file name, two hex words. */
#define LLOG_SIZE 1024u
static char *g_llog;   /* a pool block, not a static array: loader_ram.bin must stay within 12 KB */
static uint32_t g_llog_len;
static void llog_hex(uint32_t v) {
    g_llog[g_llog_len++] = ' ';
    for (int i = 28; i >= 0; i -= 4) g_llog[g_llog_len++] = "0123456789abcdef"[(v >> i) & 15u];
}
static void llog(const char *tag, const char *path, uint32_t a, uint32_t b) {
    if (!g_llog) g_llog = (char *)api_alloc(LLOG_SIZE);
    if (!g_llog || g_llog_len + 64u > LLOG_SIZE) return;
    for (; *tag; tag++) g_llog[g_llog_len++] = *tag;
    if (path) {
        const char *name = path;
        for (const char *p = path; *p; p++) if (*p == '\\') name = p + 1;
        g_llog[g_llog_len++] = ' ';
        for (uint32_t n = 0; name[n] && n < 12u; n++) g_llog[g_llog_len++] = name[n];
    }
    llog_hex(a);
    llog_hex(b);
    g_llog[g_llog_len++] = '\r';
    g_llog[g_llog_len++] = '\n';
    write_new_file("C:\\KPHB\\LOADER.LOG", g_llog, g_llog_len);
}
#else
#define llog(tag, path, a, b) ((void)0)
#endif

/* Load and start one app without waiting (boot: MENU.KPHB, PATCHER.KPHB, AUTOEXEC.BIN). 1 = it ran or started. */
static int run_kphb(const char *path) {
    kphb_image_t img;
    llog("load", path, api_ticks_ms(), 0u);
    int rc = load_kphb(path, &img);
    if (rc != 0) {
        llog("fail", path, (uint32_t)rc, 0u);   /* -1 no file, -2 read/header/reloc/alloc, -3 pool/slot */
        return 0;
    }
    llog("img", path, img.base, img.total);
    llog("ent", path, img.entry, img.flags | img.stack << 8);
    if (img.flags & KPHB_FLAG_SYNC) {
        ((kphb_entry_fn)img.entry)(&g_kphb_api);
        llog("ran", path, 0u, 0u);
        if (img.dyn_alloc) api_free((void *)img.base);
        return 1;
    }
    /* the task gets the API table as its argument (exinf) */
    int tid = start_task(img.entry, (uint32_t)&g_kphb_api, img.stack, (void **)0);
    llog("task", path, (uint32_t)tid, api_ticks_ms());
    if (tid > 0) {
        resident_note(img.base);
        return 1;
    }
    if (img.dyn_alloc) api_free((void *)img.base);
    return 0;
}

#ifdef KPHB_RAM_LOADER
/* --- API v2: camera pause and exec (needs writable statics: RAM loader only) --- */

/* Stock DC tasks that react to buttons, shutter release, or redraw LCD OSD1 (list verified on the KP with Doom).
 * The CC switch scan (0x41300020) and FileSystemService stay live. */
static const char *const g_block_tasks[] = {
    "ReleaseDriveService", "ReleaseCheckService", "SwitchService", "Scheduler", "AppSwitcher",
    "CameraUiService", "GuiApp", "SchdlrGui", "SchedulerUi", "AESwitchDial",
};
#define BLOCK_TASKS (sizeof(g_block_tasks) / sizeof(g_block_tasks[0]))

static int g_pause_depth;
static int g_susp_tids[BLOCK_TASKS];
static uint32_t g_susp_n;

static int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int api_camera_pause(int pause) {
    if (pause) {
        if (g_pause_depth++ == 0) {
            const char *(*get_name)(int) = (const char *(*)(int))FW_GET_TSK_NAME;
            g_susp_n = 0;
            for (int tid = 1; tid <= 0x96 && g_susp_n < BLOCK_TASKS; tid++) {
                const char *name = get_name(tid);
                if (!name || !name[0]) continue;
                for (uint32_t i = 0; i < BLOCK_TASKS; i++) {
                    if (str_eq(name, g_block_tasks[i])) {
                        if (((int (*)(int))FW_SUS_TSK)(tid) == 0) g_susp_tids[g_susp_n++] = tid;
                        break;
                    }
                }
            }
            g_kphb_api.printf("[KPHB] camera paused (%u tasks)\n", g_susp_n);
        }
    } else if (g_pause_depth > 0 && --g_pause_depth == 0) {
        /* a held Shutter or half press would reach the stock release tasks the moment they run again */
        for (uint32_t i = 0; i < 100u && (api_key_is_down(KPHB_KEY_SWR) || api_key_is_down(KPHB_KEY_SWS)); i++) {
            api_sleep_ms(50);
        }
        for (int i = (int)g_susp_n - 1; i >= 0; i--) {
            ((int (*)(int))FW_RSM_TSK)(g_susp_tids[i]);
        }
        g_kphb_api.printf("[KPHB] camera resumed (%u tasks)\n", g_susp_n);
        g_susp_n = 0;
    }
    return g_pause_depth;
}

static int slot_ok(const kphb_image_t *img) {
    if (img->dyn_alloc) return 1;
    uint32_t sum = image_sum(img->base, img->total);
    if (!slot_matches_sum(img->base, sum)) return 0;
    slot_record(img->base, sum);
    return 1;
}

static void app_trampoline(uint32_t entry) {
    ((kphb_entry_fn)entry)(&g_kphb_api);
    api_exit_task();
}

static int api_exec_kphb(const char *path) {
    if (g_app_tid) return -1;
    kphb_image_t img;
    int rc = load_kphb(path, &img);
    if (rc) return rc == -1 ? -2 : rc;
    if (!slot_ok(&img)) {
        g_kphb_api.printf("[KPHB] %s: 0x%08x in use, power cycle\n", path, img.base);
        return -3;
    }
    if (img.flags & KPHB_FLAG_SYNC) {
        ((kphb_entry_fn)img.entry)(&g_kphb_api);
    } else {
        void *stk = (void *)0;
        g_app_done = 0;
        g_app_tid = start_task((uint32_t)app_trampoline, img.entry, img.stack, &stk);
        if (g_app_tid <= 0) {
            g_app_tid = 0;
            if (img.dyn_alloc) api_free((void *)img.base);
            return -2;
        }
        while (!g_app_done) api_sleep_ms(50);
        api_sleep_ms(20);   /* the app (priority 20) is in ext_tsk by now; let it go dormant */
        int del = ((int (*)(int))FW_DEL_TSK)(g_app_tid);
        if (del == 0) api_free(stk);   /* else keep the stack: the task may still own it */
        g_kphb_api.printf("[KPHB] %s ended (del_tsk %d)\n", path, del);
        g_app_tid = 0;
    }
    if (img.dyn_alloc) api_free((void *)img.base);
    return 0;
}
/* --- background app (overlays): started and left running; spawned again it is asked to stop --- */

static volatile int g_bg_tid, g_bg_stop;
static int g_bg_old_tid;          /* the last background task, dormant once it returned: deleted at the next spawn */
static void *g_bg_old_stk;
static char g_bg_path[64];

static void bg_trampoline(uint32_t entry) {
    ((kphb_entry_fn)entry)(&g_kphb_api);
    g_bg_base = 0;
    g_bg_tid = 0;
    ((void (*)(void))FW_EXT_TSK)();
}

static int api_spawn_kphb(const char *path) {
    if (g_bg_tid) {
        if (!str_eq(path, g_bg_path)) return -1;
        g_bg_stop = 1;
        return 0;
    }
    if (g_bg_old_tid && ((int (*)(int))FW_DEL_TSK)(g_bg_old_tid) == 0) api_free(g_bg_old_stk);
    g_bg_old_tid = 0;
    kphb_image_t img;
    int rc = load_kphb(path, &img);
    if (rc) return rc == -1 ? -2 : rc;
    if (!slot_ok(&img)) return -3;
    if (img.flags & KPHB_FLAG_SYNC) return -2;
    uint32_t n = 0;
    for (; path[n] && n + 1 < sizeof(g_bg_path); n++) g_bg_path[n] = path[n];
    g_bg_path[n] = 0;
    g_bg_stop = 0;
    g_bg_base = img.base;
    int tid = start_task((uint32_t)bg_trampoline, img.entry, img.stack, &g_bg_old_stk);
    if (tid <= 0) {
        g_bg_base = 0;
        return -2;
    }
    g_bg_tid = g_bg_old_tid = tid;
    return 1;
}

static int api_stop_requested(void) { return g_bg_stop; }
#else
static int api_camera_pause(int pause) { (void)pause; return -1; }
static int api_exec_kphb(const char *path) { (void)path; return -1; }
static int api_spawn_kphb(const char *path) { (void)path; return -1; }
static int api_stop_requested(void) { return 1; }
#endif

/* --- Entry points --- */

#ifdef KPHB_RAM_LOADER
static int file_exists(const char *path) {
    uint32_t h = 0;
    if (!api_file_open(path, KPHB_O_RDONLY, &h)) return 0;
    api_file_close(h);
    return 1;
}

/* Zero-flash RAM loader entry (loaded via C:\script\startup.ttl + SYS_rcftb + SYS_rcf at 0x48F00000).
 * Boot chain: dump (C:\DUMP.REQ) -> PATCHER.KPHB when MODS.INI exists -> resident AGENT.KPHB (USB test agent) if
 * present -> resident MENU.KPHB, else AUTOEXEC.BIN. */
static int kphb_ram_main(int argc, char **argv) {
    (void)argv;
    uint32_t base = (uint32_t)argc;   /* kphb_ram_entry's signature, for musttail */
    if (base) {
        mod_note("LOADER", base, (uint32_t)__kphb_end - (uint32_t)__kphb_start);
        resident_note(base);
    }
    g_kphb_api.printf("[KPHB] zero-flash RAM loader active (stock fw 1.31!) at 0x%08x\n", base);
    llog("start", (const char *)0, base, api_ticks_ms());
#ifndef KPHB_LOADER_LOG
    run_stage4_dump();
#else
    {   /* which names the firmware's open finds: 8.3 control, long name, generated short names, case */
        static const char *const probe[] = {
            "C:\\KPHB\\APPS.INI", "C:\\KPHB\\AGENT.KPHB", "C:\\KPHB\\AGENT~1.KPH", "C:\\KPHB\\AGENT.KPH",
            "C:\\KPHB\\agent.kphb", "C:\\KPHB\\MENU~1.KPH", "C:\\KPHB\\APPS\\HELLO.KPHB", "C:\\KPHB\\APPS\\HELLO~1.KPH",
        };
        for (uint32_t i = 0; i < sizeof(probe) / sizeof(probe[0]); i++) {
            uint32_t h = 0;
            int ok = api_file_open(probe[i], KPHB_O_RDONLY, &h);
            llog("open", probe[i], (uint32_t)ok, h);
            if (ok) api_file_close(h);
        }
    }
#endif
    if (file_exists("C:\\KPHB\\MODS.INI")) {
        run_kphb("C:\\KPHB\\PATCHER.KPHB");
    }
    run_kphb("C:\\KPHB\\AGENT.KPHB");
    if (!run_kphb("C:\\KPHB\\MENU.KPHB")) {
        run_kphb("C:\\KPHB\\AUTOEXEC.BIN");
    }
    llog("done", (const char *)0, api_ticks_ms(), 0u);
    return 0;
}

/* SYS_rcftb put this image at its link address, which the firmware's pool also hands out (movie buffers on the KP):
 * copy it into a pool block with the relocation table build.py put at __kphb_end, and run on from there. The copy
 * at the link address is not used again. */
__attribute__((section(".text.entry")))
int kphb_ram_entry(int argc, char **argv) {
    (void)argc; (void)argv;
    uint32_t start = (uint32_t)__kphb_start, size = (uint32_t)__kphb_end - start, raw;
    g_first_copy = start;   /* set before the copy, so the moved loader has it too */
    const uint32_t *rel = (const uint32_t *)__kphb_end;
    uint32_t base = rel[0] < size / 2u ? pool_block(size, &raw) : 0u;
    if (!base) {
        g_kphb_api.printf("[KPHB] no pool block, loader at 0x%08x\n", start);
        return kphb_ram_main(0, argv);
    }
    for (uint32_t i = 0; i < size; i += 4u) *(volatile uint32_t *)(base + i) = *(const uint32_t *)(start + i);
    kphb_relocate((uint8_t *)base, base - start, rel + 1, rel[0]);
    api_dcache_clean((const void *)base, size);
    /* musttail: the moved loader returns straight to SYS_rcf, never into this copy (the pool may hand it out) */
    int (*moved)(int, char **) = (int (*)(int, char **))((uint32_t)kphb_ram_main + (base - start));
    __attribute__((musttail)) return moved((int)base, argv);
}
#else
/* Hooked from 0x404aa268 (replaces `bl 0x404e1770`) */
__attribute__((section(".text.entry")))
void kphb_boot_hook(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    /* Always execute the original Developers/Script check first */
    ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))FW_ORIG_HOOK)(r0, r1, r2, r3);

    /* Skip our payloads if DevelopersApplication was already selected */
    if (r1 && *(const uint8_t *)(r1 + 4u) == 1u) {
        return;
    }

    run_stage4_dump();
    run_kphb("C:\\KPHB\\AUTOEXEC.BIN");
}
#endif
