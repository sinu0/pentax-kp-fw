/*
 * "USB connect" (launcher app): starts the stock USB PTP session on the running camera, so the PC reaches it over
 * the cable (./kp usb ...) while the camera keeps working. It hands the test agent (AGENT.KPHB, resident) the command
 * `usbstart` through C:\KPHB\AGENT.IN; the agent runs ExtComApp's session loop on a task of its own (agent.c).
 * The result is in C:\KPHB\AGENT.OUT. (A cable plugged into the running camera alone does nothing: the firmware
 * only starts USB at power-on, StartupMode USB, and then switches the camera app off.)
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
        api->printf("[USB] asked the agent for usbstart\n");
    }
    api->sleep_ms(300);
    api->exit_task();
}
