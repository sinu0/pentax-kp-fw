/*
 * Minimal freestanding C runtime for Pentax KP KPHB apps (Doom / doomgeneric).
 * Backed directly by kphb_api_t (Pool 0 memory, FileSystemService FAT I/O, printf).
 */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "kphb_api.h"

extern const kphb_api_t *g_kphb_api;
extern void kp_doom_exit(int code);

int errno = 0;

/* --- Memory & string ops --- */

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else if (d > s) {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    while (n--) {
        if (*pa != *pb) return (int)*pa - (int)*pb;
        pa++;
        pb++;
    }
    return 0;
}

/* EABI aliases clang may emit for struct copies/clears */
void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove4(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove8(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset4(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset8(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memclr(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr8(void *d, size_t n) { memset(d, 0, n); }

/* --- ARM EABI integer division --- */

static uint32_t udivmod32(uint32_t num, uint32_t den, uint32_t *rem_out) {
    uint32_t q = 0, r = 0;
    if (den == 0) {
        if (rem_out) *rem_out = 0;
        return 0;
    }
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1u);
        if (r >= den) {
            r -= den;
            q |= (1u << i);
        }
    }
    if (rem_out) *rem_out = r;
    return q;
}

static uint64_t udivmod64(uint64_t num, uint64_t den, uint64_t *rem_out) {
    uint64_t q = 0, r = 0;
    if (den == 0) {
        if (rem_out) *rem_out = 0;
        return 0;
    }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1ull);
        if (r >= den) {
            r -= den;
            q |= (1ull << i);
        }
    }
    if (rem_out) *rem_out = r;
    return q;
}

uint32_t __aeabi_uidiv(uint32_t n, uint32_t d) {
    return udivmod32(n, d, NULL);
}

int32_t __aeabi_idiv(int32_t n, int32_t d) {
    int neg = ((n < 0) ^ (d < 0));
    uint32_t un = (n < 0) ? (uint32_t)(-(int64_t)n) : (uint32_t)n;
    uint32_t ud = (d < 0) ? (uint32_t)(-(int64_t)d) : (uint32_t)d;
    uint32_t q = udivmod32(un, ud, NULL);
    return neg ? -(int32_t)q : (int32_t)q;
}

uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d) {
    uint32_t r = 0;
    uint32_t q = udivmod32(n, d, &r);
    return (uint64_t)q | ((uint64_t)r << 32);
}

int64_t __aeabi_idivmod(int32_t n, int32_t d) {
    int neg_q = ((n < 0) ^ (d < 0));
    int neg_r = (n < 0);
    uint32_t un = (n < 0) ? (uint32_t)(-(int64_t)n) : (uint32_t)n;
    uint32_t ud = (d < 0) ? (uint32_t)(-(int64_t)d) : (uint32_t)d;
    uint32_t r = 0;
    uint32_t q = udivmod32(un, ud, &r);
    int32_t sq = neg_q ? -(int32_t)q : (int32_t)q;
    int32_t sr = neg_r ? -(int32_t)r : (int32_t)r;
    return (int64_t)((uint64_t)(uint32_t)sq | ((uint64_t)(uint32_t)sr << 32));
}

__attribute__((used))
static void udivmod64_out(uint64_t n, uint64_t d, uint64_t *out_qr) {
    out_qr[0] = udivmod64(n, d, &out_qr[1]);
}

__attribute__((used))
static void sdivmod64_out(int64_t n, int64_t d, int64_t *out_qr) {
    int neg_q = ((n < 0) ^ (d < 0));
    int neg_r = (n < 0);
    uint64_t un = (n < 0) ? (uint64_t)(-n) : (uint64_t)n;
    uint64_t ud = (d < 0) ? (uint64_t)(-d) : (uint64_t)d;
    uint64_t r = 0;
    uint64_t q = udivmod64(un, ud, &r);
    out_qr[0] = neg_q ? -(int64_t)q : (int64_t)q;
    out_qr[1] = neg_r ? -(int64_t)r : (int64_t)r;
}

__attribute__((naked)) void __aeabi_uldivmod(void) {
    __asm__ volatile(
        "push {lr}\n"
        "sub sp, sp, #20\n"
        "add r12, sp, #4\n"
        "str r12, [sp]\n"
        "bl udivmod64_out\n"
        "ldr r0, [sp, #4]\n"
        "ldr r1, [sp, #8]\n"
        "ldr r2, [sp, #12]\n"
        "ldr r3, [sp, #16]\n"
        "add sp, sp, #20\n"
        "pop {pc}\n"
    );
}

__attribute__((naked)) void __aeabi_ldivmod(void) {
    __asm__ volatile(
        "push {lr}\n"
        "sub sp, sp, #20\n"
        "add r12, sp, #4\n"
        "str r12, [sp]\n"
        "bl sdivmod64_out\n"
        "ldr r0, [sp, #4]\n"
        "ldr r1, [sp, #8]\n"
        "ldr r2, [sp, #12]\n"
        "ldr r3, [sp, #16]\n"
        "add sp, sp, #20\n"
        "pop {pc}\n"
    );
}

/* --- ctype & strings --- */

int tolower(int c) { return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c; }
int toupper(int c) { return (c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c; }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isprint(int c) { return c >= 0x20 && c < 0x7f; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

char *strcpy(char *d, const char *s) {
    char *r = d;
    while ((*d++ = *s++) != 0) {}
    return r;
}

char *strncpy(char *d, const char *s, size_t n) {
    char *r = d;
    while (n && (*d = *s)) { d++; s++; n--; }
    while (n--) *d++ = '\0';
    return r;
}

char *strcat(char *d, const char *s) {
    strcpy(d + strlen(d), s);
    return d;
}

char *strncat(char *d, const char *s, size_t n) {
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = '\0';
    return d;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) { a++; b++; n--; }
    return n ? ((int)(uint8_t)*a - (int)(uint8_t)*b) : 0;
}

int strcasecmp(const char *a, const char *b) {
    while (*a && tolower((uint8_t)*a) == tolower((uint8_t)*b)) { a++; b++; }
    return tolower((uint8_t)*a) - tolower((uint8_t)*b);
}

int strncasecmp(const char *a, const char *b, size_t n) {
    while (n && *a && tolower((uint8_t)*a) == tolower((uint8_t)*b)) { a++; b++; n--; }
    return n ? (tolower((uint8_t)*a) - tolower((uint8_t)*b)) : 0;
}

char *strchr(const char *s, int c) {
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    return (c == 0) ? (char *)s : NULL;
}

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    while (*s) {
        if (*s == (char)c) last = s;
        s++;
    }
    return (c == 0) ? (char *)s : (char *)last;
}

char *strstr(const char *hay, const char *ndl) {
    size_t nl = strlen(ndl);
    if (!nl) return (char *)hay;
    for (; *hay; hay++) {
        if (strncmp(hay, ndl, nl) == 0) return (char *)hay;
    }
    return NULL;
}

/* --- Heap allocator (Pool 0 with 8-byte header) --- */

/* Every block is on one list, so kp_libc_cleanup() can give all of it back when Doom ends (relaunch from the menu). */
typedef struct alloc_hdr {
    uint32_t size;
    uint32_t magic;
    struct alloc_hdr *prev, *next;
} alloc_hdr_t;

static alloc_hdr_t *g_allocs;

void *malloc(size_t size) {
    if (size == 0) size = 1;
    uint32_t total = (uint32_t)size + sizeof(alloc_hdr_t);
    alloc_hdr_t *h = (alloc_hdr_t *)g_kphb_api->alloc(total);
    if (!h) return NULL;
    h->size = (uint32_t)size;
    h->magic = 0x4B504D41u;
    h->prev = NULL;
    h->next = g_allocs;
    if (g_allocs) g_allocs->prev = h;
    g_allocs = h;
    return (void *)(h + 1);
}

void free(void *ptr) {
    if (!ptr) return;
    alloc_hdr_t *h = ((alloc_hdr_t *)ptr) - 1;
    if (h->magic == 0x4B504D41u) {
        h->magic = 0;
        if (h->prev) h->prev->next = h->next; else g_allocs = h->next;
        if (h->next) h->next->prev = h->prev;
        g_kphb_api->free(h);
    }
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    alloc_hdr_t *h = ((alloc_hdr_t *)ptr) - 1;
    uint32_t old_sz = (h->magic == 0x4B504D41u) ? h->size : 0u;
    void *np = malloc(size);
    if (!np) return NULL;
    if (old_sz) memcpy(np, ptr, old_sz < size ? old_sz : size);
    free(ptr);
    return np;
}

char *strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int abs(int x) { return x < 0 ? -x : x; }

long strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (isspace((uint8_t)*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') { s++; }
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0') { base = 8; s++; }
        else base = 10;
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    long val = 0;
    while (*s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        if (d < 0 || d >= base) break;
        val = val * base + d;
        s++;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -val : val;
}

int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
double atof(const char *s) { (void)s; return 0.0; }
char *getenv(const char *name) { (void)name; return NULL; }
int system(const char *cmd) { (void)cmd; return -1; }
void exit(int code) { kp_doom_exit(code); for (;;) g_kphb_api->sleep_ms(1000); }
void abort(void) { exit(1); }

/* --- Formatting (vsnprintf / snprintf / sprintf / printf / fprintf) --- */

static void put_ch(char *buf, size_t max, size_t *pos, char c) {
    if (*pos + 1 < max) buf[*pos] = c;
    (*pos)++;
}

static void fmt_uint(char *buf, size_t max, size_t *pos, uint32_t v, int base,
                     int upper, int width, char pad, int neg) {
    char tmp[32];
    int len = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0) {
        tmp[len++] = '0';
    } else {
        while (v) {
            uint32_t r = 0;
            v = udivmod32(v, (uint32_t)base, &r);
            tmp[len++] = digits[r];
        }
    }
    int total = len + (neg ? 1 : 0);
    if (neg && pad == '0') put_ch(buf, max, pos, '-');
    while (total < width) { put_ch(buf, max, pos, pad); total++; }
    if (neg && pad != '0') put_ch(buf, max, pos, '-');
    while (len--) put_ch(buf, max, pos, tmp[len]);
}

int vsnprintf(char *buf, size_t max, const char *fmt, va_list ap) {
    size_t pos = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            put_ch(buf, max, &pos, *p);
            continue;
        }
        p++;
        if (*p == '%') { put_ch(buf, max, &pos, '%'); continue; }
        char pad = ' ';
        int left = 0;
        if (*p == '-') { left = 1; p++; }
        if (*p == '0') { pad = '0'; p++; }
        int width = 0;
        if (*p == '*') { width = va_arg(ap, int); p++; }
        else { while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; } }
        int prec = -1;
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); p++; }
            else { while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); p++; } }
        }
        while (*p == 'l' || *p == 'h' || *p == 'z') p++;
        char spec = *p;
        if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int slen = (int)strlen(s);
            if (prec >= 0 && slen > prec) slen = prec;
            if (!left) { for (int i = slen; i < width; i++) put_ch(buf, max, &pos, ' '); }
            for (int i = 0; i < slen; i++) put_ch(buf, max, &pos, s[i]);
            if (left) { for (int i = slen; i < width; i++) put_ch(buf, max, &pos, ' '); }
        } else if (spec == 'c') {
            put_ch(buf, max, &pos, (char)va_arg(ap, int));
        } else if (spec == 'd' || spec == 'i') {
            int32_t v = va_arg(ap, int32_t);
            int neg = (v < 0);
            uint32_t uv = neg ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
            if (prec > 0) {
                int pw = prec + (neg ? 1 : 0);
                if (pw > width) width = pw;
                pad = '0';
            }
            fmt_uint(buf, max, &pos, uv, 10, 0, width, pad, neg);
        } else if (spec == 'u') {
            if (prec > width) { width = prec; pad = '0'; }
            fmt_uint(buf, max, &pos, va_arg(ap, uint32_t), 10, 0, width, pad, 0);
        } else if (spec == 'x' || spec == 'X' || spec == 'p') {
            if (prec > width) { width = prec; pad = '0'; }
            fmt_uint(buf, max, &pos, va_arg(ap, uint32_t), 16, spec == 'X', width, pad, 0);
        } else if (spec == 'o') {
            fmt_uint(buf, max, &pos, va_arg(ap, uint32_t), 8, 0, width, pad, 0);
        } else {
            put_ch(buf, max, &pos, spec);
        }
    }
    if (max) buf[pos < max ? pos : max - 1] = '\0';
    return (int)pos;
}

int snprintf(char *buf, size_t max, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, max, fmt, ap);
    va_end(ap);
    return r;
}

int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, 4096, fmt, ap);
}

int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, 4096, fmt, ap);
    va_end(ap);
    return r;
}

/* --- FILE* stdio backed by kphb_api_t FAT I/O --- */

typedef struct kp_file {
    uint32_t handle;
    uint32_t pos;
    uint32_t size;
    int      eof;
    int      is_std;
    struct kp_file *next;   /* open files, for kp_libc_cleanup() */
} FILE;

static FILE g_stdin_f  = {0, 0, 0, 1, 1, NULL};
static FILE g_stdout_f = {0, 0, 0, 0, 2, NULL};
static FILE g_stderr_f = {0, 0, 0, 0, 3, NULL};
static FILE *g_files;
FILE *stdin  = &g_stdin_f;
FILE *stdout = &g_stdout_f;
FILE *stderr = &g_stderr_f;

static void normalize_path(const char *in, char *out, size_t max) {
    size_t i = 0;
    if (in[0] && in[1] == ':') {
        /* Already has drive prefix (e.g. C:\...) */
    } else {
        const char *pfx = "C:\\KPHB\\";
        while (*pfx && i + 1 < max) out[i++] = *pfx++;
        while (*in == '/' || *in == '\\' || (*in == '.' && (in[1] == '/' || in[1] == '\\'))) {
            if (*in == '.') in += 2;
            else in++;
        }
    }
    while (*in && i + 1 < max) {
        char c = *in++;
        out[i++] = (c == '/') ? '\\' : c;
    }
    out[i] = '\0';
}

FILE *fopen(const char *path, const char *mode) {
    if (!path || !mode) return NULL;
    char norm[160];
    normalize_path(path, norm, sizeof(norm));

    int fw_mode = KPHB_O_RDONLY;
    if (mode[0] == 'w') {
        g_kphb_api->file_delete(norm);
        fw_mode = KPHB_O_CREATE;
    } else if (mode[0] == 'a') {
        fw_mode = KPHB_O_APPEND;
    } else if (strchr(mode, '+')) {
        fw_mode = KPHB_O_RDWR;
    }

    uint32_t h = 0;
    if (!g_kphb_api->file_open(norm, fw_mode, &h)) {
        errno = 2; /* ENOENT */
        return NULL;
    }
    FILE *f = (FILE *)malloc(sizeof(FILE));
    if (!f) {
        g_kphb_api->file_close(h);
        return NULL;
    }
    f->handle = h;
    f->pos = 0;
    f->size = 0;
    f->eof = 0;
    f->is_std = 0;
    f->next = g_files;
    g_files = f;
    g_kphb_api->file_size(h, &f->size);
    return f;
}

int fclose(FILE *f) {
    if (!f || f->is_std) return 0;
    for (FILE **pp = &g_files; *pp; pp = &(*pp)->next) {
        if (*pp == f) { *pp = f->next; break; }
    }
    g_kphb_api->file_close(f->handle);
    free(f);
    return 0;
}

/* Close every open file (DOOM1.WAD) and free every malloc block: Doom never does it itself. */
void kp_libc_cleanup(void) {
    while (g_files) fclose(g_files);
    while (g_allocs) free(g_allocs + 1);
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *f) {
    if (!f || f->is_std || size == 0 || nmemb == 0) return 0;
    uint32_t want = (uint32_t)(size * nmemb);
    if (f->pos >= f->size) {
        f->eof = 1;
        return 0;
    }
    uint32_t avail = f->size - f->pos;
    if (want > avail) want = avail;
    if (!g_kphb_api->file_read(f->handle, ptr, want)) return 0;
    f->pos += want;
    if (want < size * nmemb) f->eof = 1;
    return udivmod32(want, (uint32_t)size, NULL);
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f) {
    if (!f || size == 0 || nmemb == 0) return 0;
    uint32_t len = (uint32_t)(size * nmemb);
    if (f->is_std) {
        char tmp[128];
        uint32_t n = len < sizeof(tmp) - 1 ? len : sizeof(tmp) - 1;
        memcpy(tmp, ptr, n);
        tmp[n] = '\0';
        g_kphb_api->printf("%s", tmp);
        return nmemb;
    }
    if (!g_kphb_api->file_write(f->handle, ptr, len)) return 0;
    f->pos += len;
    if (f->pos > f->size) f->size = f->pos;
    return nmemb;
}

int fseek(FILE *f, long offset, int whence) {
    if (!f || f->is_std) return -1;
    int32_t np = (int32_t)f->pos;
    if (whence == KPHB_SEEK_SET) np = (int32_t)offset;
    else if (whence == KPHB_SEEK_CUR) np = (int32_t)f->pos + (int32_t)offset;
    else if (whence == KPHB_SEEK_END) np = (int32_t)f->size + (int32_t)offset;
    if (np < 0) np = 0;
    if (!g_kphb_api->file_seek(f->handle, np, KPHB_SEEK_SET)) return -1;
    f->pos = (uint32_t)np;
    f->eof = 0;
    return 0;
}

long ftell(FILE *f) { return (!f || f->is_std) ? -1L : (long)f->pos; }
int feof(FILE *f) { return (!f || f->eof) ? 1 : 0; }
int ferror(FILE *f) { (void)f; return 0; }
int fflush(FILE *f) { (void)f; return 0; }

int fgetc(FILE *f) {
    uint8_t c = 0;
    return (fread(&c, 1, 1, f) == 1) ? (int)c : -1;
}

int fputc(int c, FILE *f) {
    uint8_t b = (uint8_t)c;
    return (fwrite(&b, 1, 1, f) == 1) ? (int)b : -1;
}

int putchar(int c) { return fputc(c, stdout); }
int puts(const char *s) { g_kphb_api->printf("%s\n", s); return 0; }

char *fgets(char *s, int size, FILE *f) {
    if (!s || size <= 0 || !f || f->is_std) return NULL;
    int i = 0;
    while (i + 1 < size) {
        int c = fgetc(f);
        if (c < 0) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = '\0';
    return s;
}

int vfprintf(FILE *f, const char *fmt, va_list ap) {
    char buf[512];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n > 0) {
        size_t w = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        fwrite(buf, 1, w, f);
    }
    return n;
}

int fprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int count = 0;
    const char *s = str;
    for (const char *p = fmt; *p; p++) {
        if (isspace((uint8_t)*p)) {
            while (isspace((uint8_t)*s)) s++;
            continue;
        }
        if (*p != '%') {
            if (*s != *p) break;
            s++;
            continue;
        }
        p++;
        if (*p == 'd' || *p == 'i' || *p == 'x' || *p == 'u') {
            int base = (*p == 'x') ? 16 : (*p == 'i' ? 0 : 10);
            char *end = NULL;
            long v = strtol(s, &end, base);
            if (end == s) break;
            *va_arg(ap, int *) = (int)v;
            s = end;
            count++;
        } else if (*p == 's') {
            while (isspace((uint8_t)*s)) s++;
            char *dst = va_arg(ap, char *);
            int any = 0;
            while (*s && !isspace((uint8_t)*s)) { *dst++ = *s++; any = 1; }
            *dst = '\0';
            if (!any) break;
            count++;
        } else {
            break;
        }
    }
    va_end(ap);
    return count;
}

int remove(const char *path) {
    char norm[160];
    normalize_path(path, norm, sizeof(norm));
    return g_kphb_api->file_delete(norm) ? 0 : -1;
}

int rename(const char *o, const char *n) { (void)o; (void)n; return -1; }
int mkdir(const char *path, uint32_t mode) {
    (void)mode;
    char norm[160];
    normalize_path(path, norm, sizeof(norm));
    return g_kphb_api->file_mkdir(norm) ? 0 : -1;
}

int access(const char *path, int mode) {
    (void)mode;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fclose(f);
    return 0;
}

int isatty(int fd) { (void)fd; return 0; }
int chdir(const char *p) { (void)p; return 0; }
int open(const char *p, int f, ...) { (void)p; (void)f; return -1; }
int close(int fd) { (void)fd; return -1; }
int read(int fd, void *b, size_t n) { (void)fd; (void)b; (void)n; return -1; }
int write(int fd, const void *b, size_t n) { (void)fd; (void)b; (void)n; return -1; }

double fabs(double x) {
    union { double d; uint64_t u; } v = { x };
    v.u &= 0x7FFFFFFFFFFFFFFFull;
    return v.d;
}

/* Minimal soft-float stubs for unused demo-timing / mouse-speed paths (zero VFP in Doom) */
int __aeabi_dcmplt(uint64_t a, uint64_t b) { (void)a; (void)b; return 0; }
uint32_t __aeabi_i2f(int32_t x) { (void)x; return 0u; }
int32_t  __aeabi_f2iz(uint32_t a) { (void)a; return 0; }
uint64_t __aeabi_f2d(uint32_t a) { (void)a; return 0ull; }
uint32_t __aeabi_fadd(uint32_t a, uint32_t b) { (void)a; (void)b; return 0u; }
uint32_t __aeabi_fmul(uint32_t a, uint32_t b) { (void)a; (void)b; return 0u; }
uint32_t __aeabi_fdiv(uint32_t a, uint32_t b) { (void)a; (void)b; return 0u; }
