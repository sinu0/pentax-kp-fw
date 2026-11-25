/*
 * PPU (sensor-side image processor) faked at the SPI queue (port of emu/soc/stubs/ppu.py).
 *
 * DC: inside PPUControlSpiDriver::TransmitDataQueue, once the slot is filled, the transfer
 * completes at once: the slot is freed and the function goes on as `EventFlag::Set(flag, 1)`
 * returning to the epilogue with r6 = 1 (its result). ppu.py patches those four instructions in;
 * here the hook sets the registers and jumps. Writes go nowhere; a read leaves its result as it was.
 * CC: AfPPUDriver::ExecuteComm answers all zero and returns 1.
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define TRANSMIT 0x40707A10        /* PPUControlSpiDriver::TransmitDataQueue(this) -> 1, entered with the queue mutex held */
#define BODY (TRANSMIT + 8)        /* after `push {r3-r7, lr}; mov r4, r0` */
#define EPILOGUE 0x40707C04        /* unlock the queue mutex, return r6 */
#define EVENT_FLAG_SET 0x40741084  /* EventFlag::Set(this, pattern) */
#define CC_EXECUTE_COMM 0x40075C78 /* AfPPUDriver::ExecuteComm(this, u8 *rx, const u8 *tx, size, header) -> 1 ok */
/* this+0xc0: index of the slot just taken, this+0x20: 32 slot pointers.
 * Slot: +0 state (0 free), +0x24 listener = register driver + 0x10; the driver waits on bit 0 of its flag at +0x1c. */
#define SLOT_INDEX 0xC0
#define SLOTS 0x20
#define SLOT_LISTENER 0x24
#define LISTENER_TO_FLAG 0x0C

static bool complete(ARMCPU *cpu, void *opaque)
{
    CPUARMState *env = &cpu->env;
    uint32_t this = env->regs[4];
    uint32_t slot = kp_r32(cpu, this + SLOTS + 4 * (kp_r32(cpu, this + SLOT_INDEX) & 0x1F));

    kp_w32(cpu, slot, 0);
    env->regs[0] = kp_r32(cpu, slot + SLOT_LISTENER) + LISTENER_TO_FLAG;
    env->regs[1] = 1;
    env->regs[6] = 1;
    env->regs[14] = EPILOGUE;
    return kp_jump(cpu, EVENT_FLAG_SET);
}

static bool cc_execute_comm(ARMCPU *cpu, void *opaque)
{
    g_autofree uint8_t *zero = g_malloc0(kp_arg(cpu, 3));

    kp_write(cpu, kp_arg(cpu, 1), zero, kp_arg(cpu, 3));
    return kp_return(cpu, 1);
}

void kp_stub_ppu_init(void)
{
    kp_hook(BODY, KP_DC, complete, NULL);
    kp_hook(CC_EXECUTE_COMM, KP_CC, cc_execute_comm, NULL);
}
