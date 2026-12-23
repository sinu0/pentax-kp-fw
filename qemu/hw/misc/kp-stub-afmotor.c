/*
 * The AF motor and the lens it drives (docs/af-loop-model.md, 2): the firmware's own AfMotor code runs; the hooks only
 * observe its PWM commands (direction and duty) and answer with encoder pulses: lens position +-1, reload timer 2
 * counts (event mode, kp-timer32.c), EXIU pin 16 latches the edge. The lens "sees" a subject at `target` (pulses);
 * the sensor model (kp-stub-afsensor.c) turns target - pos into a pair of line images.
 * In live view the DC's FocusService drives the same motor (docs/af-loop-model.md, 4): its PWM call FUN_409198e0 gives
 * direction and duty, and the pulses also count on up/down counter ch 3 (0x2c014060, GIC 95), which the DC reads as
 * the lens position and whose compare match ends a drive (the CC's brake phase reads it too). The contrast-AF
 * statistics (kp-stub-liveview.c) blur with |target - pos|, so both AF systems focus on the same subject.
 * QOM, /machine/kp-af: target (pulses, writable), pos (read only), rmax (pulses/s at full duty, writable),
 * depth (pulses of defocus that halve the contrast-AF values, writable), range (end stops at 100000 +- range,
 * writable; [G] 4000, the lens travel is not known), target-speed (pulses/s, signed: the subject moves, `target` follows
 * every 1 ms of guest time; 0 stops it), backlash (pulses of play between motor and lens, writable; 40 = the CC's own
 * reversal term for lens=kaf), trace (1: log every PWM call), poke (write only: addr << 32 | word into guest memory).
 * A DC drive has inertia (TAU_NS): its speed loop gets one speed sample per pulse and is unstable on a motor without it.
 * `pos` is the lens (the focus the sensors see); the pulses (encoder, timer 2, UDC) count the motor.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/timer.h"
#include "qom/object.h"
#include "kp-hook.h"
#include "kp-regs.h"
#include "system/reset.h"
#include "qapi/visitor.h"
#include "system/address-spaces.h"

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
#define FS_PWM 0x409198E0     /* DC FocusService (this): PWM at this+0xf4 % (sign: forward/reverse), this+0xb9 direction */
#define FS_COAST 0x40919A14   /* DC (this): both channels off */
#define DC_PWM_MODE 0x40444528 /* DC PwmDriver (ch, mode): 1 PWM, 0 off, 2/3 held */
#define EXIU_PIN 16
#define IRQ_EXIU16 188
#define GICD_ITARGETSR 0xF8101800  /* GIC distributor (PERIPHBASE 0xF8100000 + 0x1000) + 0x800: one byte per interrupt */
#define UDC_BASE 0x2C014060   /* up/down counter ch 3: UDCR +0, RCR +4, CSR +0xc, CCR +0x14 (from the DC driver) */
#define UDC_IRQ 95
#define CSTR 0x80              /* CSR: count enable, compare / under-overflow interrupt enable, flags, last direction */
#define CITE 0x40
#define UDIE 0x20
#define CMPF 0x10
#define OVFF 0x08
#define UDFF 0x04
#define UDCC 0x08              /* CCR: written 0, clears the count (Fujitsu UDC, [G] from the call order in FUN_40919b60) */
#define CTUT 0x40              /* CCR: written 1, loads RCR into the count, reads 0 (the CC's FUN_4003dc7c after RCR = +-2N) */
#define ORIGIN 100000          /* pos and target start here (unsigned QOM ints); the end stops are ORIGIN +- range */

KpAf kp_af = { .pos = ORIGIN, .target = ORIGIN, .rmax = 3000, .depth = 300, .range = 4000 };
/* Which way the lens moves for each half-bridge is the model's convention (calibrated with the sensor model's sign: the
 * firmware drives half-bridge B when the defocus is positive, so B must move the lens toward the subject, +1). */
#define DIR_A (-1)
#define DIR_B 1
static int dir;                /* DIR_A, DIR_B or 0 stopped */
static double duty;
static QEMUTimer *pulse_timer;
/* DC drives: the motor reaches the speed duty x rmax with this time constant. [G] 5 ms, from the firmware's own brake:
 * FUN_4091b484 reverses at full power for 2 ms + 0.75 us per pulse/s, or 0.7 ms from the ~800 pulses/s of the last
 * pulses; with rmax 3000 that stops a motor of 3 .. 9 ms. */
#define TAU_NS 5e6
static double speed, travel;   /* DC drives at motion_ns: pulses/s (signed), motor travel since the last pulse */
static int64_t motion_ns;
static uint32_t trace, t_on, t_off, t_lr;   /* t_*: the last PWM call, for the trace */
static uint32_t dc_ch[2];      /* the DC FocusService's two PWM channel drivers, once it drove */
static bool dc_drive;          /* the last drive came from the DC (live view), not the CC's AfMotor */
static KpRegs udc_regs;
static uint32_t udcr, rcr, csr, ccr;
static int32_t target_speed;   /* pulses/s: a moving subject in guest time (AF-C tests), exact under -icount */
static QEMUTimer *subject_timer;
static int64_t subject_ns;
static double subject_frac;
static uint32_t backlash = 40; /* pulses of play, see pulse_cb */
static int lash = 20;          /* motor - lens, 0 .. backlash: at power-on the play side is not known, so the middle */

static void udc_update(void)
{
    qemu_set_irq(kp_irq(UDC_IRQ), (csr & CMPF && csr & CITE) || (csr & (OVFF | UDFF) && csr & UDIE));
}

/* One encoder pulse on ch 3: CCR.CMS 2 (x2 phase difference, the DC's mode) counts 2 per pulse, [G] 3 counts 4, else 1 */
static void udc_count(int d)
{
    int n = ((ccr >> 10) & 3) == 3 ? 4 : ((ccr >> 10) & 3) == 2 ? 2 : 1;

    if (!(csr & CSTR) || !d) {
        return;
    }
    csr = (csr & ~3) | (d > 0 ? 2 : 1);
    while (n--) {
        csr |= d > 0 ? (udcr == 0xFFFF ? OVFF : 0) : (udcr == 0 ? UDFF : 0);
        udcr = (udcr + d) & 0xFFFF;
        if (udcr == rcr) {
            csr |= CMPF;
            if (trace) {
                kp_log("udc: %lld ns compare %04x csr %02x\n", (long long)kp_now_ns(), udcr, csr);
            }
        }
    }
    udc_update();
}

static uint64_t udc_read(void *o, hwaddr off)
{
    return off == 0 ? udcr : off == 4 ? rcr : off == 0xC ? csr : ccr;
}

static void udc_write(void *o, hwaddr off, uint64_t v)
{
    if (trace) {
        kp_log("udc: %lld ns write +%x %08x count %04x cpu %d\n", (long long)kp_now_ns(), (int)off, (uint32_t)v, udcr,
               current_cpu ? current_cpu->cpu_index : -1);
    }
    if (off == 0) {
        udcr = v & 0xFFFF;
    } else if (off == 4) {
        rcr = v & 0xFFFF;
    } else if (off == 0xC) {
        csr = (v & ~(CMPF | OVFF | UDFF | 3)) | (csr & v & (CMPF | OVFF | UDFF)) | (csr & 3);   /* flags clear by 0 */
    } else {
        if (!(v & UDCC)) {
            udcr = 0;
        }
        if (v & CTUT) {
            udcr = rcr;
        }
        ccr = (v | UDCC) & ~CTUT;
    }
    udc_update();
}

static const KpReg udc_table[] = {
    { 0x0, "UDCR", .read = udc_read, .write = udc_write },
    { 0x4, "RCR", .read = udc_read, .write = udc_write },
    { 0xC, "CSR", .read = udc_read, .write = udc_write },
    { 0x14, "CCR", .read = udc_read, .write = udc_write },
};

/* Advance the motor to now at the power set until now (first-order lag). */
static void motion(void)
{
    int64_t now = kp_now_ns();
    double dt = now - motion_ns, end = dir * duty * kp_af.rmax, lag = (speed - end) * exp(-dt / TAU_NS);

    travel += (end * dt + (speed - end - lag) * TAU_NS) / 1e9;
    speed = end + lag;
    motion_ns = now;
}

/* DC drive: wake at the next pulse at the present speed, at least every 100 us while the speed changes. */
static void dc_arm(void)
{
    double left = speed < 0 ? 1 + travel : 1 - travel;

    if (!(dir && duty > 0) && fabs(speed) * TAU_NS / 1e9 < left) {
        timer_del(pulse_timer);   /* coasts to a stop before the next pulse */
        return;
    }
    timer_mod(pulse_timer, kp_now_ns() + (int64_t)MAX(1000, MIN(100000, left * 1e9 / MAX(fabs(speed), 1))));
}

static void arm(void)
{
    static int armed_dir;
    int64_t ns = dir && duty > 0 ? (int64_t)(1e9 / (duty * kp_af.rmax)) : 0;

    if (dc_drive) {
        dc_arm();
        return;
    }
    /* A pulse already due sooner stays while the direction holds: the CC's moving-object drive (AF.C) restarts the PWM
     * every ~0.6 ms; re-arming at each call never let a pulse out. shortcut: no inertia in the CC's drives, its brake is
     * not modelled either; add both together when a CC speed loop needs them. */
    if (ns && dir == armed_dir) {
        timer_mod_anticipate(pulse_timer, kp_now_ns() + ns);
    } else if (ns) {
        timer_mod(pulse_timer, kp_now_ns() + ns);
    } else {
        timer_del(pulse_timer);
    }
    armed_dir = dir;
}

static void pulse_cb(void *opaque)
{
    /* Play between the motor (its encoder makes the pulses) and the focus group: after a reversal the first `backlash`
     * pulses only take up the play, pos stays. lash = motor - lens position, 0 .. backlash (backlash: in contact on the +
     * side). The CC adds its own estimate to every reversal drive (decision 1, AfPulse+0xf8: 40 with lens=kaf). */
    int moved, step = dir;

    if (dc_drive) {
        motion();
        if (fabs(travel) < 1) {
            arm();
            return;
        }
        step = travel < 0 ? -1 : 1;
        travel -= step;
    }
    lash = MIN(lash, (int)backlash);   /* backlash lowered over QOM: lash past it would freeze */
    moved = lash + step < 0 || lash + step > (int)backlash ? step : 0;

    if (kp_af.pos + moved < ORIGIN - kp_af.range || kp_af.pos + moved > ORIGIN + kp_af.range) {
        speed = travel = 0;
        arm();   /* the end stop: the motor stalls, no pulse */
        return;
    }
    kp_af.pos += moved;
    lash += step - moved;
    /* B (+1) counts down: the CC loads +2N for a B drive and takes |count| / 2 as the pulses left (FUN_4006e4a4) */
    udc_count(-step);
    kp_timer32_count(1);
    qemu_irq_pulse(kp_ext_irq(EXIU_PIN));
    arm();
}

static void drive(int d, double dty, const char *what)
{
    if (trace) {
        kp_log("af: %lld ns %s dir %d duty %.2f pos %u on %u off %u lr %08x\n", (long long)kp_now_ns(), what, d, dty, kp_af.pos, t_on, t_off, t_lr);
    }
    if (dc_drive) {
        motion();
    }
    dir = d;
    duty = dty;
    arm();
}

static bool pwm_start(ARMCPU *cpu, void *opaque)
{
    double on = kp_arg(cpu, 2), off = kp_arg(cpu, 3);

    t_on = on, t_off = off, t_lr = cpu->env.regs[14];
    dc_drive = false;
    drive(kp_arg(cpu, 1) ? DIR_B : DIR_A, on / (on + off), "start");
    return false;
}

static bool pwm_ch(ARMCPU *cpu, void *opaque)
{
    double on = kp_arg(cpu, 1), off = kp_arg(cpu, 2);

    t_on = on, t_off = off, t_lr = cpu->env.regs[14];
    dc_drive = false;
    drive(opaque ? DIR_B : DIR_A, on / (on + off), "pwm");
    return false;
}

static bool full(ARMCPU *cpu, void *opaque)
{
    t_on = t_off = 0, t_lr = cpu->env.regs[14];
    dc_drive = false;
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

/* The DC's drive: this+0xf4 is the power in % (negative: reverse, the brake), this+0xb9 the direction (1: UDC counts
 * up, half-bridge A). The firmware's own speed loop sets the power; the lens moves at duty x rmax like the CC's drive.
 * Live view routes GIC 95, 130, 133 and 188 to the DC (ITARGETSR 1, FUN_40343270 after the AF access request); outside
 * it they stay with the CC (2), so a DC drive there (ContrastAfService::MicromotionFocus from the viewfinder,
 * tests/test_qemu_focstack.py) sets 30 % once, gets none of its interrupts (the CC gets its 50 us speed-loop timer) and
 * stops on its 1.5 s timeout (docs/af-loop-model.md 4.5). */
static bool fs_pwm(ARMCPU *cpu, void *opaque)
{
    uint32_t t = kp_arg(cpu, 0);
    int pct = kp_r32(cpu, t + 0xF4);
    uint8_t up, tg;

    kp_read(cpu, t + 0xB9, &up, 1);
    kp_read(cpu, GICD_ITARGETSR + IRQ_EXIU16, &tg, 1);
    if (!(tg & 1)) {
        return false;   /* shortcut: [G] the DC's drive moves the lens only while the motor's interrupts go to the DC */
    }
    dc_ch[0] = kp_r32(cpu, t + 0x6C);
    dc_ch[1] = kp_r32(cpu, t + 0x70);
    t_on = pct, t_off = up, t_lr = cpu->env.regs[14];
    if (!dc_drive) {
        dc_drive = true;
        speed = travel = 0;
        motion_ns = kp_now_ns();
        dir = 0;   /* whatever the CC's drive left */
    }
    drive(pct ? (pct > 0) == !!up ? -1 : 1 : 0, MIN(abs(pct), 100) / 100.0, "dc");   /* up = the UDC counts up = A */
    return false;
}

/* The DC's coast (opaque set) or a channel leaving PWM mode stops a DC drive; the DC's idle FocusService coasts on its
 * timer-2 interrupt during the CC's drives too, so those are left alone. */
static bool dc_off(ARMCPU *cpu, void *opaque)
{
    uint32_t ch = kp_arg(cpu, 0);

    if (!dc_drive) {
        return false;
    }
    if (opaque || ((ch == dc_ch[0] || ch == dc_ch[1]) && ch && kp_arg(cpu, 1) != 1)) {
        drive(0, 0, "dc stop");
    }
    return false;
}

static void subject_cb(void *opaque)
{
    int64_t now = kp_now_ns();
    double d = subject_frac + target_speed * (now - subject_ns) / 1e9;

    kp_af.target += (int32_t)d;
    subject_frac = d - (int32_t)d;
    subject_ns = now;
    if (target_speed) {
        timer_mod(subject_timer, now + 1000000);
    }
}

static void speed_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    int32_t x;

    if (visit_type_int32(v, name, &x, errp)) {
        subject_cb(NULL);   /* the old speed up to now, then the new one from now */
        target_speed = x;
        subject_cb(NULL);
    }
}

static void speed_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_int32(v, name, &target_speed, errp);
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
    speed = 0;
    arm();
    udcr = rcr = csr = ccr = 0;
    udc_update();
}

void kp_stub_afmotor_init(void)
{
    Object *obj = object_new("container");

    object_property_add_child(qdev_get_machine(), "kp-af", obj);
    object_property_add_uint32_ptr(obj, "target", &kp_af.target, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "pos", &kp_af.pos, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "rmax", &kp_af.rmax, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "depth", &kp_af.depth, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "range", &kp_af.range, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "trace", &trace, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "backlash", &backlash, OBJ_PROP_FLAG_READWRITE);
    object_property_add(obj, "poke", "uint64", NULL, poke_set, NULL, NULL);
    object_property_add(obj, "target-speed", "int32", speed_get, speed_set, NULL, NULL);
    subject_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, subject_cb, NULL);
    pulse_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pulse_cb, NULL);
    kp_regs_init(&udc_regs, obj, "kp-udc3", NULL, udc_table, ARRAY_SIZE(udc_table), 0x18);
    memory_region_add_subregion_overlap(get_system_memory(), UDC_BASE, &udc_regs.iomem, 1);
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
    kp_hook(FS_PWM, KP_DC, fs_pwm, NULL);
    kp_hook(FS_COAST, KP_DC, dc_off, (void *)1);
    kp_hook(DC_PWM_MODE, KP_DC, dc_off, NULL);
}
