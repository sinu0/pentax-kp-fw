/*
 * CC accelerometer (electronic level): an MMA8452Q at I2C 0x1C, faked above the bus (port of emu/soc/stubs/level.py).
 * ElectronicLevelService's register read, burst read and write answer over one register file: WHO_AM_I 0x2A,
 * STATUS 0x0F, OUT_X/Y/Z from the gravity knob, written registers read back, reads auto-increment.
 * Knob: QOM /machine level, "X,Y,Z" milli-g in the sensor's axes, read at every sample (default: camera level,
 * landscape, 1 g down; the sensor sits at 45 degrees in X/Y).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"
#include <math.h>
#include "qapi/error.h"
#include "qapi/visitor.h"

#define READ 0x400B654C        /* (this, reg, u8 *out) -> 1 ok */
#define READ_BURST 0x400B7150  /* (this, reg, u8 *buf, n) -> 1 ok */
#define WRITE 0x400B6350       /* (this, reg, value) -> 1 ok */
#define WHO_AM_I 0x0D
#define STATUS 0x00
#define OUT_X 0x01
#define ADC_READ 0x40041FF8    /* (adc, channel, bits) -> code: ThermistorAdService's one A/D conversion */
#define DPU_MUX 0x4002D778     /* (dpu, mux): the DPU's input mux for channel 3 */

static uint8_t regs[0x40];      /* PULSE_SRC (0x22) stays 0: no tap event */
static int level[3] = { -707, -707, 0 };

static char *level_get(Object *obj, Error **errp)
{
    return g_strdup_printf("%d,%d,%d", level[0], level[1], level[2]);
}

static void level_set(Object *obj, const char *value, Error **errp)
{
    int v[3];

    if (sscanf(value, "%d,%d,%d", &v[0], &v[1], &v[2]) != 3) {
        error_setg(errp, "level: want X,Y,Z in milli-g, got '%s'", value);
        return;
    }
    memcpy(level, v, sizeof(level));
}

static void read_regs(ARMCPU *cpu, unsigned n)
{
    unsigned reg = kp_arg(cpu, 1) & 0x3F;
    uint8_t r[0x40 + 255] = { 0 };

    memcpy(r, regs, sizeof(regs));
    r[WHO_AM_I] = 0x2A;
    r[STATUS] = 0x0F;   /* ZYXDR: new X, Y, Z */
    for (int i = 0; i < 3; i++) {
        int counts = MAX(-2048, MIN(2047, (int)lround(level[i] * 1024 / 1000.0)));   /* +-2 g: 1024 counts per g */
        uint16_t v = (uint16_t)(counts << 4);                                           /* 12 bits, left-justified */

        r[OUT_X + 2 * i] = v >> 8;
        r[OUT_X + 2 * i + 1] = v;
    }
    kp_write(cpu, kp_arg(cpu, 2), r + reg, MIN(n, 255));
}

static bool acc_read(ARMCPU *cpu, void *opaque)
{
    read_regs(cpu, 1);
    return kp_return(cpu, 1);
}

static bool acc_read_burst(ARMCPU *cpu, void *opaque)
{
    read_regs(cpu, kp_arg(cpu, 3));
    return kp_return(cpu, 1);
}

static bool acc_write(ARMCPU *cpu, void *opaque)
{
    regs[kp_arg(cpu, 1) & 0x3F] = kp_arg(cpu, 2);
    return kp_return(cpu, 1);
}

/* Thermistors (docs/temperature.md): the CC converts channels 0x12 and 2 (formula A, ids 0 and 1), 4 (C, id 4) and 3
 * (B with DPU mux 0/1, ids 2 and 3; A with mux 2, id 5). Every conversion returns the code of the temp-c knob, the
 * inverse of the DC's formulas (studio/server/src/temp.rs `ad_to_c`), and the CC copies them to shared RAM 0x41301288. */
static double temp_c = 25;
static unsigned dpu_mux;

static double temp_code(unsigned channel)
{
    double k = temp_c + 273.15, r;

    if (channel == 4) {                 /* C */
        r = exp(4250 / k - 14.254);
        return 1024 * r / (0.2 + r);
    }
    if (channel == 3 && dpu_mux != 2) { /* B: rises with the code */
        return 768 / (exp(4034 / k - 13.53) + 0.06912 + 0.75);
    }
    r = exp(4100 / k - 13.751);         /* A */
    return 1024 * r / (0.44118 + r);
}

static bool adc_read(ARMCPU *cpu, void *opaque)
{
    unsigned ch = kp_arg(cpu, 1);

    if (ch != 0x12 && ch != 2 && ch != 3 && ch != 4) {
        return false;   /* not a thermistor (0x14, battery detect, ...): the firmware's own conversion runs, as before */
    }
    return kp_return(cpu, MAX(1, MIN(1023, (int)lround(temp_code(ch)))));
}

static bool mux_tap(ARMCPU *cpu, void *opaque)
{
    dpu_mux = kp_arg(cpu, 1) & 3;
    return false;
}

static void temp_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    visit_type_number(v, name, &temp_c, errp);
}

static void temp_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    double c;

    if (!visit_type_number(v, name, &c, errp)) {
        return;
    }
    if (!(c >= -40 && c <= 125)) {   /* the thermistor range; also NaN and -273.15 (division by zero in temp_code) */
        error_setg(errp, "temp-c %g outside -40..125", c);
        return;
    }
    temp_c = c;
}

void kp_stub_level_init(void)
{
    object_property_add(qdev_get_machine(), "temp-c", "number", temp_get, temp_set, NULL, NULL);
    kp_hook(ADC_READ, KP_CC, adc_read, NULL);
    kp_hook(DPU_MUX, KP_CC, mux_tap, NULL);
    object_property_add_str(qdev_get_machine(), "level", level_get, level_set);
    kp_hook(READ, KP_CC, acc_read, NULL);
    kp_hook(READ_BURST, KP_CC, acc_read_burst, NULL);
    kp_hook(WRITE, KP_CC, acc_write, NULL);
}
