/*
 * rom_nand_boot: OUR MODEL of the boot ROM that starts the camera from NAND (port of emu/soc/romboot.py; the ROM was
 * never seen). Reads block 0 page 0 (the `FUJITSU!` header), the sdram block table from page 2, those blocks back to
 * back, decodes the RELC stream into RAM at `ram_base`. The board's CPU reset (0x40300000) then starts it.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "system/memory.h"
#include "system/address-spaces.h"
#include "kp-nand.h"

#define LUT_SIZE_AT 0x10  /* page 0: NAND.PAR word 2, entries of a block table */

bool kp_romboot_load(DeviceState *nandc, hwaddr ram_base, Error **errp)
{
    uint8_t header[KP_NAND_PAGE];
    kp_nandc_read(nandc, 0, 0, 1, false, header);
    if (memcmp(header, "FUJITSU!", 8)) {
        error_setg(errp, "kp-romboot: block 0 page 0 has no FUJITSU! header");
        return false;
    }
    uint32_t entries = ldl_le_p(header + LUT_SIZE_AT);
    uint32_t tpages = (2 * (uint64_t)entries + KP_NAND_PAGE - 1) / KP_NAND_PAGE;
    if (tpages > KP_NAND_PAGES - 2) {
        error_setg(errp, "kp-romboot: block table of %u entries is too large", entries);
        return false;
    }
    g_autofree uint8_t *table = g_malloc(tpages * KP_NAND_PAGE);
    kp_nandc_read(nandc, 0, 2, tpages, false, table);
    size_t blocks = 0, bsize = KP_NAND_PAGE * KP_NAND_PAGES;
    while (blocks < tpages * KP_NAND_PAGE / 2 && lduw_le_p(table + 2 * blocks) != 0xFFFF) {
        blocks++;
    }
    g_autofree uint8_t *stream = g_malloc(blocks * bsize + 1);
    for (size_t i = 0; i < blocks; i++) {
        kp_nandc_read(nandc, lduw_le_p(table + 2 * i), 0, KP_NAND_PAGES, false, stream + i * bsize);
    }
    if (!blocks) {
        error_setg(errp, "kp-romboot: the sdram block table (block 0 page 2) is empty");
        return false;
    }
    uint8_t *image;
    size_t len;
    const char *why;
    if (kp_relc_decode(stream, blocks * bsize, &image, &len, &why)) {
        error_setg(errp, "kp-romboot: the stream in %zu blocks does not decode: %s", blocks, why);
        return false;
    }
    if (!len) {
        free(image);
        error_setg(errp, "kp-romboot: the stream decodes to nothing");
        return false;
    }
    MemTxResult r = address_space_write(&address_space_memory, ram_base, MEMTXATTRS_UNSPECIFIED, image, len);
    free(image);
    if (r != MEMTX_OK) {
        error_setg(errp, "kp-romboot: the image does not fit in RAM at 0x%" HWADDR_PRIx, ram_base);
        return false;
    }
    return true;
}
