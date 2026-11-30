/*
 * The CC's phase-detection AF sensor (M100) faked at its pins (port of emu/soc/stubs/afsensor.py; the
 * protocol notes are there). shortcut: fixed integration time whatever the light, no A/D conversion time.
 *
 * The line data (docs/af-loop-model.md, 3): the firmware's correlation compares two images A and B of n samples.
 * Before a block's contrast check and again before its defocus measurement (WAVE_CHECK, MEASURE) the hook writes a textured pattern into the two images A, B of n samples, B shifted by
 * the defocus the lens model implies at the end of the last integration (ADEND rising), so the firmware's own correlation,
 * defocus conversion and decisions run on it; a subject or lens that moves during the read-out shows in the next one.
 * shift [samples] = (target - pos) [pulses] x gain; the sign and `gain` are the calibration of the model
 * (docs/af-loop-model.md, 6.2), made on operation type 3 blocks; the other types get half (block_shift).
 * QOM /machine/kp-af: shift-gain (1/10000 sample per pulse), shift-force (a fixed shift in 1/16 sample + 100000 for
 * calibration, 0 = off, the same for every block), block (0..84) and block-target (a lens position in pulses like
 * `target`, 0 = off): that one block sees a subject at `block-target`, the others at `target` (AF-C block selection tests).
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "system/reset.h"
#include "kp-hook.h"
#include "kp-ui.h"
#include <math.h>

#define INTEGRATE 0x400A2AB4     /* FUN_400a2ab4(this, mode): starts an integration */
#define ON_INTERRUPT 0x400A20AC  /* AfSensorReadout::OnInterrupt(this, 216) */
#define WAIT_AD_END 0x400A250C   /* AfSensorReadout::WaitAdEnd(this, ch) */
/* FUN_400b56e0(CoreComInstructionService r4, on): sends the DC command 0xa0/0x0f, then sets r4 +0x31 (awaiting the answer),
 * which AfSensor::WaitAfCpControl 0x4009966c polls for up to 1000 ms on TMR6; the CC's IPCU interrupt (FUN_400af680, mailbox 6,
 * FUN_400aeec0 -> FUN_400b574c) clears it when the DC's answer comes. */
#define AFCP_SEND 0x400B5730     /* bl to the send */
#define AFCP_SET 0x400B5738      /* strb r0(1), [r4, #0x31] */
#define PH_OFF 0x400CE010        /* FUN_400cdff4 past its check, just before `PH ON->OFF`: the CC cuts the sensor supply */
/* GPIO PDR offset and bit */
#define SP 0x44, 0x04
#define TINT 0x14, 0x10
#define ADEND 0x00, 0x10
#define INT1_PIN 28              /* EXIU channel 28, GIC 216 */
#define RISE_NS 200000           /* (inferred) integration start -> ADEND high */
#define FALL_NS 800000           /* rising edge taken -> ADEND low */

#define WAVE_CHECK 0x4007AAB8    /* FUN_4007aab8(this, A, B, n): the contrast check of a block's two corrected wave images (zero data stops here) */
#define MEASURE 0x40098898       /* AfPredictor::MeasureDefocus(this, A, B, n): same A, B, n, after the firmware's filters (which flatten the
                                    scene: they need real sensor levels), so the scene goes in again here; its OperateCorrelationAll reads it */
#define BLOCK_MAX 1024           /* the most samples per image that the hook accepts */
#define PATTERN 4096
#define GAIN_DEFAULT 60          /* 1/10000 sample per pulse: 1 sample = about 115 defocus units = 162 pulses, see docs/af-loop-model.md */
#define FORCE_ORIGIN 100000

static uint32_t shift_gain = GAIN_DEFAULT, shift_force, block_target, block_no;
static int16_t pattern[PATTERN + 2 * BLOCK_MAX];   /* the scene: smoothed pseudo-random edges, +-3000 counts on 4000 */

static const uint32_t sio_addrs[] = { 0x4009BBD4, 0x4009BE04, 0x4009C0CC };  /* AfSensorSio and two variants (this, tx, rx, n) */
static QEMUTimer *rise, *fall;
static double shift, block_target_shift;   /* of the last integration: every block of one read-out sees the same moment, as on the sensor */
static uint32_t seq;   /* AfOperationSequence: +0x43 the block in work, +0x28 the AfOperationAccessor, +0xc / +0x2c `this` of the two hooks */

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

/* The scene at position x (samples, fractional): linear interpolation of the pattern. */
static double scene(double x)
{
    double f = floor(x);
    int i = (int)f + BLOCK_MAX;

    return pattern[i] + (pattern[i + 1] - pattern[i]) * (x - f);
}

/*
 * The shift of the block in work. FUN_40095634(seq, block, mode) sets the block's operation type (accessor entry +0xc9),
 * then reads 2n samples for type 3 (STAG: the two line pairs interleaved at half the pitch) and n for the others, and
 * FUN_4008002c converts the shift with M (+0xd2) / 256, halved for type 3 only. So the same defocus is twice the samples
 * in a type 3 block: shift-gain fits type 3 (most blocks), the others get half. Without it block 12, type 5 (mode 9)
 * during a drive, read twice the defocus (+400 pulses: 553 units, first drive planned at 777 pulses).
 */
static double block_shift(ARMCPU *cpu, uint32_t this, bool measure)
{
    uint32_t acc, ent;
    uint8_t block = 0xFF, type = 3;
    double s;

    if (shift_force) {
        return shift;
    }
    if (measure) {   /* AfPredictor+0x24 is its sequence; the wave check (sequence +0xc) runs first and uses the last one */
        seq = kp_r32(cpu, this + 0x24);
    }
    if (!kp_ram(seq) || kp_r32(cpu, seq + (measure ? 0x2C : 0xC)) != this) {
        return shift;
    }
    kp_read(cpu, seq + 0x43, &block, 1);
    acc = kp_r32(cpu, seq + 0x28);
    ent = kp_ram(acc) && block < 0x55 ? kp_r32(cpu, acc + 0x24 + 4 * block) : 0;
    if (kp_ram(ent)) {
        kp_read(cpu, ent + 0xC9, &type, 1);
    }
    s = block_target && block == block_no ? block_target_shift : shift;
    return type == 3 ? s : s / 2;
}

static bool scene_in(ARMCPU *cpu, void *opaque)
{
    uint32_t a = kp_arg(cpu, 1), b = kp_arg(cpu, 2), n = kp_arg(cpu, 3);
    uint16_t line[BLOCK_MAX];
    double s;

    if (n == 0 || n > BLOCK_MAX || a < 0x01000000 || b < 0x01000000) {
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {   /* exactly n samples: the buffers sit in the heap among live objects */
        line[i] = cpu_to_le16((uint16_t)scene(i));
    }
    kp_write(cpu, a, line, 2 * n);
    s = block_shift(cpu, kp_arg(cpu, 0), opaque != NULL);
    for (uint32_t i = 0; i < n; i++) {
        line[i] = cpu_to_le16((uint16_t)scene(i - s));
    }
    kp_write(cpu, b, line, 2 * n);
    return false;
}

static void rise_cb(void *opaque)   /* the integration ends: the scene is taken now, the blocks are read out later */
{
    shift = shift_force ? ((double)shift_force - FORCE_ORIGIN) / 16 : ((double)kp_af.target - kp_af.pos) * shift_gain / 10000;
    block_target_shift = ((double)block_target - kp_af.pos) * shift_gain / 10000;
    edge(true);
}

static void fall_cb(void *opaque) { edge(false); }

static void reset(void *opaque)   /* a power cycle: the sensor starts over with SP low and no integration running */
{
    timer_del(rise);
    timer_del(fall);
    kp_gpio_set_level(SP, false);
}

/* PH ON->OFF powers the sensor down as a reset does; else SP stayed high from the last session and the next
 * PH OFF->ON pull-up check logged `AFSENSOR_SP_PULL_UP_CHECK_ERROR M100 No Connect` (docs/kp-shots.md). */
static bool ph_off(ARMCPU *cpu, void *opaque)
{
    reset(NULL);
    return false;
}

/*
 * On the SoC the set follows the send by a few instructions and the DC answers after 0.3..3 ms, so the answer always finds
 * the flag set. A vCPU the host delays between the two (in the IPCU SEND wait or descheduled, seen at load 25+ with 24 cores)
 * takes the answer first, sets the flag after it and times out (AF_PWM_OFF_ERROR, AfSensor.cpp:360). So the flag is set before
 * the send, and the set after it is skipped when the answer already cleared it: the SoC's order, whatever the host does.
 */
static bool afcp_send(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, cpu->env.regs[4] + 0x31, 1);
    return false;
}

static bool afcp_set(ARMCPU *cpu, void *opaque)
{
    uint8_t awaiting;

    kp_read(cpu, cpu->env.regs[4] + 0x31, &awaiting, 1);
    if (awaiting) {
        return false;
    }
    kp_log("afsensor: the DC's 0xa0/0x0f answer came before the CC set its wait flag (host delay)\n");
    return kp_jump(cpu, AFCP_SET + 4);
}

void kp_stub_afsensor_init(void)
{
    rise = timer_new_ns(QEMU_CLOCK_VIRTUAL, rise_cb, NULL);
    fall = timer_new_ns(QEMU_CLOCK_VIRTUAL, fall_cb, NULL);
    qemu_register_reset(reset, NULL);
    kp_gpio_set_level(SP, false);   /* a connected sensor holds SP low until told otherwise */
    for (int i = 0; i < ARRAY_SIZE(sio_addrs); i++) {
        kp_hook(sio_addrs[i], KP_CC, sio, NULL);
    }
    {   /* smoothed pseudo-random pattern, the same every run */
        uint32_t seed = 12345;
        int16_t raw[sizeof(pattern) / sizeof(pattern[0])];

        for (int i = 0; i < ARRAY_SIZE(raw); i++) {
            seed = seed * 1664525 + 1013904223;
            raw[i] = (seed >> 16) % 6001 - 3000;
        }
        for (int i = 2; i < ARRAY_SIZE(raw) - 2; i++) {
            pattern[i] = 4000 + (raw[i - 2] + 2 * raw[i - 1] + 3 * raw[i] + 2 * raw[i + 1] + raw[i + 2]) / 9;
        }
    }
    {
        Object *af = object_resolve_path_component(qdev_get_machine(), "kp-af");   /* made by kp_stub_afmotor_init, first */

        object_property_add_uint32_ptr(af, "shift-gain", &shift_gain, OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint32_ptr(af, "shift-force", &shift_force, OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint32_ptr(af, "block", &block_no, OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint32_ptr(af, "block-target", &block_target, OBJ_PROP_FLAG_READWRITE);
    }
    kp_hook(WAVE_CHECK, KP_CC, scene_in, NULL);
    kp_hook(MEASURE, KP_CC, scene_in, (void *)1);
    kp_hook(INTEGRATE, KP_CC, integrate, NULL);
    kp_hook(ON_INTERRUPT, KP_CC, on_interrupt, NULL);
    kp_hook(WAIT_AD_END, KP_CC, wait_ad_end, NULL);
    kp_hook(PH_OFF, KP_CC, ph_off, NULL);
    kp_hook(AFCP_SEND, KP_CC, afcp_send, NULL);
    kp_hook(AFCP_SET, KP_CC, afcp_set, NULL);
}
