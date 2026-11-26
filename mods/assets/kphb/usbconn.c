/*
 * "USB connect" (launcher app): toggles / starts the stock USB PTP session (order 0x19, PID 0x017f,
 * with custom KPHB opcodes 0x9F00..0x9F09) on the running camera via AGENT.KPHB.
 * Note: AGENT.KPHB also auto-starts PTP whenever a USB cable is plugged into the running camera;
 * this menu item lets you force-start or restart PTP manually at any time.
 */
#include <stdint.h>
#include "kphb_api.h"

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *api) {
    static const char cmd[] = "id usbconn\r\nusbstart\r\n";
    uint32_t h = 0;
    api->file_delete("C:\\KPHB\\AGENT.IN");
    if (api->file_open("C:\\KPHB\\AGENT.IN", KPHB_O_CREATE, &h)) {
        api->file_write(h, cmd, sizeof(cmd) - 1u);
        api->file_close(h);
        api->printf("[USB] asked the agent for usbstart (PTP order 0x19)\n");
    }
    api->sleep_ms(300);
    api->exit_task();
}
