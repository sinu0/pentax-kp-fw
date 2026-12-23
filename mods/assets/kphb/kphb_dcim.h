#ifndef KPHB_DCIM_H
#define KPHB_DCIM_H
/* The newest DNG pictures on the card, for apps that work on the last shots. Include it after `static const kphb_api_t *api;`.
 * Reads directories only, through the firmware's FileSystemService (as the agent's KPHB_FS_LS does). */
#include "kphb_api.h"

#define FW_GET_FILESVC      0x4073F0C0u   /* () -> *(ret + 0x10) = FileSystemService* */
#define FW_FS_FIND_FIRST    0x40703598u   /* (fs, dir, pattern, attr, find_ctx) -> ok; attr 1 = directories, 0 = files */
#define FW_FS_FIND_NEXT     0x40703640u   /* (fs, find_ctx) -> ok */
#define FW_FS_FIND_CLOSE    0x407036B8u   /* (fs, find_ctx) */
#define FW_FIND_INFO_INIT   0x404F4E00u   /* FileEntryInfo ctor (+0x18 inside find_ctx) */
#define FW_FIND_INFO_DTOR   0x404F4E64u

#define DCIM_MAX 500u
typedef struct {
    char dir[24];               /* "C:\DCIM\100_1223" */
    uint16_t no[DCIM_MAX];      /* the numbers of the last DNGs, rising: IMGP<no>.DNG */
    char prefix[5];             /* "IMGP", or "_IMG" in Adobe RGB, or the owner's own */
    uint32_t n;
} dcim_t;

static int dcim_num(const char *s, uint32_t digits) {
    int v = 0;
    while (digits--) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + *s++ - '0';
    }
    return v;
}

static void dcim_entry(dcim_t *d, const char *name, int dirs) {
    if (dirs) {   /* DCF: three digits and five characters; the highest number is where the camera writes */
        int v = dcim_num(name, 3), have = d->dir[8] ? dcim_num(d->dir + 8, 3) : -1;
        if (v < 100 || v < have) return;
        for (uint32_t i = 0; i < 12u && (d->dir[8 + i] = name[i]); i++) {}
        d->dir[20] = 0;
        return;
    }
    for (uint32_t i = 0; i < 8u; i++) if (!name[i]) return;
    int v = dcim_num(name + 4, 4);
    if (v < 0 || name[8] != '.' || (name[9] | 32) != 'd' || (name[10] | 32) != 'n' || (name[11] | 32) != 'g') return;
    /* shortcut: 9999 -> 0001 inside one series sorts wrong, and so do two prefixes in one folder; sort by date then */
    uint32_t i = d->n;
    if (d->n == DCIM_MAX) {
        if (v <= d->no[0]) return;
        for (i = 1; i < DCIM_MAX; i++) d->no[i - 1u] = d->no[i];
        i = --d->n;
    }
    for (; i && d->no[i - 1u] > v; i--) d->no[i] = d->no[i - 1u];
    d->no[i] = (uint16_t)v;
    d->n++;
    for (i = 0; i < 4u; i++) d->prefix[i] = name[i];
}

static void dcim_each(dcim_t *d, void *fs, const char *path, uint32_t dirs) {
    uint32_t ctx[0x48 / 4];
    for (uint32_t i = 0; i < 0x48u / 4u; i++) ctx[i] = 0u;
    uint8_t *c = (uint8_t *)ctx;
    ((void (*)(void *))FW_FIND_INFO_INIT)(c + 0x18u);
    if (((int (*)(void *, const char *, const char *, uint32_t, void *))FW_FS_FIND_FIRST)(fs, path, "*", dirs, c))
        for (uint32_t i = 0; i < 20000u; i++) {
            dcim_entry(d, (const char *)c + 0x1Cu, (int)dirs);
            if (!((int (*)(void *, void *))FW_FS_FIND_NEXT)(fs, c)) break;
        }
    ((void (*)(void *, void *))FW_FS_FIND_CLOSE)(fs, c);
    ((void (*)(void *))FW_FIND_INFO_DTOR)(c + 0x18u);
}

/* The DNGs of the newest DCIM folder; d->n of them */
static uint32_t dcim_scan(dcim_t *d) {
    static const char root[] = "C:\\DCIM\\";
    uint32_t pkg = ((uint32_t (*)(void))FW_GET_FILESVC)();
    void *fs = pkg ? *(void **)(pkg + 0x10u) : 0;
    d->n = 0u;
    for (uint32_t i = 0; i < sizeof(root); i++) d->dir[i] = root[i];
    if (!fs) return 0u;
    dcim_each(d, fs, "C:\\DCIM", 1u);
    if (d->dir[8]) dcim_each(d, fs, d->dir, 0u);
    return d->n;
}

/* "C:\DCIM\100_1223\IMGP0236.DNG" */
static void dcim_path(const dcim_t *d, uint32_t i, char out[40]) {
    char *p = out;
    for (const char *s = d->dir; *s;) *p++ = *s++;
    *p++ = '\\';
    for (uint32_t k = 0; k < 4u; k++) *p++ = d->prefix[k];
    for (uint32_t k = 0, div = 1000u, v = d->no[i]; k < 4u; k++, div = div == 1000u ? 100u : div == 100u ? 10u : 1u) {
        char c = '0';
        while (v >= div) v -= div, c++;
        *p++ = c;
    }
    for (const char *s = ".DNG"; (*p = *s); s++) p++;
}
#endif
