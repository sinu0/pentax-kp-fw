/*
 * The CC's e-dials and KAF lens ROM, as stubs over kp-keys.c (port of the hooks in emu/soc/devices/cc_keys.py; the
 * addresses and what they replace are listed in kp-ui.h). The port chip is a USIO slave (kp_keys_port_chip).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"
#include "kp-ui.h"

#define EDIAL_READ 0x400D4104    /* (obj, ch) -> signed click delta */
#define KAF_ROM_BYTES 0x400BA864 /* (this, first, count): count serial bytes into this + 0xe4 + first */
#define KAF_ROM_READ 0x400BAB20  /* reads 19 bytes of lens ROM into this + 0xe4 */
#define KAF_PAGE_BYTE 0x400BDAB4 /* FUN_400bda14 (lens command 0xc0, page read), just after a byte arrived: r0 = byte, r5 = index */
#define LENS_POWER_ON 0x400BBF6C /* (lens): power on, then ask the port chip up to 5536 times whether it is good, else off again */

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

/* No lens power is modelled (docs/soc.md "Lens-motor path"), so every try would end with it off, after some 100 ms of
 * port-chip traffic that starves the DC's own use of the chip ("DPU Com Timeout") and is repeated at once. Off right away. */
static bool lens_power_on(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, 0);
}

void kp_stub_keys_init(void)
{
    kp_hook(LENS_POWER_ON, KP_CC, lens_power_on, NULL);
    kp_hook(EDIAL_READ, KP_CC, edial_read, NULL);
    kp_hook(KAF_ROM_BYTES, KP_CC, kaf_rom_bytes, NULL);
    kp_hook(KAF_ROM_READ, KP_CC, kaf_rom_read, NULL);
    kp_hook(KAF_PAGE_BYTE, KP_CC, kaf_page_byte, NULL);
}
