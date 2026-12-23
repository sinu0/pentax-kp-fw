/*
 * Live ND: one long exposure from full-size live-view frames, without a filter and without moving the shutter.
 * Background KPHB app (bg=1), started and stopped from the launcher. Still live view, camera on a tripod.
 *
 * The app switches live view to the 3000x2000 frames of the MJPEG app's 3K presets, 15 a second (kphb_lv3k.h, nothing in the
 * firmware's code is changed), and adds them up in RAM:
 *   Average: the mean, as behind an ND filter: smooth water, no passers-by, less noise.
 *   Lighten: the brightest value of every pixel: light trails, light painting.
 * RAW/Fx1 starts, RAW again ends it and saves C:\KPHB\LIVEND\LND_nnnn.JPG. A half press, the end of live view, the power switch
 * and the launcher end it too, and what was added up so far is saved. GREEN changes between Average and Lighten.
 *
 * C:\KPHB\LIVEND.INI, all optional, read when the app starts:
 *   lighten=0    1 = start with Lighten
 *   frames=0     2..256: ends by itself after so many frames; 0 = at the next RAW
 *   tiff=0       1 = Average also writes LND_nnnn.TIF, 16 bits per colour (36 MB)
 *
 * How long: Lighten has no limit. The 16-bit sums of Average are full after 256 frames (17 s at 15 frames/s); then they and
 * their weight are halved and only every second frame is taken from there on, and so on. So every stretch of time counts the
 * same, however long it gets, and the picture is always the mean of 128 to 256 frames.
 * shortcut: the mean is taken of the finished (gamma-encoded) picture, so bright spots that come and go count less than behind
 * a real ND filter; adding up linear light needs a table per pixel, for when highlights in water look dull.
 *
 * Which rows can be read when, without a torn frame: kphb_livend.h. C:\KPHB\LIVEND.LOG has one line per picture:
 * f = frames in it, of = frames the sensor gave meanwhile, pass = ms per frame without the waits, average/most, split = passes
 * that ran into the next frame, redo = bands read too late and read again, rst = VSYNC counter restarts
 * and stops.
 */
#include <stdint.h>
#include "kphb_api.h"
#include "kphb_lvosd.h"

static const kphb_api_t *api;
#include "kphb_shoot.h"
#include "kphb_lv3k.h"
#include "kphb_livend.h"

#define BAND     4u      /* rows at a time: with their chroma 18 KB, so the copy stays in the 32 KB data cache */
#define JPG_ROOM (12u * 1024u * 1024u)
#define PITCH(w) (((w) + 31u) & ~31u)   /* bytes per row of the copy and of the finished picture; the sums have twice that */
#define BOX_X    16u
#define BOX_Y    372u    /* clear of the camera's own icons, as in Motion Shot */
#define BOX_W    460u
#define BOX_H    56u
#define HINT     "Leave live view and enter it again"

static uint32_t *fb;
static int mine;                 /* OSD0 shows fb */
static uint32_t lighten, frames_max, tiff;
static char status[60];

static void log_line(const char *s) {
    uint32_t h = 0u, n = 0u;
    while (s[n]) n++;
    if (api->file_open("C:\\KPHB\\LIVEND.LOG", KPHB_O_APPEND, &h) || api->file_open("C:\\KPHB\\LIVEND.LOG", KPHB_O_CREATE, &h)) {
        api->file_write(h, s, n);
        api->file_close(h);
    }
    api->printf("%s", s);
}

static void hud(const char *a, const char *b, int rec) {
    if (!osd0_hold(fb, &mine)) return;
    box(fb, BOX_X, BOX_Y, BOX_W, BOX_H, rec ? 0xD0141450u : 0xB8101010u);
    text1(fb, BOX_X + 10u, BOX_Y + 8u, a, rec ? 0xFF7070FFu : 0xFFFFFFFFu);
    text1(fb, BOX_X + 10u, BOX_Y + 30u, b, 0xFFE0E0E0u);
    api->dcache_clean(fb + BOX_Y * W, BOX_H * W * 4u);
}

static const char *way(void) { return lighten ? "Lighten" : "Average"; }

/* One exposure: sums (Average) or the picture itself (Lighten), and what the rows of it are worth */
static uint32_t *sums, *pic;     /* luma rows, then chroma rows */
static uint8_t *jpg;
static uint32_t w, h, pitch, weight, done;   /* weight of a whole pass so far; rows of the pass that a stop cut off */
static uint32_t band[(BAND + BAND / 2u) * PITCH(6096u) / 4u];

/* The mean of row r (chroma rows follow the luma rows): the rows a cut-off pass still reached have one frame more */
static uint32_t row_k(uint32_t r) {
    static uint32_t k, of;
    const uint32_t wt = weight + ((r < h ? r : (r - h) * 2u) < done ? 256u : 0u);
    if (wt != of) k = nd_k(of = wt);
    return k;
}

static uint32_t save_tiff(const char *path) {
    static const uint16_t tag[][4] = {   /* tag, type, count, value; little-endian TIFF 6.0 */
        {256, 4, 1, 0}, {257, 4, 1, 0}, {258, 3, 3, 8}, {259, 3, 1, 1}, {262, 3, 1, 2}, {273, 4, 1, 256}, {277, 3, 1, 3}, {278, 4, 1, 0}, {279, 4, 1, 0}};
    enum { TAGS = sizeof(tag) / sizeof(tag[0]) };
    uint32_t fh = 0u, ok, n = 256u;
    uint8_t *b = jpg;
    if (!api->file_open(path, KPHB_O_CREATE, &fh)) return 0u;
    mem_zero(b, 256u);
    b[0] = b[1] = 'I'; b[2] = 42u; b[4] = 16u;                          /* the directory is at 16 */
    b[8] = b[10] = b[12] = 16u;                                         /* bits per sample */
    b[16] = TAGS;
    for (uint32_t i = 0; i < TAGS; i++) {
        uint8_t *e = b + 18u + 12u * i;
        const uint32_t v = i == 0u ? w : i == 1u || i == 7u ? h : i == 8u ? w * h * 6u : tag[i][3];
        e[0] = (uint8_t)tag[i][0]; e[1] = (uint8_t)(tag[i][0] >> 8); e[2] = (uint8_t)tag[i][1]; e[4] = (uint8_t)tag[i][2];
        for (uint32_t k = 0; k < 4u; k++) e[8u + k] = (uint8_t)(v >> 8u * k);
    }
    ok = 1u;
    for (uint32_t r = 0; r < h && ok; r++) {
        if (n + w * 6u > JPG_ROOM) { ok = api->file_write(fh, jpg, n) != 0; n = 0u; }
        nd_rgb16((uint16_t *)(void *)(jpg + n), sums + r * pitch / 2u, sums + (h + r / 2u) * pitch / 2u, w, row_k(r));
        n += w * 6u;
    }
    ok = ok && api->file_write(fh, jpg, n);
    api->file_close(fh);
    if (!ok) api->file_delete(path);
    return ok;
}

/* The JPEG of `pic` from the camera's codec; its bytes, or 0 */
static uint32_t encode(void) {
    lv_frame_src_t src;
    mem_zero(&src, sizeof(src));
    src.y_base = (uint32_t)pic;
    src.uv_base = src.y_base + h * pitch;
    src.w = w; src.h = h; src.pitch = pitch;
    for (g_jpg_q = 950u; g_jpg_q >= 650u; g_jpg_q -= 100u) {   /* lower only when it does not fit */
        cache_sync_range((uint32_t)pic, h * pitch * 3u / 2u);
        cache_sync_range((uint32_t)jpg, JPG_ROOM);
        const uint32_t jcs = hw_jpeg_submit(&src, w, h, jpg, JPG_ROOM);
        if (!jcs) return 0u;
        for (uint32_t t = 0; !g_jcs_done && t < 1000u; t++) api->sleep_ms(1);
        ((void (*)(uint32_t))FW_JCS_FINISH)(jcs);
        cache_inv_dma((uint32_t)jpg, JPG_ROOM);
        if (g_jcs_done && g_jcs_len > 4u && g_jcs_len <= JPG_ROOM && jpg[0] == 0xFFu && jpg[1] == 0xD8u) return g_jcs_len;
    }
    return 0u;
}

static char path[40];            /* C:\KPHB\LIVEND\LND_nnnn.JPG */

static int save(void) {
    uint32_t fh = 0u, no = 1u, n, ok;
    if (!lighten)
        for (uint32_t r = 0; r < h + h / 2u; r++) nd_mean(pic + r * pitch / 4u, sums + r * pitch / 2u, w, row_k(r));
    api->file_mkdir("C:\\KPHB\\LIVEND");
    for (; no <= 9999u; no++) {
        char *p = put_s(path, "C:\\KPHB\\LIVEND\\LND_");
        for (uint32_t d = 1000u; d > no && d > 1u; d = udiv(d, 10u)) *p++ = '0';
        put_s(put_u(p, no), ".JPG");
        if (!api->file_open(path, KPHB_O_RDONLY, &fh)) break;
        api->file_close(fh);
    }
    if (no > 9999u) { put_s(status, "LIVEND folder is full"); return 0; }
    if (!(n = encode())) { put_s(status, "NOT SAVED: JPEG codec error"); return 0; }
    ok = api->file_open(path, KPHB_O_CREATE, &fh) != 0;
    if (ok) {
        ok = api->file_write(fh, jpg, n) != 0;
        api->file_close(fh);
        if (!ok) api->file_delete(path);
    }
    if (ok && tiff && !lighten && api->key_is_down(KPHB_KEY_MAIN)) {   /* the camera goes off in about a second: no time for 36 MB */
        put_s(path + 24, "TIF");
        ok = save_tiff(path);
        put_s(path + 24, "JPG");
    }
    if (!ok) put_s(status, "NOT SAVED: card error (full?)");
    return (int)ok;
}

/* Why the exposure ends now, or 0. RAW must have been up since the start. */
static const char *stop_why(int *raw_up) {
    static uint32_t t_mode;
    if (api->stop_requested()) return "app";
    if (!api->key_is_down(KPHB_KEY_RAW)) *raw_up = 1;
    else if (*raw_up) return "raw";
    if (api->key_is_down(KPHB_KEY_SWS) || api->key_is_down(KPHB_KEY_SWR)) return "shutter";
    const uint32_t now = api->ticks_ms();
    if (now - t_mode < 20u) return 0;
    t_mode = now;
    return get_gui_mode() == 3u ? 0 : "lv";
}

static void expose(void) {
    lv_frame_src_t src;
    uint32_t hd, vd, free0, big, free1;
    status[0] = 0;
    if (!get_lv_frame_src(&src) || !src.is_fullres || src.rot || !sg_timing(&hd, &vd)) {
        put_s(status, "No live view frames");
        return;
    }
    w = src.w & ~15u;            /* the codec's blocks */
    h = src.h & ~15u;
    pitch = PITCH(w);
    const uint32_t pic_len = h * pitch * 3u / 2u, need = pic_len * (lighten ? 1u : 3u) + JPG_ROOM + 64u;
    pool_info(&free0, &big);
    uint8_t *const mem = big >= need + POOL_MARGIN ? api->alloc(need) : 0;
    if (!mem) {
        put_s(put_u(put_s(status, "Not enough memory: "), big >> 20), " MB free");
        api->printf("[LIVEND] refused: needs %u, pool max %u\n", need, big);
        return;
    }
    jpg = (uint8_t *)(((uint32_t)mem + 63u) & ~63u);
    pic = (uint32_t *)(void *)(jpg + JPG_ROOM);
    sums = lighten ? pic : pic + pic_len / 4u;
    for (uint32_t i = 0; i < pic_len / 4u * (lighten ? 1u : 2u); i++) sums[i] = 0u;

    /* Read straight, not through the factory: the objects live from boot */
    const uint32_t lv = lv_service(), lvbm = *(const volatile uint32_t *)(((uint32_t (*)(void))FW_LV_FACTORY)() + 0x1Cu);
    const volatile uint16_t *const vsync = (const volatile uint16_t *)(lv + 0x7E8u);
    const volatile uint32_t *const slot0 = (const volatile uint32_t *)(lvbm + 0x4Cu);
    const volatile uint8_t *const alloced = (const volatile uint8_t *)(lvbm + 0x181u);
    nd_t s;
    nd_start(&s, *vsync);
    nd_rate(&s, hd, vd, 2u, h, udiv32);
    const uint32_t t0 = api->ticks_ms();
    uint32_t f0 = 0u, epoch_f = 0u, epoch_n = 0u, n = 0u, step = 1u, r = 0u, t_hud = t0 - 1000u;
    uint32_t t_pass = t0, slept = 0u, busy_sum = 0u, busy_max = 0u, t_new = t0, v_was = ~0u;
    int raw_up = 0;
    const char *why = 0;
    weight = done = 0u;
    api->printf("[LIVEND] start %s %ux%u, frame %u us, row %u/256 us, pool free %u\n", way(), w, h, s.per, s.row256, free0);
    for (;;) {
        /* A pass that has begun is finished, or the lower rows would lack the last frame: a light trail cut off at one
         * height. Only the end of live view does not wait. */
        stay_on();
        const char *const stop = stop_why(&raw_up);
        if (stop && (!why || stop[0] == 'l')) why = stop;
        if (why && (!r || why[0] == 'l')) break;
        uint32_t m0 = api->ticks_ms();
        uint32_t v = *vsync, m1 = api->ticks_ms();
        nd_poll(&s, m0, v, m1);
        if (v != v_was) { v_was = v; t_new = m0; }
        if (m0 - t_new > 2000u || !*alloced || *slot0 != src.y_base || (m0 - t_hud > 500u && sensor_mode_now() != 0x24u)) { why = why ? why : "src"; break; }
        if (m0 - t_hud > 500u) {
            char a[60], b[60], *p = put_s(put_s(a, "LIVE ND "), way());
            put_s(p, "   RAW saves");
            p = put_s(put_u(b, n), " frames, ");
            p = put_s(put_u(p, n ? s.pf - f0 - n : 0u), " skipped, ");
            put_s(put_u(p, udiv(m0 - t0, 1000u)), " s");
            hud(a, b, 1);
            t_hud = m0;
        }
        if (!nd_ready(&s, r, r + BAND, m0)) {
            const uint32_t t = api->ticks_ms();
            api->sleep_ms(1);
            slept += 2u * (api->ticks_ms() - t) - 1u;   /* half ms: a sleep begins in the middle of a tick, on average */
            continue;
        }
        if (s.fresh) {
            cache_inv_dma(src.y_base, h * src.pitch);
            s.fresh = 0u;
        }
        const uint32_t rows = h - r < BAND ? h - r : BAND;
        uint32_t *const uv = band + BAND * pitch / 4u;
        for (uint32_t i = 0; i < rows; i++) nd_copy(band + i * pitch / 4u, (const uint32_t *)(src.y_base + (r + i) * src.pitch), w);
        for (uint32_t i = 0; i < rows / 2u; i++) nd_copy(uv + i * pitch / 4u, (const uint32_t *)(src.uv_base + (r / 2u + i) * src.pitch), w);
        m0 = api->ticks_ms(); v = *vsync; m1 = api->ticks_ms();
        nd_poll(&s, m0, v, m1);
        if (!nd_intact(&s, r, m1) || !*alloced) { s.redo++; continue; }
        if (!n && !r) f0 = epoch_f = s.pf;
        for (uint32_t i = 0; i < rows; i += 2u) {
            const uint32_t *const y0 = band + i * pitch / 4u, *const y1 = y0 + pitch / 4u, *const c = uv + i * pitch / 8u;
            if (lighten) {
                uint32_t *const d = pic + (r + i) * pitch / 4u;
                nd_max_uv(d, pic + (h + (r + i) / 2u) * pitch / 4u, y0, c, w);
                nd_max(d + pitch / 4u, y1, w);
            } else {
                uint32_t *const d = sums + (r + i) * pitch / 2u;
                nd_add(d, y0, w);
                nd_add(d + pitch / 2u, y1, w);
                nd_add(sums + (h + (r + i) / 2u) * pitch / 2u, c, w);
            }
        }
        done = r += rows;
        if (r < h) continue;

        /* a whole frame is in */
        r = done = 0u;
        n++; epoch_n++;
        weight += 256u;
        const uint32_t now = api->ticks_ms(), busy = now - t_pass - slept / 2u;
        if (n > 1u) busy_sum += busy;            /* the first one waits for a VSYNC */
        if (n > 1u && busy > busy_max) busy_max = busy;
        if (n == frames_max) { why = "frames"; break; }
        if (!lighten && weight == 65536u) {      /* full. The frames so far keep their share of the time */
            nd_halve(sums, pic_len / 2u);
            weight >>= 1;
            step = udiv(2u * (s.pf - epoch_f) + epoch_n / 2u, epoch_n - 1u);
            epoch_f = s.pf + step;
            epoch_n = 0u;
        }
        nd_next(&s, step, busy);
        uint32_t hd1, vd1;                       /* the display's phase lock moves vd by 2 lines all the time */
        if (sg_timing(&hd1, &vd1) && (hd1 != hd || vd1 > vd + 4u || vd > vd1 + 4u)) nd_rate(&s, hd = hd1, vd = vd1, 2u, h, udiv32);
        if (!slept) api->sleep_ms(1);            /* the launcher's task has our priority */
        t_pass = api->ticks_ms();
        slept = 0u;
    }
    const uint32_t t1 = api->ticks_ms(), of = n ? s.f - f0 + 1u : 0u;
    api->printf("[LIVEND] end: %s\n", why);
    if (n) {
        if (get_gui_mode() == 3u) hud("LIVE ND", "Saving...", 1);
        const int ok = save();
        if (ok) put_s(put_u(put_s(put_s(status, path + 15), "  frames "), n), "");
        char line[224], *p = put_s(line, ok ? "[LIVEND] SAVED " : "[LIVEND] NOT SAVED ");
        p = put_s(put_s(put_s(p, path), " "), way());
        p = put_u(put_s(p, " f="), n); p = put_u(put_s(p, " of="), of);
        p = put_u(put_s(p, " ms="), t1 - t0);
        p = put_u(put_s(p, " pass="), n > 1u ? udiv(busy_sum, n - 1u) : 0u); p = put_u(put_s(p, "/"), busy_max);
        p = put_u(put_s(p, " split="), s.splits); p = put_u(put_s(p, " redo="), s.redo); p = put_u(put_s(p, " rst="), s.rst);
        p = put_u(put_s(p, " save_ms="), api->ticks_ms() - t1);
        put_s(put_s(put_s(p, " stop="), why), "\r\n");
        log_line(line);
    } else {
        put_s(status, "Nothing saved: no frame yet");
    }
    api->free(mem);
    pool_info(&free1, &big);
    api->printf("[LIVEND] pool free %u -> %u\n", free0, free1);
    while (api->key_is_down(KPHB_KEY_RAW) && !api->stop_requested()) api->sleep_ms(20);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    static char buf[256];
    api = a;
    if (!KPHB_HAS(api, stop_requested) || !(fb = api->alloc(W * H * 4u))) return;
    for (uint32_t i = 0; i < W * H; i++) fb[i] = 0u;
    api->dcache_clean(fb, W * H * 4u);
    read_file("C:\\KPHB\\LIVEND.INI", buf, sizeof(buf));
    lighten = (uint32_t)ini(buf, "lighten", 0, 1, 0);
    frames_max = (uint32_t)ini(buf, "frames", 2, 256, 0);
    tiff = (uint32_t)ini(buf, "tiff", 0, 1, 0);
    const uint32_t live = (uint32_t)lv_session_live();   /* then only the next live view has the big frames */
    const int armed = lv3k_arm(6u) && redirect_3k_sync(758u, 6348u);   /* 14.99 frames/s, the firmware's own sensor timing */
    api->printf("[LIVEND] started %s frames=%u tiff=%u armed=%u live=%u\n", way(), frames_max, tiff, (uint32_t)armed, live);
    uint32_t raw_was = 1u, t_hud = 0u;
    while (!api->stop_requested()) {
        const uint32_t raw = api->key_is_down(KPHB_KEY_RAW), now = api->ticks_ms();
        const int green = green_tap();
        if (get_gui_mode() != 3u) {
            g_cap_lva = 0u;              /* the firmware sets the limit again at the next entry */
            osd0_hold(fb, &mine);        /* takes our box off the screen */
            raw_was = raw;
            api->sleep_ms(50);
            continue;
        }
        lv_cap_set();                    /* one exposure per frame at most, so dim light does not lower the rate */
        if (green) {
            lighten ^= 1u;
            status[0] = 0;
            api->printf("[LIVEND] %s\n", way());
        }
        if (raw && !raw_was) {
            if (sensor_mode_now() == 0x24u) expose();
            else api->printf("[LIVEND] refused: sensor mode %u\n", sensor_mode_now());
            t_hud = 0u;
        }
        raw_was = raw;
        if (green || now - t_hud > 500u) {
            char line[60];
            put_s(put_s(put_s(line, "LIVE ND "), way()), "   RAW starts   GREEN changes");
            hud(line, sensor_mode_now() == 0x24u ? status : HINT, 0);
            t_hud = now;
        }
        api->sleep_ms(20);
    }
    osd0_release(fb);
    lv_cap_restore();
    lv3k_disarm();
    for (uint32_t i = 0; i < 40u && g_lvbm_restore_pending; i++) {   /* the buffer size goes back once live view has ended */
        api->sleep_ms(50);
        lvbm_restore_if_idle();
    }
    api->free(fb);
    api->printf("[LIVEND] stopped\n");
}
