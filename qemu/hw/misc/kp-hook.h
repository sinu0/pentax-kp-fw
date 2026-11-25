/*
 * Firmware function hooks of the Pentax KP board (the C twin of `cpu.stub` and
 * `cpu.tap` in emu/soc/cpu.py). qemu/patches/fw-hook.patch makes the ARM
 * translator call kp_hook_run() before every instruction at a hooked address.
 *
 * A hook is `bool fn(ARMCPU *cpu, void *opaque)`, run with the BQL held (so it
 * may touch devices, raise IRQs and set timers, from either core under MTTCG):
 * - a tap observes and returns false: the instruction there then runs;
 * - a stub ends with `return kp_return(cpu, r0)`: r0 is set and the function
 *   returns to lr. Any hook that sets the pc itself returns true;
 * - a wait ends with `return kp_wait(cpu, pc)`: the instruction is not run yet.
 * Hooks are added at machine init, before the first translation.
 */
#ifndef HW_MISC_KP_HOOK_H
#define HW_MISC_KP_HOOK_H

#include "qemu/error-report.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "target/arm/cpu.h"

#define KP_DC 1      /* cpu mask: CPU0, the DC */
#define KP_CC 2      /* CPU1, the CC */

typedef bool KpHookFn(ARMCPU *cpu, void *opaque);

void kp_hook(uint32_t addr, unsigned cpus, KpHookFn *fn, void *opaque);
void kp_hooks_init(DeviceState *gic, DeviceState *exiu);
/* The stub files, kp-stub-<name>.c: each adds its hooks. */
void kp_stub_nand_init(void);
void kp_stub_flash_init(void);
void kp_stub_files_init(const char *firmware_dir);  /* the unpacked firmware: res/A, B, E */
void kp_stub_rx113_init(void);
void kp_stub_sric_init(void);
void kp_stub_i2c_init(void);
void kp_stub_ppu_init(void);
void kp_stub_capture_init(void);
void kp_stub_keys_init(void);       /* the CC taps of cc_keys.py, over kp-keys.c */
void kp_stub_afsensor_init(void);
void kp_stub_dma_init(void);
void kp_stub_jpeg_init(void);
void kp_stub_rawcodec_init(void);
void kp_stub_mech_init(void);
/* The KP board's GIC input for interrupt id (as in emu/soc: 32 + SPI number). */
qemu_irq kp_irq(int id);
/* External interrupt pin n of the EXIU (GIC 172 + n, 208 + n - 20 from n = 20); a pulse latches in an edge channel. */
qemu_irq kp_ext_irq(int n);
/* A host-side message on stderr, like `machine.add_log` lines. */
#define kp_log(...) fprintf(stderr, __VA_ARGS__)

static inline uint32_t kp_r32(ARMCPU *cpu, uint32_t addr)
{
    uint32_t v = 0;

    cpu_memory_rw_debug(CPU(cpu), addr, &v, 4, false);
    return le32_to_cpu(v);
}

static inline void kp_read(ARMCPU *cpu, uint32_t addr, void *buf, size_t n)
{
    cpu_memory_rw_debug(CPU(cpu), addr, buf, n, false);
}

static inline void kp_write(ARMCPU *cpu, uint32_t addr, const void *buf, size_t n)
{
    cpu_memory_rw_debug(CPU(cpu), addr, (void *)buf, n, true);
}

static inline void kp_w32(ARMCPU *cpu, uint32_t addr, uint32_t v)
{
    v = cpu_to_le32(v);
    kp_write(cpu, addr, &v, 4);
}

static inline void kp_w8(ARMCPU *cpu, uint32_t addr, uint8_t v)
{
    kp_write(cpu, addr, &v, 1);
}

/* i-th argument of the function being entered (AAPCS); valid at its entry. */
static inline uint32_t kp_arg(ARMCPU *cpu, int i)
{
    return i < 4 ? cpu->env.regs[i] : kp_r32(cpu, cpu->env.regs[13] + 4 * (i - 4));
}

/* Continue at pc (bit 0 selects Thumb). */
static inline bool kp_jump(ARMCPU *cpu, uint32_t pc)
{
    cpu->env.thumb = pc & 1;
    cpu->env.condexec_bits = 0;
    cpu->env.regs[15] = pc & ~1;
    return true;
}

/* Return r0 from the function being entered. */
static inline bool kp_return(ARMCPU *cpu, uint32_t r0)
{
    cpu->env.regs[0] = r0;
    return kp_jump(cpu, cpu->env.regs[14]);
}

/*
 * Busy-wait: run the hooked instruction at pc again later (its hook then decides again),
 * after the other vCPU had a turn (EXCP_YIELD, which also hands over in thread=single).
 */
static inline bool kp_wait(ARMCPU *cpu, uint32_t pc)
{
    CPU(cpu)->exception_index = EXCP_YIELD;
    return kp_jump(cpu, pc | cpu->env.thumb);
}

/* Firmware C string at addr into buf (always terminated). */
static inline void kp_cstr(ARMCPU *cpu, uint32_t addr, char *buf, size_t size)
{
    kp_read(cpu, addr, buf, size - 1);
    buf[size - 1] = 0;
}

#endif
