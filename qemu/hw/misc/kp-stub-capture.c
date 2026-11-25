/*
 * Photo capture (part of emu/soc/stubs/capture.py): for now only what the boot needs.
 * No AE sensor: AeSensorControl::Initialize clears "valid" (+0xc) for board version 0 only;
 * here it is cleared for every board, so the control skips the RGB metering sensor.
 * The rest of capture.py (release permission, sensor link, read-out, development) is milestone Q4.
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define AE_SENSOR_VALID_LOG 0x40936778  /* in AeSensorControl::Initialize, r4 = this */

static bool no_ae_sensor(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, cpu->env.regs[4] + 0xC, 0);
    return false;
}

void kp_stub_capture_init(void)
{
    kp_hook(AE_SENSOR_VALID_LOG, KP_DC, no_ae_sensor, NULL);
}
