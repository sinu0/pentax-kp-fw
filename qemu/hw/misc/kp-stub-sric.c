/*
 * Shake-reduction IC (SRIC), faked at the SricCommunication boundary (port of emu/soc/stubs/sric.py):
 * boot and handshake succeed at once, and every packet is answered with the empty command 0x00.
 * shortcut: no `sric_log` (the `#D->S` lines).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define BOOT 0x403673E0       /* SricBootService::Boot(this) -> 0 ok */
#define HANDSHAKE 0x4037299C  /* SricHandShakeService::HandShake(this) -> 0 ok */
#define TRANSACT 0x40365F50   /* SricCommunication::SricSio(this, Packet *request, Packet *answer) -> 0 ok */

static bool ret0(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, 0);
}

static bool transact(ARMCPU *cpu, void *opaque)
{
    uint32_t answer = kp_arg(cpu, 2);  /* Packet: +0 command, +4 data pointer, +8 length */

    kp_w8(cpu, answer, 0);
    kp_w8(cpu, kp_r32(cpu, answer + 4), 0);  /* packet index 0 */
    kp_w32(cpu, answer + 8, 0);
    return kp_return(cpu, 0);
}

void kp_stub_sric_init(void)
{
    kp_hook(BOOT, KP_DC, ret0, NULL);
    kp_hook(HANDSHAKE, KP_DC, ret0, NULL);
    kp_hook(TRANSACT, KP_DC, transact, NULL);
}
