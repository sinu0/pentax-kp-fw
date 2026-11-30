/*
 * Timing points of the AF.S chain (docs/af-loop-model.md, 6.3): taps that log the guest time (virtual ns), the
 * function and its first arguments, one line each, when /machine/kp-af `log` is 1 (the timeline) or 2 (and the per-block debug lines, thousands per
 * second); the env var KP_AF_LOG sets it from the start. Taps only, nothing is changed.
 */
#include "qemu/osdep.h"
#include "qom/object.h"
#include "kp-hook.h"
#include "kp-regs.h"

static uint32_t enabled;
static bool blk_log;   /* KP_AF_BLK set: read once at init, the hook runs at every block */
static uint32_t shift_this;   /* the AfDefocus object of the last shift conversion */

static const struct { uint32_t addr; const char *name; unsigned level; } points[] = {
    { 0x400799D4, "key_seen", 1 },
    { 0x400207B8, "af_task_loop", 1 },
    { 0x40059728, "pass", 1 },
    { 0x40059B84, "pass_b", 1 },
    { 0x40024F98, "cc_tick", 2 },
    { 0x400D2600, "key_scan", 2 },
    { 0x400D33C8, "key_scan_mode", 2 },
    { 0x40026414, "main_app_tick", 2 },
    { 0x40049200, "f49200", 2 },
    { 0x40024ED0, "f24ed0", 2 },
    { 0x4003FA58, "sw_pin", 2 },
    { 0x40047980, "sw_state", 2 },
    { 0x40027DC4, "cc_irq", 2 },
    { 0x4002C758, "dpu_clear_bit", 2 },
    { 0x4002C578, "dpu_set_bit", 2 },
    { 0x4002D60C, "dpu_clear_set", 2 },
    { 0x4005A3CC, "af_start_check", 2 },
    { 0x4005BC20, "af_service", 1 },
    { 0x400CDE40, "cc_service", 1 },
    /* CMainApplication::WaitFlashCom: the flash exchange; while it waits (4.5 ms) only GIC 27 is enabled, no tick */
    { 0x40021B54, "flash_com", 1 },
    { 0x4005F520, "s1_pin", 2 },
    { 0x40020424, "af_command", 1 },       /* (this, command block) */
    { 0x4004B558, "af_reset", 1 },
    { 0x40059D38, "pass_c", 1 },
    { 0x40058F1C, "f58f1c", 2 },
    { 0x40058E18, "decide_ok", 1 },
    { 0x40058758, "f58758", 2 },
    { 0x40057490, "f57490", 2 },
    { 0x400782A8, "block_sel", 2 },
    { 0x40059020, "cycle_setup", 1 },
    { 0x400A2AB4, "integrate", 1 },          /* (this, mode) */
    { 0x400A20AC, "adend_irq", 1 },
    { 0x400A27F8, "readout", 1 },
    { 0x4008F664, "algorithm", 1 },
    { 0x400A22EC, "read_ch", 2 },
    { 0x4008EFC4, "block_op", 2 },
    { 0x4008E354, "e354", 2 },
    { 0x4004F808, "f808", 2 },
    { 0x40095634, "seq_step", 2 },
    { 0x400955B0, "set_sensor_type", 2 },
    { 0x4008633C, "f633c", 2 },
    { 0x4008537C, "set_object_windows", 2 },
    { 0x400764AC, "ppu_read", 2 },
    { 0x40098898, "measure_defocus", 2 },
    { 0x4005838C, "decide_ng", 1 },
    { 0x400582E4, "decision", 1 },          /* FUN_400582e4(af_control, code) */
    { 0x400581A0, "decision_apply", 1 },
    { 0x4006EFCC, "drive_start", 1 },
    { 0x4006EE7C, "set_target", 1 },        /* (motor, pulses, dir, kind) */
    { 0x4005EB38, "timer2_load", 1 },       /* (driver, mode, count) */
    { 0x400684B8, "lens_cmd_drive", 1 },        /* (motor, kind) */
    { 0x4006F9AC, "backlash_drive", 1 },
    { 0x4006DA98, "drive_stop", 1 },
    { 0x4004B744, "app_return", 2 },         /* AfAccessor::AfAppReturnProcess */
    { 0x4005D504, "af_state", 2 },           /* (AfDebug, id) */
    { 0x4006EB80, "motor_irq", 1 },
};

static const struct { uint32_t addr; const char *name; unsigned level; } dc_points[] = {   /* the DC side of the half press */
    { 0x403753FC, "dc_build_switch_info", 1 },
    { 0x406F3584, "dc_do_switch", 1 },
    { 0x406F3430, "dc_do_app_trigger", 2 },
    { 0x404E9DC4, "dc_judge_pre_drive", 2 },
    { 0x404EE3C0, "dc_corecom_send", 2 },
    { 0x406D16C8, "dc_dpu_com", 1 },
    { 0x4053F1AC, "dc_dpu_setreg", 2 },
};

typedef struct { const char *name; unsigned level; } Point;

static bool point(ARMCPU *cpu, void *opaque)
{
    const Point *p = opaque;

    if (enabled >= p->level) {
        kp_log("af: %lld ns %s %x %x %x\n", (long long)kp_now_ns(), p->name,
               kp_arg(cpu, 0), kp_arg(cpu, 1), kp_arg(cpu, 2));
    }
    return false;
}

static bool correlate(ARMCPU *cpu, void *opaque)   /* AfCorrelation::OperateCorrelationAll(this, A, B, n) */
{
    uint16_t a[4], b[4];

    if (enabled >= 2) {
        kp_read(cpu, kp_arg(cpu, 1), a, sizeof(a));
        kp_read(cpu, kp_arg(cpu, 2), b, sizeof(b));
        kp_log("af: %lld ns correlate a=%x b=%x n=%u A %u %u %u %u B %u %u %u %u\n", (long long)kp_now_ns(), kp_arg(cpu, 1), kp_arg(cpu, 2), kp_arg(cpu, 3),
               a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    }
    return false;
}

static uint32_t cmd_block;   /* the AF command block that FUN_40020734(task, block) filled last */

static bool cmd_in(ARMCPU *cpu, void *opaque)
{
    cmd_block = kp_arg(cpu, 1);
    return false;
}

static bool cmd_dump(ARMCPU *cpu, void *opaque)   /* FUN_40020398: the end of an AF task turn */
{
    static uint8_t last[24];
    uint8_t b[24];

    if (enabled && cmd_block) {   /* only when it changed */
        kp_read(cpu, cmd_block, b, sizeof(b));
        if (!memcmp(b, last, sizeof(b))) {
            return false;
        }
        memcpy(last, b, sizeof(b));
        kp_log("af: %lld ns cmd_block %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
               (long long)kp_now_ns(), b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12],
               b[13], b[14], b[15], b[16], b[17], b[18], b[19]);
    }
    return false;
}

static bool sw_read(ARMCPU *cpu, void *opaque)   /* FUN_4003fac4(switches, ch): the CC reads a power-monitor switch */
{
    if (enabled >= 2 && kp_arg(cpu, 1) == 3) {
        kp_log("af: %lld ns sw3 reg %x\n", (long long)kp_now_ns(), kp_r32(cpu, 0xD0004008));
    }
    return false;
}

static bool service_isr(ARMCPU *cpu, void *opaque)   /* PowerHoldService's handler of the 1 ms timer: skips while +0x5e is set */
{
    uint8_t busy;

    kp_read(cpu, kp_arg(cpu, 0) + 0x5e, &busy, 1);
    if (enabled >= 2) {
        kp_log("af: %lld ns service_isr %x busy %u\n", (long long)kp_now_ns(), kp_arg(cpu, 0), busy);
    }
    return false;
}

static bool shift_in(ARMCPU *cpu, void *opaque)   /* FUN_4008002c(AfDefocus, shift) */
{
    shift_this = kp_arg(cpu, 0);
    if (enabled >= 2) {
        kp_log("af: %lld ns shift %d\n", (long long)kp_now_ns(), (int)kp_arg(cpu, 1));
    }
    return false;
}

static bool check_defocus(ARMCPU *cpu, void *opaque)   /* AfPredictor::CheckDefocusResult, after the conversion */
{
    if (enabled >= 2 && shift_this) {
        kp_log("af: %lld ns defocus %d\n", (long long)kp_now_ns(), (int)kp_r32(cpu, shift_this + 0x1c));
    }
    return false;
}

/* AF-C block states (docs/af.md "Block states"), read where AnalyzeObjectState returns (its 4 call sites): for each block
 * of the cycle's mask (G_ALG+0x88, 64 bit; the loop runs up to its highest bit) the dynamic state byte +0xcc of the
 * accessor's set-1 entry (*(G_ALG+0x50) + 0x24 + 4 block, as SetObjectDynamicState). One line per cycle: counts of
 * 0 still, 1/2 moving, 3/4 jump, 5 no previous result, 6 not measured (0xff), and the lens travel of block 0
 * (G_MOV+0x48, 1/256 mm). Memory reads, not a hook per block: that one (85 a cycle, each under the BQL) slowed MTTCG. */
#define G_ALG 0x402005B8

static const uint32_t analyze_ret[] = { 0x4008E1C4, 0x40091E98, 0x40093998, 0x40093A1C };

static bool dyn_cycle(ARMCPU *cpu, void *opaque)
{
    if (!enabled) {   /* nothing read unless the AF log is on */
        return false;
    }
    uint32_t n[7] = { 0 }, acc = kp_r32(cpu, G_ALG + 0x50);
    uint64_t mask = kp_r32(cpu, G_ALG + 0x88) | (uint64_t)kp_r32(cpu, G_ALG + 0x8C) << 32;
    for (int b = 0; b < 64 && mask >> b; b++) {
        uint8_t st = 0xFF;   /* counted as not measured when the read fails */
        uint32_t ent = kp_ram(acc) ? kp_r32(cpu, acc + 0x24 + 4 * b) : 0;

        if (kp_ram(ent)) {
            kp_read(cpu, ent + 0xCC, &st, 1);
        }
        n[st < 6 ? st : 6]++;
        if (blk_log && kp_ram(ent)) {   /* the inputs of CalcBlockDynamicState: set 1 now, set 2 the cycle before */
            uint32_t prev = kp_r32(cpu, acc + 0x180 + 4 * b);
            uint8_t f[4] = { 0 };   /* high contrast +0xa4, 3D ok +0x63, reliability ok +0xa5, operation type +0xc9 */

            kp_read(cpu, ent + 0xA4, &f[0], 1);
            kp_read(cpu, ent + 0x63, &f[1], 1);
            kp_read(cpu, ent + 0xA5, &f[2], 1);
            kp_read(cpu, ent + 0xC9, &f[3], 1);
            kp_log("af: %lld ns dynb %d st %u now %d before %d hc %u 3d %u rel %u type %u mov3 %u\n", (long long)kp_now_ns(), b,
                   st, (int)kp_r32(cpu, ent + 0xBC), kp_ram(prev) ? (int)kp_r32(cpu, prev + 0xBC) : 0, f[0], f[1], f[2], f[3],
                   kp_r32(cpu, 0x40205F54) >> 24);   /* G_MOV+3: CalcBlockDynamicState's other branch (sign change rule) */
        }
    }
    kp_log("af: %lld ns dyn %u %u %u %u %u %u %u travel %d\n", (long long)kp_now_ns(), n[0], n[1], n[2], n[3], n[4], n[5],
           n[6], (int)kp_r32(cpu, 0x40205F9C));
    return false;
}

/* Per-block results (env KP_AF_BLK with log 1, ~5000 lines per guest second): block_op(this, block) names the block,
 * CheckDefocusResult(AfPredictor) sees the correlation's shift +0x64 (256 per sample), the shift plus
 * SumDefocusCorrections +0x62 and the defocus AfDefocus+0x1c (1/256 mm); `lens` is the model's target - pos (pulses);
 * `type` the block's operation type (entry +0xc9: 0 SA, 1 SB, 2 SA&SB, 3 STAG, 4 ADD_PIXEL, 5 ADD_SCO, 6 SLANT) and `m` its
 * SF magnification (+0xd2), the two inputs of FUN_4008002c. */
static uint32_t cur_block;
static bool blk_in(ARMCPU *cpu, void *opaque) { cur_block = kp_arg(cpu, 1); return false; }

static bool blk_result(ARMCPU *cpu, void *opaque)
{
    uint32_t p = kp_arg(cpu, 0), q, seq, acc, ent = 0;
    int16_t raw = 0, sum = 0;
    uint8_t type = 0xFF;
    uint16_t m = 0;

    if (enabled == 1 && blk_log && kp_ram(p)) {
        kp_read(cpu, p + 0x64, &raw, 2);
        kp_read(cpu, p + 0x62, &sum, 2);
        q = kp_r32(cpu, p + 0x18);
        seq = kp_r32(cpu, p + 0x24);
        acc = kp_ram(seq) ? kp_r32(cpu, seq + 0x28) : 0;
        ent = kp_ram(acc) ? kp_r32(cpu, acc + 0x24 + 4 * cur_block) : 0;
        if (kp_ram(ent)) {
            kp_read(cpu, ent + 0xC9, &type, 1);
            kp_read(cpu, ent + 0xD2, &m, 2);
        }
        kp_log("af: %lld ns blk %u shift %d corrected %d defocus %d lens %d type %u m %u\n", (long long)kp_now_ns(), cur_block,
               raw, sum, kp_ram(q) ? (int)kp_r32(cpu, q + 0x1c) : 0, (int)(kp_af.target - kp_af.pos), type, m);
    }
    return false;
}

/* FUN_400582e4(af_control, code): the decision with the selected block (byte +0xc8 of the accessor's block-0x55 entry
 * *(acc+0x178)) and its |defocus| (+0xb8, the value the drive is computed from). */
static bool dec_info(ARMCPU *cpu, void *opaque)
{
    if (enabled) {
        uint32_t ctl = kp_arg(cpu, 0), acc = kp_ram(ctl) ? kp_r32(cpu, ctl + 0x58) : 0;
        uint32_t e = kp_ram(acc) ? kp_r32(cpu, acc + 0x178) : 0;
        uint8_t sel = 0xFF;
        uint16_t d = 0;

        if (kp_ram(e)) {
            kp_read(cpu, e + 0xC8, &sel, 1);
            kp_read(cpu, e + 0xB8, &d, 2);
        }
        kp_log("af: %lld ns dec code %x block %u defocus %u lens %d\n", (long long)kp_now_ns(), kp_arg(cpu, 1), sel, d,
               (int)(kp_af.target - kp_af.pos));
    }
    return false;
}

/* FUN_4006efcc(motor, kind): kind 0 plain, 1 reversal; AfPulse (motor+0x2c) +0x32 pulses from the defocus, +0xf8 the
 * backlash that kind 1 adds (FUN_4007895c). */
static bool drv_info(ARMCPU *cpu, void *opaque)
{
    if (enabled) {
        uint32_t c = kp_r32(cpu, kp_arg(cpu, 0) + 0x2C);
        int16_t p = 0, x = 0;

        if (kp_ram(c)) {
            kp_read(cpu, c + 0x32, &p, 2);
            kp_read(cpu, c + 0xF8, &x, 2);
        }
        kp_log("af: %lld ns drv kind %u pulses %d backlash %d\n", (long long)kp_now_ns(), kp_arg(cpu, 1), p, x);
    }
    return false;
}

static Point *new_point(const char *name, unsigned level)
{
    Point *p = g_new(Point, 1);

    *p = (Point){ name, level };
    return p;
}

void kp_stub_aflog_init(void)
{
    Object *af = object_resolve_path_component(qdev_get_machine(), "kp-af");   /* made by kp_stub_afmotor_init */

    blk_log = getenv("KP_AF_BLK") != NULL;
    enabled = getenv("KP_AF_LOG") ? atoi(getenv("KP_AF_LOG")) : 0;   /* logging from the start: the QOM property comes after the boot began */
    object_property_add_uint32_ptr(af, "log", &enabled, OBJ_PROP_FLAG_READWRITE);
    for (int i = 0; i < ARRAY_SIZE(points); i++) {
        kp_hook(points[i].addr, KP_CC, point, new_point(points[i].name, points[i].level));
    }
    kp_hook(0x4007D2E0, KP_CC, correlate, NULL);
    for (int i = 0; i < ARRAY_SIZE(dc_points); i++) {
        kp_hook(dc_points[i].addr, KP_DC, point, new_point(dc_points[i].name, dc_points[i].level));
    }
    kp_hook(0x4003FAC4, KP_CC, sw_read, NULL);
    kp_hook(0x400CDEAC, KP_CC, service_isr, NULL);
    kp_hook(0x40020734, KP_CC, cmd_in, NULL);
    kp_hook(0x40020398, KP_CC, cmd_dump, NULL);
    kp_hook(0x4008002C, KP_CC, shift_in, NULL);
    kp_hook(0x40097E18, KP_CC, check_defocus, NULL);
    kp_hook(0x4008EFC4, KP_CC, blk_in, NULL);
    kp_hook(0x40097E18, KP_CC, blk_result, NULL);
    kp_hook(0x400582E4, KP_CC, dec_info, NULL);
    kp_hook(0x4006EFCC, KP_CC, drv_info, NULL);
    for (int i = 0; i < ARRAY_SIZE(analyze_ret); i++) {
        kp_hook(analyze_ret[i], KP_CC, dyn_cycle, NULL);
    }
}
