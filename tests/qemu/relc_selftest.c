/* Host self-test of qemu/hw/misc/kp-relc.c: decode the RELC stream of a firmware file and compare with its unpacked image.
 * usage: relc_selftest STREAM_FILE OFFSET EXPECTED_FILE */
#define KP_RELC_STANDALONE
#include <stdio.h>
#include "../../qemu/hw/misc/kp-relc.h"
#include "../../qemu/hw/misc/kp-relc.c"

static uint8_t *slurp(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
    uint8_t *b = malloc(*n + 1);
    if (fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    size_t n, m, len;
    uint8_t *in = slurp(argv[1], &n), *want = slurp(argv[3], &m), *out;
    size_t off = strtoul(argv[2], NULL, 0);
    const char *err;
    if (kp_relc_decode(in + off, n - off, &out, &len, &err)) { printf("decode failed: %s\n", err); return 1; }
    if (len != m || memcmp(out, want, m)) { printf("MISMATCH len %zu vs %zu\n", len, m); return 1; }
    uint8_t cut[2] = { 0x00, 0x05 };  /* a block that ends early must fail, not crash */
    if (!kp_relc_decode(cut, sizeof cut, &out, &len, &err)) { printf("short stream accepted\n"); return 1; }
    printf("ok %zu bytes\n", len);
    return 0;
}
