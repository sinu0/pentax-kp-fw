/*
 * "USB connect" (launcher app): tells the running camera that a USB cable was plugged in, so the PC can reach it
 * over PTP without a cold boot. It sets the cable switch sw_usb (id 0x1a) through the firmware's own key emulation
 * (0x40a57538, as the debug shell's SW_usb); the scheduler then builds its USB order. With MODS.INI usb_normal=1
 * that is the stock MSC/PTP path (Setup menu) instead of the AUTO_TEST "PC DEBUG" one. Run it again to release
 * the switch. State in C:\KPHB\USB.ON, results appended to C:\KPHB\USB.LOG. Not verified on the KP yet.
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_KEY_EMULATE 0x40A57538u   /* (key, state): 0x82 = rejected */
#define SW_USB 0x1Au
#define ON_PATH "C:\\KPHB\\USB.ON"
#define LOG_PATH "C:\\KPHB\\USB.LOG"

static void log_line(const kphb_api_t *api, const char *s, uint32_t n) {
    uint32_t h = 0;
    if (!api->file_open(LOG_PATH, KPHB_O_APPEND, &h) && !api->file_open(LOG_PATH, KPHB_O_CREATE, &h)) return;
    api->file_write(h, s, n);
    api->file_close(h);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *api) {
    uint32_t h = 0;
    int on = api->file_open(ON_PATH, KPHB_O_RDONLY, &h);
    if (on) {
        api->file_close(h);
        api->file_delete(ON_PATH);
    } else if (api->file_open(ON_PATH, KPHB_O_CREATE, &h)) {
        api->file_close(h);
    }
    int rc = ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)(SW_USB, on ? 0u : 1u);
    api->printf("[USB] sw_usb=%d rc=%d\n", on ? 0 : 1, rc);
    char line[] = "sw_usb=1 rc=0\r\n";
    line[7] = on ? '0' : '1';
    line[12] = rc ? 'E' : '0';   /* E: the key emulation rejected it */
    log_line(api, line, sizeof(line) - 1u);
    api->sleep_ms(300);
    api->exit_task();
}
