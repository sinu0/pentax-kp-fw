/*
 * RAW codec (0x200E0000) at function level: the Huffman stage of the icon decoder (port of
 * emu/soc/stubs/rawcodec.py and tools/icons.py huffman_decode). IconDecoder::HuffmanDecode sends the stream
 * to the hardware and waits; here the pixels are written at once. Each pixel is the previous one plus a
 * Huffman-coded difference (JPEG's difference categories, tables at 0x40d96a62 / 0x40d96a50).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define HUFFMAN_DECODE 0x4099CC1C   /* (this, stream, pixels out, stream length, [sp] = pixel count, [sp+4] = 0) */
#define WINDOW 13                   /* longest symbol: 5 code bits + 8 value bits */

static const uint8_t code_bits[] = { 1, 5, 5, 4, 4, 4, 4, 4, 3 };
static const uint8_t code[] = { 0, 0x10, 0x11, 0x9, 0xA, 0xB, 0xC, 0xD, 0x7 };
static struct { uint8_t used; int16_t diff; } table[1 << WINDOW];   /* 13-bit window -> bits used, difference */

static bool huffman_decode(ARMCPU *cpu, void *opaque)
{
    uint32_t stream = kp_arg(cpu, 1), out = kp_arg(cpu, 2), length = kp_arg(cpu, 3), count = kp_arg(cpu, 4);
    g_autofree uint8_t *in = g_malloc(length), *pixels = g_malloc(count);
    uint64_t acc = 0;
    unsigned nbits = 0, pos = 0;
    uint8_t prev = 0;

    kp_read(cpu, stream, in, length);
    for (uint32_t i = 0; i < count; i++) {
        while (nbits < WINDOW) {   /* past the end the stream reads as its own padding (1 bits) */
            acc = (acc & ((1u << nbits) - 1)) << 8 | (pos < length ? in[pos] : 0xFF);
            pos++;
            nbits += 8;
        }
        uint32_t window = (acc >> (nbits - WINDOW)) & ((1 << WINDOW) - 1);

        nbits -= table[window].used;
        prev += table[window].diff;
        pixels[i] = prev;
    }
    if (pos * 8 - nbits > length * 8) {
        kp_log("rawcodec: Huffman stream too short for %u pixels\n", count);
    }
    kp_write(cpu, out, pixels, count);
    return kp_jump(cpu, cpu->env.regs[14]);
}

void kp_stub_rawcodec_init(void)
{
    for (unsigned cat = 0; cat < 9; cat++) {
        for (unsigned value = 0; value < 1u << cat; value++) {
            int diff = value >= (1u << cat) >> 1 ? value : (int)value - (1 << cat) + 1;   /* JPEG sign rule */
            unsigned used = code_bits[cat] + cat, first = (code[cat] << cat | value) << (WINDOW - used);

            for (unsigned k = 0; k < 1u << (WINDOW - used); k++) {
                table[first + k].used = used;
                table[first + k].diff = diff;
            }
        }
    }
    kp_hook(HUFFMAN_DECODE, KP_DC, huffman_decode, NULL);
}
