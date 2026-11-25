/*
 * Mirror and shutter mechanics (port of emu/soc/stubs/mech.py): the position switches follow the firmware's drive
 * sequences. ReleaseDriveService starts three motor sequences and waits on external interrupts from four CodeSwitch
 * inputs (GPIO ports 3, 4, 6, active low); tapping a sequence start toggles those pins and pulses their lines in the
 * expected order and timing.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "kp-hook.h"
#include "kp-ui.h"

enum { MIRROR_UP_SW, MIRROR_DOWN_SW, CHARGE_A, CHARGE_B };
/* CodeSwitch: PDR offset, mask, GIC line of its external interrupt (EXIU pin = line - 172) */
static const struct { uint8_t off, mask; uint16_t line; } sw[] = {
    [MIRROR_UP_SW] = { 0x10, 0x02, 173 }, [MIRROR_DOWN_SW] = { 0x0C, 0x80, 183 },
    [CHARGE_A] = { 0x18, 0x02, 184 }, [CHARGE_B] = { 0x18, 0x04, 185 },
};
typedef struct { int64_t us; uint8_t sw; bool on; } Move;
/* what the mechanism does after a sequence starts */
static const Move mirror_up[] = { { 15500, MIRROR_DOWN_SW, 0 }, { 40500, MIRROR_UP_SW, 1 }, { 70500, MIRROR_UP_SW, 0 }, { 80500, MIRROR_UP_SW, 1 }, { 0 } };
static const Move mirror_down[] = { { 15500, MIRROR_UP_SW, 0 }, { 40500, MIRROR_DOWN_SW, 1 }, { 70500, MIRROR_DOWN_SW, 0 }, { 80500, MIRROR_DOWN_SW, 1 }, { 0 } };
static const Move charge[] = { { 15500, CHARGE_B, 0 }, { 30500, CHARGE_A, 1 }, { 60500, CHARGE_B, 1 }, { 75500, CHARGE_A, 0 }, { 0 } };

typedef struct { QEMUTimer *timer; const Move *move; } Pending;

static void fire(void *opaque)
{
    Pending *p = opaque;
    unsigned s = p->move->sw;

    static const char *const names[] = { "mirror_up", "mirror_down", "charge_a", "charge_b" };

    kp_log("mech: %s %s\n", names[s], p->move->on ? "on" : "off");
    kp_gpio_set_level(sw[s].off, sw[s].mask, !p->move->on);   /* low = on */
    qemu_irq_pulse(kp_ext_irq(sw[s].line - 172 < 20 ? sw[s].line - 172 : sw[s].line - 208 + 20));
    timer_free(p->timer);
    g_free(p);
}

static bool start(ARMCPU *cpu, void *opaque)
{
    for (const Move *m = opaque; m->us; m++) {
        Pending *p = g_new0(Pending, 1);

        p->move = m;
        p->timer = timer_new_us(QEMU_CLOCK_VIRTUAL, fire, p);
        timer_mod(p->timer, qemu_clock_get_us(QEMU_CLOCK_VIRTUAL) + m->us);
    }
    return false;
}

void kp_stub_mech_init(void)
{
    kp_hook(0x40352FDC, KP_DC, start, (void *)mirror_up);
    kp_hook(0x40352A80, KP_DC, start, (void *)mirror_down);
    kp_hook(0x4035360C, KP_DC, start, (void *)charge);
}
