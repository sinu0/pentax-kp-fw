/*
 * Firmware log to the card (bg=1): appends the camera's own Log() lines to C:\KPHB\FW.LOG, so that the last lines before
 * a hang or a reset can be read on a computer and compared with a QEMU log. OK in the launcher stops it.
 *
 * It only reads the firmware's log ring (as agent.c's KPHB_LOG does over USB). The file is written at most once a second
 * and closed after every write, so a reset loses about the last second. A file over 1 MB starts again when the app
 * starts; at 2 MB, or when the card is full, locked or out, the app stops writing and ends.
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_LOG_CTRL  0x41026540u   /* +8: ring header {start, write, size, ?, buffer} (docs/usb-live.md, KPHB_LOG) */
#define LOG_PATH     "C:\\KPHB\\FW.LOG"
#define LINE_MAX     512u
#define OLD_MAX      0x100000u
#define FILE_MAX     0x200000u

static const kphb_api_t *api;
static char out[8192];
static uint32_t out_n, lost, file_n;

static void put_c(char c) { if (out_n < sizeof(out)) out[out_n++] = c; }
static void put_s(const char *s) { while (*s) put_c(*s++); }

static void put_u(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    put_s(b + i);
}

/* Entries from *pos up to the write position, as "[ms] text" lines, while they fit in `out`. */
static void drain(uint32_t *pos, int *synced) {
    const volatile uint32_t *hdr = *(const volatile uint32_t *const volatile *)(FW_LOG_CTRL + 8u);
    if (!hdr) return;
    uint32_t wpos = hdr[1], size = hdr[2], p = *pos, used = 0;
    const volatile uint8_t *buf = (const volatile uint8_t *)hdr[4];
    if (!buf || size < 64u || size > 0x40000u || wpos >= size) return;
#define AT(o) buf[p + (o) < size ? p + (o) : p + (o) - size]
    if (!*synced) {
        *synced = 1;
        p = (hdr[0] <= wpos && buf[wpos] == 0u) ? 0u : wpos;   /* the whole boot, unless the ring has wrapped */
    }
    while (p != wpos && used < size && out_n + LINE_MAX + 32u < sizeof(out)) {
        uint32_t avail = wpos > p ? wpos - p : size - p + wpos, n = 0, step;
        if (AT(0) == 1u) {            /* binary entry, 0x30 bytes */
            step = 0x30u;
            if (avail < step) break;
        } else if (AT(0) == 0u) {     /* 12-byte header (+4: ms) and a NUL-terminated text */
            while (12u + n < avail && n < LINE_MAX && AT(12u + n)) n++;
            if (n < LINE_MAX && 12u + n >= avail) break;   /* still being written */
            if (n == LINE_MAX) { lost++; p = wpos; break; }
            put_c('[');
            put_u((uint32_t)AT(4u) | (uint32_t)AT(5u) << 8 | (uint32_t)AT(6u) << 16 | (uint32_t)AT(7u) << 24);
            put_s("] ");
            for (uint32_t i = 0; i < n; i++) put_c((char)AT(12u + i));
            if (!n || AT(12u + n - 1u) != '\n') put_c('\n');
            step = 13u + n;
        } else {                      /* overtaken by the writer */
            lost++;
            p = wpos;
            break;
        }
        p = p + step < size ? p + step : p + step - size;
        used += step;
    }
#undef AT
    *pos = p;
}

static int flush(void) {
    uint32_t h = 0;
    if (!out_n) return 1;
    if (!api->file_open(LOG_PATH, KPHB_O_APPEND, &h) && !api->file_open(LOG_PATH, KPHB_O_CREATE, &h)) return 0;
    int ok = api->file_write(h, out, out_n);
    api->file_close(h);
    file_n += out_n;
    out_n = 0;
    return ok;
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    if (!KPHB_HAS(api, stop_requested)) return;
    uint32_t h = 0, pos = 0;
    int synced = 0, ok;
    if (api->file_open(LOG_PATH, KPHB_O_RDONLY, &h)) {
        api->file_size(h, &file_n);
        api->file_close(h);
        if (file_n > OLD_MAX) {
            api->file_delete(LOG_PATH);
            file_n = 0;
        }
    }
    put_s("=== FWLOG start\n");
    ok = flush();
    api->printf(ok ? "[FWLOG] running\n" : "[FWLOG] cannot write " LOG_PATH "\n");
    for (uint32_t t = 1; ok && !api->stop_requested(); t++) {
        api->sleep_ms(100);
        drain(&pos, &synced);
        if (t % 10u == 0u || out_n > sizeof(out) / 2u) ok = flush();
        if (!ok) api->printf("[FWLOG] write error: card full, locked or out\n");
        if (ok && file_n > FILE_MAX) {
            api->printf("[FWLOG] file full\n");
            break;
        }
    }
    if (ok) flush();
    api->printf("[FWLOG] stopped: %u bytes, %u gaps\n", file_n, lost);
}
