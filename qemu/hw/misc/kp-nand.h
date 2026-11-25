/* Raw NAND model and ROM NAND boot of the Pentax KP (kp-nandc.c, kp-romboot.c, kp-relc.c). */
#ifndef HW_MISC_KP_NAND_H
#define HW_MISC_KP_NAND_H

#include "exec/hwaddr.h"
#include "hw/core/qdev.h"
#include "qapi/error.h"
#include "kp-relc.h"

#define TYPE_KP_NANDC "kp-nandc"
#define KP_NAND_PAGE 2048
#define KP_NAND_SPARE 64
#define KP_NAND_PAGES 64

/*
 * The Denali-style controller: command port at base (0x32000000), registers at base + 0x800000.
 * Properties (-global kp-nandc.X=): file, blocks (default 1024), bad ("1,5"), boot-pins (default 1).
 * `boot_pins` is the board's boot pin value; 0 = SD Writer, which activates the reset-done status like a NAND file does.
 */
DeviceState *kp_nandc_create(hwaddr base, uint32_t boot_pins);
/* Raw flash access: `count` pages from (block, page), data or spare areas; erased 0xff outside the chip. */
void kp_nandc_read(DeviceState *dev, uint32_t block, uint32_t page, uint32_t count, bool spare, uint8_t *out);
/* The glue block's reset register calls this (sets "reset done" if the model is active). */
void kp_nandc_reset_done(DeviceState *dev);

/* rom_nand_boot: decode the NAND's main image into RAM at `ram_base`. false + errp on failure. */
bool kp_romboot_load(DeviceState *nandc, hwaddr ram_base, Error **errp);

#endif
