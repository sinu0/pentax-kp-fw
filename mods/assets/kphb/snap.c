/*
 * State snapshot (bg=1): each press of RAW appends the task list, the LCD and GIC registers and the audio objects to
 * C:\KPHB\SNAP.TXT, to compare the camera with QEMU in the same state. OK in the launcher stops it.
 *
 * It only reads, and no register with a read side effect: from the GIC only the distributor's enable and pending words
 * (never the CPU interface, whose acknowledge register takes an interrupt), from the display only layer settings of the
 * LCD side (not the HDMI side, which may have no clock).
 */
#include <stdint.h>
#include "kphb_api.h"

#define SNAP_PATH        "C:\\KPHB\\SNAP.TXT"
#define MMIO32(a)        (*(const volatile uint32_t *)(a))
#define FW_REF_TSK       0x403E4934u   /* (tid, buf): state, priority, base priority, wait factor, wait object (u16 each) */
#define FW_GET_TSK_NAME  0x407402C8u
#define MAX_TID          0x96          /* as the firmware's SYS_tskt */
#define FW_AUDIO_LIT     0x408D6598u   /* FUN_408d63d8's literal: the holder; +4 AudioService (0x118 B), its +0xC0 the driver */
#define FW_GUI_FACTORY   0x4101FDE0u   /* as menu.c */
#define FW_GUI_ACTIVE_MODE 0x406ED14Cu
#define GIC_DIST         0xF8101000u
#define LCD              0x200C4000u

static const kphb_api_t *api;
static char out[32768];
static uint32_t out_n;

static void put_c(char c) { if (out_n < sizeof(out)) out[out_n++] = c; }
static void put_s(const char *s) { while (*s) put_c(*s++); }
static void put_h(uint32_t v, int digits) { while (digits--) put_c("0123456789abcdef"[(v >> (4 * digits)) & 15u]); }

static void put_u(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    put_s(b + i);
}

static int ram(uint32_t a) { return a >= 0x40000000u && a < 0x7FFFF000u && !(a & 3u); }

/* "name+0c0: 8 words" lines */
static void words(const char *name, uint32_t base, uint32_t from, uint32_t to) {
    for (uint32_t o = from; o < to; o += 4u) {
        if (!((o - from) & 31u)) {
            put_s(o == from ? "" : "\n");
            put_s(name);
            put_c('+');
            put_h(o, 3);
            put_c(':');
        }
        put_c(' ');
        put_h(MMIO32(base + o), 8);
    }
    put_c('\n');
}

static void tasks(void) {
    put_s("tid pri bpri stat wait wobj name\n");
    for (int t = 1; t <= MAX_TID; t++) {
        uint16_t r[32];   /* T_RTSK is shorter */
        if (((int (*)(int, void *))FW_REF_TSK)(t, r)) continue;
        put_u((uint32_t)t);
        static const uint8_t order[] = {1, 2, 0, 3, 4};
        for (uint32_t i = 0; i < sizeof(order); i++) {
            put_c(' ');
            if (order[i] == 0 || order[i] == 3) put_h(r[order[i]], 4);
            else put_u(r[order[i]]);
        }
        const char *name = ((const char *(*)(int))FW_GET_TSK_NAME)(t);
        put_c(' ');
        put_s(name ? name : "?");
        put_c('\n');
    }
}

static void lcd(void) {
    static const struct { const char *name; uint32_t base; uint16_t reg[11]; } L[] = {
        {"main", LCD, {0x100, 0x110, 0x200, 0x204, 0x208, 0x210, 0x220, 0x240, 0x250}},
        {"out ", LCD + 0x1000u, {0x100, 0x110, 0x410, 0x414}},
        {"osd0", LCD + 0x2000u, {0x100, 0x110, 0x200, 0x204, 0x208, 0x400, 0x440, 0x4C0, 0x500, 0x540}},
        {"osd1", LCD + 0x3000u, {0x100, 0x110, 0x200, 0x204, 0x208, 0x400, 0x440, 0x4C0, 0x500, 0x540}},
    };
    for (uint32_t i = 0; i < sizeof(L) / sizeof(L[0]); i++) {
        put_s(L[i].name);
        for (const uint16_t *r = L[i].reg; *r; r++) {
            put_c(' ');
            put_h(*r, 3);
            put_c('=');
            put_h(MMIO32(L[i].base + *r), 8);
        }
        put_c('\n');
    }
}

static uint32_t gui_mode(void) {
    uint32_t gui = MMIO32(FW_GUI_FACTORY + 4u), mgr = ram(gui) ? MMIO32(gui + 0xACu) : 0u;
    return ram(mgr) ? ((uint32_t (*)(uint32_t))FW_GUI_ACTIVE_MODE)(mgr) : 0u;
}

static int snap(uint32_t n) {
    out_n = 0;
    put_s("=== SNAP ");
    put_u(n);
    put_s(", ms ");
    put_u(api->ticks_ms());
    put_s(", GUI mode ");
    put_u(gui_mode());
    put_s("\n[gic]\n");
    words("enable", GIC_DIST, 0x100u, 0x120u);   /* IRQ 0..255 */
    words("pending", GIC_DIST, 0x200u, 0x220u);
    put_s("[lcd]\n");
    lcd();
    put_s("[audio]\n");
    uint32_t holder = MMIO32(FW_AUDIO_LIT), svc = ram(holder) ? MMIO32(holder + 4u) : 0u;
    uint32_t drv = ram(svc) ? MMIO32(svc + 0xC0u) : 0u;
    put_s("service ");
    put_h(svc, 8);
    put_s(" driver ");
    put_h(drv, 8);
    put_c('\n');
    if (ram(svc)) words("service", svc, 0, 0x118u);
    if (ram(drv)) words("driver", drv, 0, 0xC4u);
    put_s("[tasks]\n");
    tasks();
    uint32_t h = 0;
    if (!api->file_open(SNAP_PATH, KPHB_O_APPEND, &h) && !api->file_open(SNAP_PATH, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, out, out_n);
    api->file_close(h);
    return ok;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    api->printf("[SNAP] running: RAW writes " SNAP_PATH "\n");
    int was = 1;
    for (uint32_t n = 0; !api->stop_requested(); api->sleep_ms(20)) {
        int down = api->key_is_down(KPHB_KEY_RAW) != 0;
        if (down && !was) {
            int ok = snap(++n);
            api->printf(ok ? "[SNAP] %u: %u bytes\n" : "[SNAP] %u: cannot write " SNAP_PATH "\n", n, out_n);
        }
        was = down;
    }
    api->printf("[SNAP] stopped\n");
}
