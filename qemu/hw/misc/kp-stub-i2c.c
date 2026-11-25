/*
 * I2C devices faked above the bus: the audio codec and the SlimPort HDMI transmitter
 * (port of emu/soc/stubs/i2c.py). A write always succeeds; a read returns what was last
 * written to that register (0 before; SELF_CLEAR bits read back 0). Plain stubs here:
 * the Python version patches code only because Unicorn sometimes ignored a stub's pc.
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

typedef struct I2cDev {
    uint32_t send, receive;  /* SendRegData(this, address..., value), ReceiveRegData(this, address..., u8 *value) -> 1 */
    int n;                   /* address arguments after `this` */
    uint8_t regs[0x10000];   /* by address bytes */
} I2cDev;

static I2cDev devs[] = {
    { 0x404A0110, 0x404A0F90, 1 },  /* AudioCodecInternal: register */
    { 0x4063E5A0, 0x4063E8F4, 2 },  /* SlimportService: slave address, register */
};

static unsigned key(ARMCPU *cpu, I2cDev *d)
{
    return d->n == 1 ? kp_arg(cpu, 1) & 0xFF : (kp_arg(cpu, 1) & 0xFF) << 8 | (kp_arg(cpu, 2) & 0xFF);
}

static bool reg_send(ARMCPU *cpu, void *opaque)
{
    I2cDev *d = opaque;
    unsigned k = key(cpu, d);
    /* SlimPort TX_P0 0xe9 bit 0 starts an AUX transfer; the chip clears it when done */
    uint8_t self_clear = d->n == 2 && k == (0x70 << 8 | 0xE9) ? 0x01 : 0;

    d->regs[k] = kp_arg(cpu, d->n + 1) & ~self_clear;
    return kp_return(cpu, 1);
}

static bool reg_receive(ARMCPU *cpu, void *opaque)
{
    I2cDev *d = opaque;

    kp_w8(cpu, kp_arg(cpu, d->n + 1), d->regs[key(cpu, d)]);
    return kp_return(cpu, 1);
}

void kp_stub_i2c_init(void)
{
    for (int i = 0; i < ARRAY_SIZE(devs); i++) {
        kp_hook(devs[i].send, KP_DC, reg_send, &devs[i]);
        kp_hook(devs[i].receive, KP_DC, reg_receive, &devs[i]);
    }
}
