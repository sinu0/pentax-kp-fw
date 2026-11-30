/*
 * The CC's port chip, e-dials and KAF lens ROM, as taps and stubs over kp-keys.c (port of the hooks in
 * emu/soc/devices/cc_keys.py; the addresses and what they replace are listed in kp-ui.h).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"
#include "kp-ui.h"

#define PORT_WRITE 0x4002D60C    /* PortChip::Modify(this, port, clear mask, set mask) */
#define PORT_BYTE 0x4002C71C     /* in PortChip::Read, just after the byte arrived: r0 = byte, r5 = port */
#define EDIAL_READ 0x400D4104    /* (obj, ch) -> signed click delta */
#define KAF_ROM_BYTES 0x400BA864 /* (this, first, count): count serial bytes into this + 0xe4 + first */
#define KAF_ROM_READ 0x400BAB20  /* reads 19 bytes of lens ROM into this + 0xe4 */
#define KAF_PAGE_BYTE 0x400BDAB4 /* FUN_400bda14 (lens command 0xc0, page read), just after a byte arrived: r0 = byte, r5 = index */

static bool port_write(ARMCPU *cpu, void *opaque)
{
    kp_keys_port_write(kp_arg(cpu, 1), kp_arg(cpu, 2), kp_arg(cpu, 3));
    return false;
}

static bool port_byte(ARMCPU *cpu, void *opaque)
{
    uint8_t byte;

    if (kp_keys_port_read(cpu->env.regs[5], &byte)) {
        cpu->env.regs[0] = byte;
    }
    return false;
}

static bool edial_read(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, kp_keys_edial_read(kp_arg(cpu, 1)));
}

static bool kaf_rom_read(ARMCPU *cpu, void *opaque)
{
    if (!kp_keys_lens_kaf()) {
        return false;   /* no KAF lens: the firmware's own read */
    }
    kp_write(cpu, kp_arg(cpu, 0) + 0xE4, kp_keys_kaf_rom, 19);
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool kaf_rom_bytes(ARMCPU *cpu, void *opaque)
{
    uint32_t first = kp_arg(cpu, 1) & 0xff, count = kp_arg(cpu, 2) & 0xffff;   /* uint, short */

    if (!kp_keys_lens_kaf()) {
        return false;
    }
    if (first < sizeof(kp_keys_kaf_rom)) {
        count = MIN(count, sizeof(kp_keys_kaf_rom) - first);
        kp_write(cpu, kp_arg(cpu, 0) + 0xE4 + first, kp_keys_kaf_rom + first, count);
    }
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool kaf_page_byte(ARMCPU *cpu, void *opaque)
{
    uint32_t i = cpu->env.regs[5];

    if (kp_keys_lens_kaf() && i < sizeof(kp_keys_kaf_page)) {
        cpu->env.regs[0] = kp_keys_kaf_page[i];
    }
    return false;
}

void kp_stub_keys_init(void)
{
    kp_hook(PORT_WRITE, KP_CC, port_write, NULL);
    kp_hook(PORT_BYTE, KP_CC, port_byte, NULL);
    kp_hook(EDIAL_READ, KP_CC, edial_read, NULL);
    kp_hook(KAF_ROM_BYTES, KP_CC, kaf_rom_bytes, NULL);
    kp_hook(KAF_ROM_READ, KP_CC, kaf_rom_read, NULL);
    kp_hook(KAF_PAGE_BYTE, KP_CC, kaf_page_byte, NULL);
}
