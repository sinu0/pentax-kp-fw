/*
 * The CC's phase-detection AF sensor (M100) faked at its pins (port of emu/soc/stubs/afsensor.py; the
 * protocol notes are there). shortcut: fixed integration time whatever the light, no A/D conversion time.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "kp-hook.h"
#include "kp-ui.h"

#define INTEGRATE 0x400A2AB4     /* FUN_400a2ab4(this, mode): starts an integration */
#define ON_INTERRUPT 0x400A20AC  /* AfSensorReadout::OnInterrupt(this, 216) */
#define WAIT_AD_END 0x400A250C   /* AfSensorReadout::WaitAdEnd(this, ch) */
/* GPIO PDR offset and bit */
#define SP 0x44, 0x04
#define TINT 0x14, 0x10
#define ADEND 0x00, 0x10
#define INT1_PIN 28              /* EXIU channel 28, GIC 216 */
#define RISE_NS 200000           /* (inferred) integration start -> ADEND high */
#define FALL_NS 800000           /* rising edge taken -> ADEND low */

static const uint32_t sio_addrs[] = { 0x4009BBD4, 0x4009BE04, 0x4009C0CC };  /* AfSensorSio and two variants (this, tx, rx, n) */
static QEMUTimer *rise, *fall;

static void edge(bool level)
{
    kp_gpio_set_level(ADEND, level);
    qemu_irq_pulse(kp_ext_irq(INT1_PIN));
}

static bool sio(ARMCPU *cpu, void *opaque)
{
    uint32_t n = kp_arg(cpu, 3);
    g_autofree uint8_t *data = g_malloc(n);

    kp_read(cpu, kp_arg(cpu, 1), data, n);
    for (uint32_t i = 0; i + 1 < n; i += 2) {   /* register then value, each inverted on the wire */
        uint8_t reg = ~data[i], value = ~data[i + 1] & 1;

        if (reg == 0xFD) {
            kp_gpio_set_level(SP, value);
        } else if (reg == 0xFE) {
            kp_gpio_set_level(TINT, value);
        }
    }
    return false;
}

static bool integrate(ARMCPU *cpu, void *opaque)
{
    timer_mod(rise, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + RISE_NS);
    return false;
}

static bool on_interrupt(ARMCPU *cpu, void *opaque)
{
    if (kp_gpio_get_level(ADEND)) {   /* the falling edge only after the rising one was taken */
        timer_mod(fall, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + FALL_NS);
    }
    return false;
}

static bool wait_ad_end(ARMCPU *cpu, void *opaque)
{
    kp_gpio_set_level(ADEND, kp_arg(cpu, 1) & 1);
    return false;
}

static void rise_cb(void *opaque) { edge(true); }
static void fall_cb(void *opaque) { edge(false); }

void kp_stub_afsensor_init(void)
{
    rise = timer_new_ns(QEMU_CLOCK_VIRTUAL, rise_cb, NULL);
    fall = timer_new_ns(QEMU_CLOCK_VIRTUAL, fall_cb, NULL);
    kp_gpio_set_level(SP, false);   /* a connected sensor holds SP low until told otherwise */
    for (int i = 0; i < ARRAY_SIZE(sio_addrs); i++) {
        kp_hook(sio_addrs[i], KP_CC, sio, NULL);
    }
    kp_hook(INTEGRATE, KP_CC, integrate, NULL);
    kp_hook(ON_INTERRUPT, KP_CC, on_interrupt, NULL);
    kp_hook(WAIT_AD_END, KP_CC, wait_ad_end, NULL);
}
