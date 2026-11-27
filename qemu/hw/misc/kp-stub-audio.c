/*
 * Audio record DMA (HDMAC0 channel 4, 0x2C020050, GIC 147) at function level. In movie mode the AudioService runs the
 * microphone monitor: AudioDriver programs the record DMA one 0x1680-byte chunk at a time (FUN_4055ecf0) and counts
 * the chunks in its interrupt (AudioDriver::OnInterrupt, id 0x93 = the GIC number). REC start stops the monitor and
 * waits for the last chunk (AudioService state 0xd -> 1 on driver event 0x10) before LiveViewService starts the movie
 * sequence, so without this interrupt a full press in movie mode never records (docs/movie-qemu-plan.md, S1a).
 * shortcut: the buffer is not written (the monitor and a recording get whatever is in RAM) and the HDMAC registers stay
 * unimplemented (the handler reads stop status 0, which the audio driver ignores); model them for real audio data.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "kp-hook.h"

#define REC_DMA_START 0x4055ECF0   /* FUN_4055ecf0(driver, dest, bytes): program and start the record DMA */
#define HDMAC_IRQ 0x4036E01C       /* HDMAC channel interrupt handler (r1 = GIC number), shared by all channels */
#define IRQ 147
#define BYTES_PER_S 192000         /* 48 kHz, 2 channels, 16 bit */

static QEMUTimer *timer;

static void done(void *opaque)
{
    qemu_set_irq(kp_irq(IRQ), 1);
}

static bool start(ARMCPU *cpu, void *opaque)
{
    timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)kp_arg(cpu, 2) * NANOSECONDS_PER_SECOND / BYTES_PER_S);
    return false;
}

static bool handler(ARMCPU *cpu, void *opaque)
{
    if (cpu->env.regs[1] == IRQ) {
        qemu_set_irq(kp_irq(IRQ), 0);   /* level held until the handler runs, as the stop status would be */
    }
    return false;
}

void kp_stub_audio_init(void)
{
    timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, done, NULL);
    kp_hook(REC_DMA_START, KP_DC, start, NULL);
    kp_hook(HDMAC_IRQ, KP_DC, handler, NULL);
}
