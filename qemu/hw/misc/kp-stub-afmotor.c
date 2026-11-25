/*
 * The AF motor and the lens it drives (docs/af-loop-model.md, 2): the firmware's own AfMotor code runs; the hooks only
 * observe its PWM commands (direction and duty) and answer with encoder pulses: lens position +-1, reload timer 2
 * counts (event mode, kp-timer32.c), EXIU pin 16 latches the edge. The lens "sees" a subject at `target` (pulses);
 * the sensor model (kp-stub-afsensor.c) turns target - pos into a pair of line images.
 * QOM, /machine/kp-af: target (pulses, writable), pos (read only), rmax (pulses/s at full duty, writable),
 * trace (1: log every PWM call), poke (write only: addr << 32 | word into guest memory).
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "kp-hook.h"
#include "kp-regs.h"
#include "system/reset.h"
#include "qapi/visitor.h"

#define PWM_START 0x4005E874   /* FUN_4005e874(drv, dir, on_us, off_us): dir 0 = half-bridge A, else B */
#define PWM_A 0x4005E7B0       /* FUN_4005e7b0(drv, on_us, off_us) */
#define PWM_B 0x4005E744
#define FULL_A 0x4005E498      /* FUN_4005e498(drv): A on */
#define FULL_B 0x4005E46C
#define BRAKE_B 0x4005E570     /* FUN_4005e570(drv, percent) */
#define BRAKE_A 0x4005E608
#define COAST_B 0x4005E81C
#define COAST_A 0x4005E848
#define STOP 0x4006DA98        /* FUN_4006da98(motor, ...): all outputs off */
#define EXIU_PIN 16
#define ORIGIN 100000          /* pos and target start here (unsigned QOM ints) */

KpAf kp_af = { .pos = ORIGIN, .target = ORIGIN, .rmax = 3000 };
/* Which way the lens moves for each half-bridge is the model's convention (calibrated with the sensor model's sign: the
 * firmware drives half-bridge B when the defocus is positive, so B must move the lens toward the subject, +1). */
#define DIR_A (-1)
#define DIR_B 1
static int dir;                /* DIR_A, DIR_B or 0 stopped */
static double duty;
static QEMUTimer *pulse_timer;
static uint32_t trace, t_on, t_off, t_lr;   /* t_*: the last PWM call, for the trace */

static void arm(void)
{
    int64_t ns = dir && duty > 0 ? (int64_t)(1e9 / (duty * kp_af.rmax)) : 0;

    if (ns) {
        timer_mod(pulse_timer, kp_now_ns() + ns);
    } else {
        timer_del(pulse_timer);
    }
}

static void pulse_cb(void *opaque)
{
    kp_af.pos += dir;
    kp_timer32_count(1);
    qemu_irq_pulse(kp_ext_irq(EXIU_PIN));
    arm();
}

static void drive(int d, double dty, const char *what)
{
    if (trace) {
        kp_log("af: %lld ns %s dir %d duty %.2f pos %u on %u off %u lr %08x\n", (long long)kp_now_ns(), what, d, dty, kp_af.pos, t_on, t_off, t_lr);
    }
    dir = d;
    duty = dty;
    arm();
}

static bool pwm_start(ARMCPU *cpu, void *opaque)
{
    double on = kp_arg(cpu, 2), off = kp_arg(cpu, 3);

    t_on = on, t_off = off, t_lr = cpu->env.regs[14];
    drive(kp_arg(cpu, 1) ? DIR_B : DIR_A, on / (on + off), "start");
    return false;
}

static bool pwm_ch(ARMCPU *cpu, void *opaque)
{
    double on = kp_arg(cpu, 1), off = kp_arg(cpu, 2);

    t_on = on, t_off = off, t_lr = cpu->env.regs[14];
    drive(opaque ? DIR_B : DIR_A, on / (on + off), "pwm");
    return false;
}

static bool full(ARMCPU *cpu, void *opaque)
{
    t_on = t_off = 0, t_lr = cpu->env.regs[14];
    drive(opaque ? DIR_B : DIR_A, 1, "full");
    return false;
}

static bool brake(ARMCPU *cpu, void *opaque)
{
    if (trace) {
        kp_log("af: %lld ns brake %s %u\n", (long long)kp_now_ns(), opaque ? "B" : "A", kp_arg(cpu, 1));
    }
    return false;
}

static bool coast(ARMCPU *cpu, void *opaque)
{
    if (trace) {
        kp_log("af: %lld ns coast %s\n", (long long)kp_now_ns(), opaque ? "B" : "A");
    }
    return false;
}

static bool stop(ARMCPU *cpu, void *opaque)
{
    drive(0, 0, "stop");
    return false;
}

/* poke = addr << 32 | word: write a 32-bit guest word at run time (the parameter sweep, docs/af-loop-model.md 8; the image
 * file is never touched, like a MODS.INI patch32). */
static void poke_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint64_t x;

    if (visit_type_uint64(v, name, &x, errp)) {
        kp_w32(ARM_CPU(first_cpu), x >> 32, (uint32_t)x);
    }
}

static void reset(void *opaque)   /* a power cycle: the motor stops, the lens stays where it is */
{
    dir = 0;
    duty = 0;
    arm();
}

void kp_stub_afmotor_init(void)
{
    Object *obj = object_new("container");

    object_property_add_child(qdev_get_machine(), "kp-af", obj);
    object_property_add_uint32_ptr(obj, "target", &kp_af.target, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "pos", &kp_af.pos, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "rmax", &kp_af.rmax, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "trace", &trace, OBJ_PROP_FLAG_READWRITE);
    object_property_add(obj, "poke", "uint64", NULL, poke_set, NULL, NULL);
    pulse_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pulse_cb, NULL);
    qemu_register_reset(reset, NULL);
    kp_hook(PWM_START, KP_CC, pwm_start, NULL);
    kp_hook(PWM_A, KP_CC, pwm_ch, NULL);
    kp_hook(PWM_B, KP_CC, pwm_ch, (void *)1);
    kp_hook(FULL_A, KP_CC, full, NULL);
    kp_hook(FULL_B, KP_CC, full, (void *)1);
    kp_hook(BRAKE_A, KP_CC, brake, NULL);
    kp_hook(BRAKE_B, KP_CC, brake, (void *)1);
    kp_hook(COAST_A, KP_CC, coast, NULL);
    kp_hook(COAST_B, KP_CC, coast, (void *)1);
    kp_hook(STOP, KP_CC, stop, NULL);
}
