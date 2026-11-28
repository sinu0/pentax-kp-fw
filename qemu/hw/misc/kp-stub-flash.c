/*
 * NAND sector store of CFlashMemoryService (port of emu/soc/stubs/flash.py).
 *
 * Without `flash=FILE` the store is an anonymous temporary file, new at every start, so runs repeat.
 * On first use it gets one record, USER_DATA: the firmware's defaults with the
 * three initial-setup flags set, so the GUI does not open the first-boot screens.
 * `-machine kp,flash=FILE` keeps the store between runs (a new file gets the defaults; an existing one is used as is).
 * shortcut: the partition argument is ignored, as in flash.py (every caller passes 0).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define READ 0x4062D378    /* (partition, sector, count, buf) -> 0 */
#define WRITE 0x4062D47C   /* same arguments */
#define SECTOR 512
#define USER_DATA_SECTOR 0x100
#define USER_DATA_DEFAULTS 0x40F593D4
#define USER_DATA_SIZE 0x58C8
#define SET_UP 0xA55A5AA5  /* (inferred) the initial-setup flags read by the GUI at start */

static FILE *store;
static const char *store_file;

static void open_store(ARMCPU *cpu)
{
    static const int setup_flags[] = { 0x08, 0x0C, 0x20 };
    uint8_t *rec = g_malloc0(32 + USER_DATA_SIZE);

    store = store_file ? fopen(store_file, "r+") ?: fopen(store_file, "w+") : tmpfile();
    if (!store) {
        error_report("kp flash: no temporary file");
        exit(1);
    }
    if (store_file && lseek(fileno(store), 0, SEEK_END) > 0) {  /* kept from an earlier run */
        g_free(rec);
        return;
    }
    strcpy((char *)rec, "USER_DATA");  /* a record: 32-byte header with its name, then the data */
    kp_read(cpu, USER_DATA_DEFAULTS, rec + 32, USER_DATA_SIZE);
    for (int i = 0; i < ARRAY_SIZE(setup_flags); i++) {
        stl_le_p(rec + 32 + setup_flags[i], SET_UP);
    }
    if (pwrite(fileno(store), rec, 32 + USER_DATA_SIZE, USER_DATA_SECTOR * SECTOR) < 0) {
        error_report("kp flash: %s", strerror(errno));
    }
    g_free(rec);
}

static bool flash_io(ARMCPU *cpu, void *write)
{
    size_t size = kp_arg(cpu, 2) * SECTOR;
    off_t at = (off_t)kp_arg(cpu, 1) * SECTOR;
    g_autofree uint8_t *buf = g_malloc0(size);

    if (!store) {
        open_store(cpu);
    }
    if (write) {
        kp_log("flash write: sector %#x count %u\n", kp_arg(cpu, 1), kp_arg(cpu, 2));  /* tests count these */
        kp_read(cpu, kp_arg(cpu, 3), buf, size);
        if (pwrite(fileno(store), buf, size, at) < 0) {
            error_report("kp flash: %s", strerror(errno));
        }
    } else {
        if (pread(fileno(store), buf, size, at) < 0) {  /* never written: zeros */
            error_report("kp flash: %s", strerror(errno));
        }
        kp_write(cpu, kp_arg(cpu, 3), buf, size);
    }
    return kp_return(cpu, 0);
}

void kp_stub_flash_init(const char *file)
{
    store_file = file;
    kp_hook(READ, KP_DC, flash_io, NULL);
    kp_hook(WRITE, KP_DC, flash_io, (void *)1);
}
