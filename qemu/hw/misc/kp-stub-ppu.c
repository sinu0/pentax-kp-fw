/*
 * PPU (sensor-side image processor) faked at the SPI queue (port of emu/soc/stubs/ppu.py).
 *
 * DC: inside PPUControlSpiDriver::TransmitDataQueue, once the slot is filled, the transfer
 * completes at once: the slot is freed and the function goes on to the slot listener's
 * done callback (vfunc 2, event 0x1200001, as the DMA handler FUN_40706bd0 does), returning to
 * the epilogue with r6 = 1 (its result). The callback frees the tx/rx buffers of a type-4 slot
 * (PPU pool); skipping it leaked 4.4 KB per PDSP UpdateParameter until Alloc_2 gave NULL and
 * FUN_403d9040 faulted at 0x403D907C. Writes go nowhere; a read leaves its result as it was.
 * CC: AfPPUDriver::ExecuteComm answers all zero and returns 1.
 */
#include "qemu/osdep.h"
#include "kp-hook.h"
#include "kp-ui.h"

#define TRANSMIT 0x40707A10        /* PPUControlSpiDriver::TransmitDataQueue(this) -> 1, entered with the queue mutex held */
#define BODY (TRANSMIT + 8)        /* after `push {r3-r7, lr}; mov r4, r0` */
#define EPILOGUE 0x40707C04        /* unlock the queue mutex, return r6 */
#define DONE 0x1200001              /* listener event: transfer done (DAT_40707920) */
#define CC_EXECUTE_COMM 0x40075C78 /* AfPPUDriver::ExecuteComm(this, u8 *rx, const u8 *tx, size, header) -> 1 ok */
/* this+0xc0: index of the slot just taken, this+0x20: 32 slot pointers.
 * Slot: +0 state (0 free), +0x18 direction (2 read), +0x24 listener (register driver + 0x10), +0x30 length.
 * The callback copies a read's rx data (length bytes) into the driver's register copy and, unless the request
 * was async (bit 8), sets bit 0 of the driver's flag at +0x1c, which the driver waits on. */
#define SLOT_INDEX 0xC0
#define SLOTS 0x20
#define SLOT_DIR 0x18
#define SLOT_LISTENER 0x24
#define SLOT_LEN 0x30

static bool complete(ARMCPU *cpu, void *opaque)
{
    CPUARMState *env = &cpu->env;
    uint32_t this = env->regs[4];
    uint32_t slot = kp_r32(cpu, this + SLOTS + 4 * (kp_r32(cpu, this + SLOT_INDEX) & 0x1F));
    uint32_t listener = kp_r32(cpu, slot + SLOT_LISTENER);

    kp_w32(cpu, slot, 0);
    env->regs[6] = 1;
    if (!listener) {
        return kp_jump(cpu, EPILOGUE);
    }
    if (kp_r32(cpu, slot + SLOT_DIR) == 2) {
        kp_w32(cpu, slot + SLOT_LEN, 0);   /* no PPU behind a read: the callback copies 0 bytes of rx into the register copy */
    }
    env->regs[0] = listener;
    env->regs[1] = DONE;
    env->regs[2] = slot;
    env->regs[14] = EPILOGUE;
    return kp_jump(cpu, kp_r32(cpu, kp_r32(cpu, listener) + 8));
}

static bool cc_execute_comm(ARMCPU *cpu, void *opaque)
{
    g_autofree uint8_t *zero = g_malloc0(kp_arg(cpu, 3));

    kp_write(cpu, kp_arg(cpu, 1), zero, kp_arg(cpu, 3));
    return kp_return(cpu, 1);
}

/*
 * Auto power off (DC, after TriggerShutDown(1) about 60 s after the last key): the shutdown sequence writes a
 * PPU register, waits for the PPU handshake line PP_Hs (P0.7) to go low, resets the PPU, and at "PPU and DC-DC
 * Shut Down" cuts the supply. The model answers the request at once and the cut waits for a key (kp-keys.c).
 */
#define SHUTDOWN_CIS 0x4054F888    /* "CIS Shut Down Power Mclk..." */
#define SHUTDOWN_DCDC 0x4054F9AC   /* "PPU and DC-DC Shut Down..." */

static bool pp_hs_low(ARMCPU *cpu, void *opaque)
{
    kp_gpio_set_level(0, KP_PP_HS, false);
    return false;
}

static bool power_cut(ARMCPU *cpu, void *opaque)
{
    kp_keys_power_cut();
    return false;
}

void kp_stub_ppu_init(void)
{
    kp_hook(SHUTDOWN_CIS, KP_DC, pp_hs_low, NULL);
    kp_hook(SHUTDOWN_DCDC, KP_DC, power_cut, NULL);
    kp_hook(BODY, KP_DC, complete, NULL);
    kp_hook(CC_EXECUTE_COMM, KP_CC, cc_execute_comm, NULL);
}
