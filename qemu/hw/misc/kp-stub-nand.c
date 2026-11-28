/*
 * NAND flash controller library below CNandFlashDriver (port of emu/soc/stubs/nand.py).
 * The raw read returns erased pages: no raw NAND image behind it yet.
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define GET_INFO 0x4062DB40   /* (out): geometry */
#define GET_MODE 0x4062DD38   /* (out): controller register 0x230 */
#define READ_RAW 0x4062D5F8   /* (block, page, count, buf) */
#define PAGE 2048

static const uint32_t succeed[] = {  /* return 0 and do nothing; names in nand.py */
    0x4062D0C8, 0x4062D2D0, 0x4062DCD0, 0x4062DDA0,   /* 0x4062D128, 0x4062D710: lib_write below, which must run */
    0x4062ECA0, 0x4062EB54, 0x4062EC18, 0x4062ED7C, 0x4062EE6C, 0x4062DE10,
};

static bool ret0(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, 0);
}

static bool lib_write(ARMCPU *cpu, void *opaque)  /* raw page write, library erase: counted by tests, then as ret0 */
{
    kp_log("nand lib: %s\n", (const char *)opaque);
    return kp_return(cpu, 0);
}

static bool get_info(ARMCPU *cpu, void *opaque)
{
    /* blocks, pages per block, sectors per page, bytes per page; a flag byte. r0 is kept, as in nand.py. */
    static const uint32_t geometry[5] = { 1024, 64, 4, 2048, 0 };

    kp_write(cpu, kp_arg(cpu, 0), geometry, 17);
    return kp_jump(cpu, cpu->env.regs[14]);
}

static bool get_mode(ARMCPU *cpu, void *opaque)
{
    kp_w32(cpu, kp_arg(cpu, 0), 0);
    return kp_return(cpu, 0);
}

static bool read_raw(ARMCPU *cpu, void *opaque)
{
    static uint8_t erased[PAGE];
    uint32_t buf = kp_arg(cpu, 3);

    memset(erased, 0xFF, PAGE);
    for (uint32_t i = 0; i < kp_arg(cpu, 2); i++) {
        kp_write(cpu, buf + i * PAGE, erased, PAGE);
    }
    return kp_return(cpu, 0);
}

void kp_stub_nand_init(void)
{
    for (int i = 0; i < ARRAY_SIZE(succeed); i++) {
        kp_hook(succeed[i], KP_DC, ret0, NULL);
    }
    kp_hook(0x4062D710, KP_DC, lib_write, (void *)"raw page write");
    kp_hook(0x4062D128, KP_DC, lib_write, (void *)"erase");
    kp_hook(GET_INFO, KP_DC, get_info, NULL);
    kp_hook(GET_MODE, KP_DC, get_mode, NULL);
    kp_hook(READ_RAW, KP_DC, read_raw, NULL);
}
