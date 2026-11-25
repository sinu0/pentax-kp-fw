#ifndef HW_MISC_KP_RELC_H
#define HW_MISC_KP_RELC_H
#include <stddef.h>
#include <stdint.h>

/* RELC decoder (tools/pfw.py `decompress`). Returns 0 and a malloc'ed *out, or -1 and a message in *err. */
int kp_relc_decode(const uint8_t *d, size_t n, uint8_t **out, size_t *outlen, const char **err);

#endif
