#ifndef KPHB_API_H
#define KPHB_API_H

#include <stdint.h>

/*
 * Pentax KP Homebrew (KPHB) binary format and runtime API v2 (fw 1.31).
 * v2 appends fields after v1's (v1 offsets unchanged); check api->version >= 2 before using them.
 *
 * File layout of C:\KPHB\AUTOEXEC.BIN:
 *   [0x00..0x1F] kphb_header_t (32 bytes, little-endian)
 *   [0x20..    ] raw binary image of `image_size` bytes
 *   with KPHB_FLAG_RELOC: uint32_t count, then count entries (offset in the image | kind << 30, KPHB_REL_*)
 */

#define KPHB_MAGIC      0x4248504Bu  /* "KPHB" */
#define KPHB_API_VER    2u   /* the loader also accepts v1 app headers */

/* Header flags */
#define KPHB_FLAG_SYNC  (1u << 0)    /* Run synchronously in boot hook (before GUI starts) */
/* The image is linked at load_addr (a 64 KB multiple) but goes into a block of the firmware's memory pool, moved by
 * a 64 KB multiple: the pool also hands out the fixed addresses (the KP's movie buffers overwrote 0x48A00000). The
 * RAM loader keeps the block for the rest of the power cycle and gives it to the same app only (A9 I-cache). */
#define KPHB_FLAG_RELOC (1u << 1)
#define KPHB_REL_ABS32     0u   /* 32-bit address: + delta */
#define KPHB_REL_THM_MOVT  1u   /* Thumb-2 MOVT: high half + delta >> 16 (the MOVW low half does not change) */
#define KPHB_REL_ARM_MOVT  2u   /* ARM MOVT, likewise */

/* api->shared (RAM loader): words the loader owns, for the modules and the host (agent command `kphb`) */
#define KPHB_SH_CRASH_MAGIC  0u   /* "KCRS" once the agent's fault catcher is on */
#define KPHB_SH_CRASH_SEQ    1u   /* + 1 per caught fault: the resident menu shows the record */
#define KPHB_SH_CRASH_TEXT   2u   /* the record's text (agent memory) */
#define KPHB_SH_MODS         3u   /* modules loaded this power cycle (the loader first) */
#define KPHB_SH_MOD0         4u   /* then per module: name (8 bytes), base, image + bss bytes */
#define KPHB_SH_MAX_MODS     24u
#define KPHB_SH_WORDS        (KPHB_SH_MOD0 + 4u * KPHB_SH_MAX_MODS)

/* The mods PATCHER.KPHB applied in this boot, in its own memory (kept like its code): AGENT.KPHB finds it by the two
 * magic words inside the module "PATCHER" of api->shared, so no loader change and nothing from an earlier boot. */
#define KPHB_MODREC_M0     0x444F4D4Bu  /* "KMOD" */
#define KPHB_MODREC_M1     0x31434552u  /* "REC1" */
#define KPHB_MODREC_WORDS  96u
typedef struct {
    uint32_t magic0, magic1;
    uint32_t safe;          /* safe mode: nothing applied */
    uint32_t n;             /* patched places */
    struct { uint32_t va; uint16_t len, name; } w[KPHB_MODREC_WORDS];   /* name: offset in names */
    char names[384];        /* MODS.INI keys with at least one patch applied, ", " between */
} kphb_modrec_t;

static inline const volatile kphb_modrec_t *kphb_modrec_find(const volatile uint32_t *sh) {
    for (uint32_t i = 0; sh && i < sh[KPHB_SH_MODS] && i < KPHB_SH_MAX_MODS; i++) {
        const volatile uint32_t *m = &sh[KPHB_SH_MOD0 + 4u * i];
        if (m[0] != 0x43544150u || m[1] != 0x00524548u) continue;   /* "PATCHER" */
        for (uint32_t a = m[2]; a + sizeof(kphb_modrec_t) <= m[2] + m[3]; a += 4u) {
            const volatile kphb_modrec_t *r = (const volatile kphb_modrec_t *)a;
            if (r->magic0 == KPHB_MODREC_M0 && r->magic1 == KPHB_MODREC_M1) return r;
        }
    }
    return 0;
}

/* FileSystemService open modes (qemu/hw/misc/kp-stub-files.c) */
#define KPHB_O_CREATE   0
#define KPHB_O_RDONLY   1
#define KPHB_O_RDWR     2
#define KPHB_O_APPEND   3
#define KPHB_O_TRUNC    4

/* Seek origins */
#define KPHB_SEEK_SET   0
#define KPHB_SEEK_CUR   1
#define KPHB_SEEK_END   2

/* DC switch IDs (emu/kp/keys.py, table 0x40AA74E0) */
#define KPHB_KEY_OK       0x00u
#define KPHB_KEY_LEFT     0x01u
#define KPHB_KEY_RIGHT    0x02u
#define KPHB_KEY_UP       0x03u
#define KPHB_KEY_DOWN     0x04u
#define KPHB_KEY_INFO     0x05u
#define KPHB_KEY_LIVE     0x06u
#define KPHB_KEY_AFMODE   0x08u
#define KPHB_KEY_ERASE    0x09u
#define KPHB_KEY_RAW      0x0Au
#define KPHB_KEY_AFMDSEL  0x0Bu
#define KPHB_KEY_MOVIE    0x0Du
#define KPHB_KEY_XVAVSET  0x14u
#define KPHB_KEY_GREEN    0x1Du
#define KPHB_KEY_AFSTART  0x1Eu
#define KPHB_KEY_SWR      0x1Fu
#define KPHB_KEY_SWS      0x21u
#define KPHB_KEY_MENU     0x22u
#define KPHB_KEY_MAIN     0x23u
#define KPHB_KEY_DISP     0x31u
#define KPHB_KEY_LIGHT    0x32u
#define KPHB_KEY_GPS      0x33u
#define KPHB_KEY_DOOR     0x34u

/* LCD OSD1 dimensions */
#define KPHB_LCD_W        720u
#define KPHB_LCD_H        480u
#define KPHB_LCD_PITCH    (720u * 4u)

typedef struct {
    uint32_t magic;       /* KPHB_MAGIC */
    uint32_t api_ver;     /* KPHB_API_VER */
    uint32_t load_addr;   /* Fixed VA (e.g. 0x48000000), link address with KPHB_FLAG_RELOC, or 0 for dynamic pool alloc */
    uint32_t image_size;  /* Bytes of image immediately following this header */
    uint32_t bss_size;    /* Zero-initialized bytes after image_size */
    uint32_t entry;       /* Entry VA (bit 0 = 1 for Thumb); if load_addr==0, offset from base */
    uint32_t flags;       /* KPHB_FLAG_* */
    uint32_t stack_size;  /* Task stack bytes (0 -> 65536) */
} kphb_header_t;

typedef struct kphb_api {
    uint32_t version;
    uint32_t size;

    /* Logging & time */
    int      (*printf)(const char *fmt, ...);
    uint32_t (*ticks_ms)(void);
    void     (*sleep_ms)(uint32_t ms);
    void     (*exit_task)(void);

    /* Memory (Pool 0, 946 MB) */
    void    *(*alloc)(uint32_t size);
    void     (*free)(void *ptr);

    /* FAT file I/O (C:\ = SD card) */
    int      (*file_open)(const char *path, int mode, uint32_t *handle_out);
    int      (*file_close)(uint32_t handle);
    int      (*file_read)(uint32_t handle, void *buf, uint32_t len);
    int      (*file_write)(uint32_t handle, const void *buf, uint32_t len);
    int      (*file_seek)(uint32_t handle, int32_t offset, int whence);
    int      (*file_size)(uint32_t handle, uint32_t *size_out);
    int      (*file_mkdir)(const char *path);
    int      (*file_delete)(const char *path);

    /* Raw NAND read: 2048-byte pages, physical block & page */
    int      (*nand_read_raw)(uint32_t block, uint32_t page, uint32_t count, void *buf);

    /* Cache maintenance (USR-mode safe: L1 D-cache clean + PL310 clean) */
    void     (*dcache_clean)(const void *addr, uint32_t len);

    /* LCD OSD1 (720x480 RGBA8888, 0xAABBGGRR) */
    uint32_t (*osd_get_fb)(uint32_t *w_out, uint32_t *h_out, uint32_t *pitch_out);
    void     (*osd_set_fb)(uint32_t fb_addr, uint32_t w, uint32_t h, uint32_t pitch);

    /* Input: live 17-byte CC switch block (0x41300020) and helper */
    const volatile uint8_t *switch_block;
    uint32_t (*key_is_down)(uint32_t sw_id);

    /* Hardware metadata */
    uint32_t board_ver_addr;
    uint32_t mmu_l1_table;

    /* --- v2 (zero-flash RAM loader only; the flash loader's versions return -1) --- */

    /* pause=1 suspends the stock UI/shutter/scheduler tasks, pause=0 resumes them (nested: the outermost resume
     * wins, and it waits for Shutter/half press release first). Returns the new depth, or -1. */
    int      (*camera_pause)(int pause);
    /* Load an app (.kphb) from the card, run it and return when it calls exit_task (sync apps: when they return).
     * One app at a time. 0 ok, -1 busy/unsupported, -2 bad file, -3 slot holds other code this boot (reboot). */
    int      (*exec_kphb)(const char *path);
    /* Start a background app (one at a time) and return at once; called again with the same path it asks that
     * app to stop. 1 started, 0 stop asked, -1 another background app runs / unsupported, -2 bad file, -3 slot.
     * A background app must poll stop_requested() and return from app_main (not call exit_task). */
    int      (*spawn_kphb)(const char *path);
    int      (*stop_requested)(void);
    volatile uint32_t *shared;   /* KPHB_SH_* words (KPHB_HAS(api, shared)) */
} kphb_api_t;

/* An API field exists in this loader (fields appended after v2's first ones: check before calling). */
#define KPHB_HAS(api, field) ((api)->size > __builtin_offsetof(kphb_api_t, field))

typedef void (*kphb_entry_fn)(const kphb_api_t *api);

#endif /* KPHB_API_H */
