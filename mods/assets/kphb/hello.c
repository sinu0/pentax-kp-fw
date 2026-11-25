/*
 * Stage 6 hello homebrew app (C:\KPHB\AUTOEXEC.BIN).
 *
 * Runs as an independent uITRON task launched by the KPHB loader.
 * Waits for LCD OSD1 to start, allocates its own 720x480 RGBA8888 framebuffer,
 * draws a coloured box + banner, writes C:\KPHB\HELLO.TXT, reacts to OK key,
 * restores the stock GUI framebuffer, frees memory, and exits via ext_tsk().
 */
#include <stdint.h>
#include "kphb_api.h"

static uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static void fill_rect(uint32_t *fb, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t col) {
    for (uint32_t y = y0; y < y0 + h && y < KPHB_LCD_H; y++) {
        uint32_t *row = fb + y * KPHB_LCD_W;
        for (uint32_t x = x0; x < x0 + w && x < KPHB_LCD_W; x++) {
            row[x] = col;
        }
    }
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *api) {
    api->printf("[HELLO] task started at %u ms\n", api->ticks_ms());

    /* Wait until the stock GUI brings up and unblanks LCD output + OSD1 */
    uint32_t orig_fb = 0, orig_w = 0, orig_h = 0, orig_pitch = 0;
    for (uint32_t i = 0; i < 200; i++) {
        uint32_t out_trg = *(volatile uint32_t *)0x200C5100u;
        uint32_t out_fdo = *(volatile uint32_t *)0x200C5410u;
        orig_fb = api->osd_get_fb(&orig_w, &orig_h, &orig_pitch);
        if ((out_trg & 3u) == 3u && (out_fdo & 1u) == 0u &&
            orig_fb != 0u && orig_w == KPHB_LCD_W && orig_h == KPHB_LCD_H) {
            break;
        }
        api->sleep_ms(20);
    }

    uint32_t fb_bytes = KPHB_LCD_W * KPHB_LCD_H * 4u;
    uint32_t *fb = (uint32_t *)api->alloc(fb_bytes);
    if (!fb) {
        api->printf("[HELLO] alloc failed\n");
        api->exit_task();
        return;
    }

    /* Draw background, yellow border, and RGB test stripes */
    fill_rect(fb, 0, 0, KPHB_LCD_W, KPHB_LCD_H, rgba(16, 24, 56, 255));
    fill_rect(fb, 20, 20, KPHB_LCD_W - 40, 12, rgba(255, 220, 0, 255));
    fill_rect(fb, 20, KPHB_LCD_H - 32, KPHB_LCD_W - 40, 12, rgba(255, 220, 0, 255));
    fill_rect(fb, 20, 20, 12, KPHB_LCD_H - 40, rgba(255, 220, 0, 255));
    fill_rect(fb, KPHB_LCD_W - 32, 20, 12, KPHB_LCD_H - 40, rgba(255, 220, 0, 255));

    fill_rect(fb, 80, 120, 160, 160, rgba(220, 40, 40, 255));
    fill_rect(fb, 280, 120, 160, 160, rgba(40, 200, 70, 255));
    fill_rect(fb, 480, 120, 160, 160, rgba(40, 120, 240, 255));

    api->dcache_clean(fb, fb_bytes);
    api->osd_set_fb((uint32_t)fb, KPHB_LCD_W, KPHB_LCD_H, KPHB_LCD_PITCH);
    api->printf("[HELLO] drew OSD1 fb=0x%08x (saved 0x%08x) at %u ms\n",
                (uint32_t)fb, orig_fb, api->ticks_ms());

    /* Write marker file C:\KPHB\HELLO.TXT */
    uint32_t h = 0;
    api->file_delete("C:\\KPHB\\HELLO.TXT");
    if (api->file_open("C:\\KPHB\\HELLO.TXT", KPHB_O_CREATE, &h)) {
        const char msg[] = "KPHB_HELLO_OK\r\n";
        api->file_write(h, msg, sizeof(msg) - 1u);
        api->file_close(h);
    }

    /* Wait for OK key (or 1500 ms max in automated runs), keeping OSD1 active */
    uint32_t start = api->ticks_ms();
    uint32_t exited_by_key = 0;
    while (api->ticks_ms() - start < 1500u) {
        api->osd_set_fb((uint32_t)fb, KPHB_LCD_W, KPHB_LCD_H, KPHB_LCD_PITCH);
        if (api->key_is_down(KPHB_KEY_OK)) {
            exited_by_key = 1;
            break;
        }
        api->sleep_ms(20);
    }

    api->printf("[HELLO] exiting (by_key=%u) at %u ms, restoring fb=0x%08x\n",
                exited_by_key, api->ticks_ms(), orig_fb);
    if (orig_fb) {
        api->osd_set_fb(orig_fb, orig_w, orig_h, orig_pitch);
    }
    api->free(fb);
    api->exit_task();
}
